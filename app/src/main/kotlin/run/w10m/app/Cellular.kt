package run.w10m.app

import android.Manifest
import android.content.Context
import android.content.pm.PackageManager
import android.net.ConnectivityManager
import android.net.Uri
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.util.Log
import android.telecom.TelecomManager
import android.telephony.AccessNetworkConstants
import android.telephony.CellIdentityGsm
import android.telephony.CellIdentityLte
import android.telephony.CellIdentityNr
import android.telephony.CellIdentityWcdma
import android.telephony.CellInfo
import android.telephony.CellSignalStrengthGsm
import android.telephony.CellSignalStrengthLte
import android.telephony.CellSignalStrengthNr
import android.telephony.CellSignalStrengthWcdma
import android.telephony.NetworkRegistrationInfo
import android.telephony.ServiceState
import android.telephony.SignalStrength
import android.telephony.SubscriptionManager
import android.telephony.TelephonyCallback
import android.telephony.TelephonyDisplayInfo
import android.telephony.TelephonyManager

/**
 * Dual-SIM Android-to-WinDroid cellular & radio-band bridge (max 2 slots, modeled on Droidmony's Net.java + ril.cc).
 *
 * For each slot `0` and `1`, sends:
 *   `C <slot> <sim> <in_service> <data> <roaming> <bars> <dbm> <type> <sim_mccmnc> <net_mccmnc> <country>`
 *   `  <carrier_hex> <sim_name_hex> <band_hex> <bw_khz> <channel> <pci> <snr_db_or_dash> <ca> <emergency>`
 * and the master mobile-data toggle:
 *   `C toggle <0|1>`
 *
 * Without READ_PHONE_STATE, slot 0 still detects active mobile data via [ConnectivityManager] (`TRANSPORT_CELLULAR`);
 * with READ_PHONE_STATE, per-SIM state, carrier/SPN names, MCC/MNC, ISO country, roaming, signal bars (0..4), dBm/RSRP,
 * SNR, radio generation (2G/E/3G/H+/4G/4G+/5G), serving band (e.g. `B3`, `n77`), bandwidth, EARFCN/NR-ARFCN, PCI,
 * carrier aggregation, and emergency-only state are mirrored. Carrier/SIM names and cell IDs are never logged.
 */
class Cellular(private val context: Context) {
    /** Called on the main thread when Windows asks to open Android's internet/cellular panel. */
    var onPanel: () -> Unit = {}

    /** Called on the main thread when either SIM slot or toggle state changes (for Settings UI). */
    var onChange: () -> Unit = {}

    private val prefs = context.getSharedPreferences("choices", Context.MODE_PRIVATE)
    private val main = Handler(context.mainLooper)
    private val connectivity = context.getSystemService(ConnectivityManager::class.java)
    private val telephony = context.getSystemService(TelephonyManager::class.java)
    private val subscriptions = context.getSystemService(SubscriptionManager::class.java)

    private var tell: ((String) -> Unit)? = null
    private var sendRaw: ((String) -> Unit)? = null
    private val lastLine = arrayOf("", "")

    private var cellNetwork: Network? = null
    private var cellCallback: ConnectivityManager.NetworkCallback? = null
    private var subListener: SubscriptionManager.OnSubscriptionsChangedListener? = null
    private val watchers = arrayOfNulls<SimWatcher>(MAX_SIMS)

    /** Per-slot snapshot exposed to Settings UI (carrier/SIM names and cell IDs are never logged). */
    data class Snapshot(
        val slot: Int = 0,
        val simPresent: Boolean = false,
        val inService: Boolean = false,
        val emergencyOnly: Boolean = false,
        val dataConnected: Boolean = false,
        val isDefaultData: Boolean = false,
        val roaming: Boolean = false,
        val carrierAggregation: Boolean = false,
        val bars: Int = 0,
        val dbm: Int = -113,
        val snrDb: Int? = null,
        val rsrqDb: Int? = null,
        val radioType: Int = TYPE_NONE,
        val band: String = "",
        val bandwidthKhz: Int = 0,
        val channel: Int = -1,
        val channelLabel: String = "",
        val pci: Int = -1,
        val simMccmnc: String = "",
        val netMccmnc: String = "",
        val country: String = "",
        val carrier: String = "",
        val simName: String = "",
        val hasPhonePermission: Boolean = false,
    )

    var snapshots: List<Snapshot> = listOf(Snapshot(slot = 0), Snapshot(slot = 1))
        private set

    /** Convenience primary slot (active data slot, else first present SIM, else slot 0). */
    val snapshot: Snapshot
        get() = snapshots.firstOrNull { it.simPresent && it.dataConnected }
            ?: snapshots.firstOrNull { it.simPresent }
            ?: snapshots[0]

    /** Whether Windows OS is allowed to use mobile data. Persisted across sessions. */
    var enabled: Boolean
        get() = prefs.getBoolean("cellular_enabled", true)
        set(on) {
            prefs.edit().putBoolean("cellular_enabled", on).apply()
            sendRaw?.invoke("C toggle ${if (on) 1 else 0}")
            onChange()
        }

    private inner class SimWatcher(
        val slot: Int,
        val subId: Int,
        val manager: TelephonyManager,
    ) : TelephonyCallback(),
        TelephonyCallback.ServiceStateListener,
        TelephonyCallback.SignalStrengthsListener,
        TelephonyCallback.DisplayInfoListener {

        var service: ServiceState? = null
        var signal: SignalStrength? = null
        var type: Int = TYPE_NONE
        var overrideCa: Boolean = false

        fun start() {
            runCatching { manager.registerTelephonyCallback(main::post, this) }
        }

        fun stop() {
            runCatching { manager.unregisterTelephonyCallback(this) }
        }

        override fun onServiceStateChanged(state: ServiceState) {
            service = state
            publishAll()
        }

        override fun onSignalStrengthsChanged(strength: SignalStrength) {
            signal = strength
            publishAll()
        }

        override fun onDisplayInfoChanged(info: TelephonyDisplayInfo) {
            type = mapRadioType(info.networkType, info.overrideNetworkType)
            overrideCa = info.overrideNetworkType == TelephonyDisplayInfo.OVERRIDE_NETWORK_TYPE_LTE_CA ||
                info.overrideNetworkType == TelephonyDisplayInfo.OVERRIDE_NETWORK_TYPE_LTE_ADVANCED_PRO ||
                info.overrideNetworkType == TelephonyDisplayInfo.OVERRIDE_NETWORK_TYPE_NR_ADVANCED
            publishAll()
        }
    }

    fun hasPermission(): Boolean =
        context.checkSelfPermission(Manifest.permission.READ_PHONE_STATE) == PackageManager.PERMISSION_GRANTED

    /** Starts mirroring Android cellular state for up to 2 SIM slots to the kernel. */
    fun begin(tell: (String) -> Unit, sendRaw: (String) -> Unit) {
        this.tell = tell
        this.sendRaw = sendRaw
        lastLine[0] = ""
        lastLine[1] = ""
        listenNetwork()
        refreshSlots()
        sendRaw("C toggle ${if (enabled) 1 else 0}")
        listenCalls()
        publishAll()
    }

    fun end() {
        if (tell == null) return
        tell = null
        sendRaw = null
        runCatching { telephony?.unregisterTelephonyCallback(callListener) }
        listeningCalls = false
        pendingDial = null
        main.removeCallbacks(dialExpired)
        cellCallback?.let { runCatching { connectivity.unregisterNetworkCallback(it) } }
        cellCallback = null
        cellNetwork = null
        stopAllWatchers()
        subListener?.let { runCatching { subscriptions?.removeOnSubscriptionsChangedListener(it) } }
        subListener = null
    }

    /** Re-queries SIM slots when permissions change or the user returns to the app. */
    fun refresh() {
        if (tell == null) {
            snapshots = List(MAX_SIMS) { computeSlotSnapshot(it) }
            onChange()
            return
        }
        refreshSlots()
        listenCalls()  // READ_PHONE_STATE may have been granted after begin()
        publishAll()
    }

    /** Handles kernel-to-app cellular commands (e.g. `C panel`). */
    fun take(line: String) {
        if (line == "C panel") {
            main.post { onPanel() }
            return
        }
        val request = CallLines.request(line) ?: return
        main.post {
            when (request.action) {
                CallLines.Action.Dial -> placeCall(request.slot, request.token, request.number)
                CallLines.Action.Answer -> answerCall(request.slot, request.token)
                CallLines.Action.Hangup -> hangUpCall(request.slot, request.token)
            }
        }
    }

    /**
     * Android's Telecom reports one state for the phone: ringing, off the hook, or no call. The slot is the SIM the
     * call is on, so that a second SIM's call is not shown on the first; with no call, both are idle and slot 0 stands.
     */
    private val callListener = object : TelephonyCallback(), TelephonyCallback.CallStateListener {
        override fun onCallStateChanged(state: Int) {
            // The answer to a dial goes first: the kernel takes a call's state only for a call it knows.
            if (state == TelephonyManager.CALL_STATE_OFFHOOK) finishDial(true)
            tell?.invoke(CallLines.stateLine(Sims.slotInCall(context), state))
        }
    }

    private fun report(slot: Int, token: Int, ok: Boolean) {
        tell?.invoke(CallLines.result(slot, token, ok))
    }

    private var listeningCalls = false
    private var pendingDial: Pair<Int, Int>? = null  // slot, token
    private val dialExpired = Runnable { finishDial(false) }

    private fun listenCalls() {
        if (listeningCalls || !hasPermission()) return
        listeningCalls = runCatching { telephony!!.registerTelephonyCallback(main::post, callListener) }.isSuccess
    }

    private fun finishDial(ok: Boolean) {
        val (slot, token) = pendingDial ?: return
        pendingDial = null
        main.removeCallbacks(dialExpired)
        if (!ok) Log.w(TAG, "no call started on slot ${slot + 1}")
        report(slot, token, ok)
    }

    /**
     * Places the call on the SIM of this slot, never on another one. Telecom's placeCall returns nothing, so Windows is
     * answered only when the phone goes off the hook, or told it failed after [DIAL_TIMEOUT_MS].
     */
    @Suppress("MissingPermission", "DEPRECATION")
    private fun placeCall(slot: Int, token: Int, number: String) {
        val started = runCatching {
            val dialable = requireNotNull(CallLines.dialable(number)) { "no usable number" }
            check(granted(Manifest.permission.CALL_PHONE) && listeningCalls) { "missing permission" }
            val tm = requireNotNull(telephony)
            check(pendingDial == null && tm.callState == TelephonyManager.CALL_STATE_IDLE) { "a call is already there" }
            val subId = subscriptionIdForSlot(slot)
            check(SubscriptionManager.isValidSubscriptionId(subId)) { "no SIM in the slot" }
            val telecom = context.getSystemService(TelecomManager::class.java)
            val account = requireNotNull(
                telecom.callCapablePhoneAccounts.firstOrNull { tm.getSubscriptionId(it) == subId },
            ) { "no phone account for the SIM" }
            pendingDial = slot to token
            main.postDelayed(dialExpired, DIAL_TIMEOUT_MS)
            telecom.placeCall(
                Uri.fromParts("tel", dialable, null),
                Bundle().apply { putParcelable(TelecomManager.EXTRA_PHONE_ACCOUNT_HANDLE, account) },
            )
        }
        started.onFailure {
            Log.w(TAG, "not dialling on slot ${slot + 1}: ${it.javaClass.simpleName}")
            if (pendingDial == slot to token) finishDial(false) else report(slot, token, false)
        }
    }

    @Suppress("MissingPermission", "DEPRECATION")
    private fun answerCall(slot: Int, token: Int) {
        val ok = runCatching {
            check(granted(Manifest.permission.ANSWER_PHONE_CALLS)) { "ANSWER_PHONE_CALLS" }
            check(telephony?.callState == TelephonyManager.CALL_STATE_RINGING) { "nothing is ringing" }
            context.getSystemService(TelecomManager::class.java).acceptRingingCall()
        }.isSuccess
        report(slot, token, ok)
    }

    @Suppress("MissingPermission", "DEPRECATION")
    private fun hangUpCall(slot: Int, token: Int) {
        // endCall() says itself whether it ended anything.
        val ok = runCatching {
            check(granted(Manifest.permission.ANSWER_PHONE_CALLS)) { "ANSWER_PHONE_CALLS" }
            context.getSystemService(TelecomManager::class.java).endCall()
        }.getOrDefault(false)
        report(slot, token, ok)
    }

    private fun granted(permission: String): Boolean =
        context.checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED

    private fun listenNetwork() {
        cellCallback?.let { runCatching { connectivity.unregisterNetworkCallback(it) } }
        val req = NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_CELLULAR).build()
        val cb = object : ConnectivityManager.NetworkCallback() {
            override fun onAvailable(network: Network) {
                cellNetwork = network
                publishAll()
            }

            override fun onCapabilitiesChanged(network: Network, caps: NetworkCapabilities) {
                cellNetwork = network
                publishAll()
            }

            override fun onLost(network: Network) {
                if (cellNetwork == network) {
                    cellNetwork = null
                    publishAll()
                }
            }
        }
        cellCallback = cb
        runCatching { connectivity.registerNetworkCallback(req, cb, main) }
    }

    private fun subscriptionIdForSlot(slot: Int): Int =
        if (subscriptions == null) SubscriptionManager.INVALID_SUBSCRIPTION_ID else Sims.subscriptionForSlot(context, slot)

    private fun refreshSlots() {
        stopAllWatchers()
        subListener?.let { runCatching { subscriptions?.removeOnSubscriptionsChangedListener(it) } }
        subListener = null
        if (!hasPermission() || telephony == null) return
        val listener = object : SubscriptionManager.OnSubscriptionsChangedListener() {
            override fun onSubscriptionsChanged() {
                attachSlotWatchers()
                publishAll()
            }
        }
        subListener = listener
        runCatching { subscriptions?.addOnSubscriptionsChangedListener(main::post, listener) }
        attachSlotWatchers()
    }

    private fun attachSlotWatchers() {
        stopAllWatchers()
        if (!hasPermission()) return
        val base = telephony ?: return
        val modemSlots = runCatching { base.activeModemCount.coerceIn(1, MAX_SIMS) }.getOrDefault(MAX_SIMS)
        for (slot in 0 until modemSlots) {
            val subId = subscriptionIdForSlot(slot)
            if (!SubscriptionManager.isValidSubscriptionId(subId)) continue
            val mgr = runCatching { base.createForSubscriptionId(subId) }.getOrNull() ?: continue
            val w = SimWatcher(slot, subId, mgr)
            watchers[slot] = w
            w.start()
        }
    }

    private fun stopAllWatchers() {
        for (i in 0 until MAX_SIMS) {
            watchers[i]?.stop()
            watchers[i] = null
        }
    }

    private data class RfDetails(
        val band: String = "",
        val bandwidthKhz: Int = 0,
        val channel: Int = -1,
        val channelLabel: String = "",
        val pci: Int = -1,
        val carrierAggregation: Boolean = false,
        val tech: Int = TYPE_NONE,
    )

    private fun extractRf(svc: ServiceState?, overrideCa: Boolean): RfDetails {
        if (svc == null) return RfDetails(carrierAggregation = overrideCa)
        val bws = runCatching {
            svc.cellBandwidths.filter { it in 100..500_000 }
        }.getOrDefault(emptyList())
        val totalBw = bws.sum()
        val ca = overrideCa || bws.size > 1

        // Prefer PS WWAN registration info (carries the active data RAT/band), then CS WWAN.
        val regs = runCatching { svc.networkRegistrationInfoList }.getOrDefault(emptyList())
        val ordered = regs.filter { it.transportType == AccessNetworkConstants.TRANSPORT_TYPE_WWAN }
            .sortedBy { if (it.domain == NetworkRegistrationInfo.DOMAIN_PS) 0 else 1 }

        for (info in ordered) {
            val id = info.cellIdentity ?: continue
            val tech = mapRadioType(info.accessNetworkTechnology, 0)
            when (id) {
                is CellIdentityNr -> {
                    val bands = runCatching { id.bands.filter { it in 1..512 } }.getOrDefault(emptyList())
                    val band = bands.joinToString("+") { "n$it" }
                    val nrarfcn = id.nrarfcn.takeIf { it != CellInfo.UNAVAILABLE && it >= 0 } ?: -1
                    val pci = id.pci.takeIf { it != CellInfo.UNAVAILABLE && it in 0..1007 } ?: -1
                    return RfDetails(band, totalBw, nrarfcn, "NR-ARFCN", pci, ca, if (tech != TYPE_NONE) tech else TYPE_NR)
                }
                is CellIdentityLte -> {
                    val earfcn = id.earfcn.takeIf { it != CellInfo.UNAVAILABLE && it >= 0 } ?: -1
                    val rawBands = runCatching { id.bands.filter { it in 1..256 } }.getOrDefault(emptyList())
                    val band = when {
                        rawBands.isNotEmpty() -> rawBands.joinToString("+") { "B$it" }
                        earfcn >= 0 -> lteBandFromEarfcn(earfcn)?.let { "B$it" } ?: ""
                        else -> ""
                    }
                    val bw = id.bandwidth.takeIf { it != CellInfo.UNAVAILABLE && it in 100..500_000 } ?: totalBw
                    val pci = id.pci.takeIf { it != CellInfo.UNAVAILABLE && it in 0..503 } ?: -1
                    return RfDetails(band, bw, earfcn, "EARFCN", pci, ca, if (tech != TYPE_NONE) tech else TYPE_LTE)
                }
                is CellIdentityWcdma -> {
                    val uarfcn = id.uarfcn.takeIf { it != CellInfo.UNAVAILABLE && it >= 0 } ?: -1
                    val psc = id.psc.takeIf { it != CellInfo.UNAVAILABLE && it in 0..511 } ?: -1
                    val band = if (uarfcn >= 0) wcdmaBandFromUarfcn(uarfcn)?.let { "B$it" } ?: "" else ""
                    return RfDetails(band, totalBw, uarfcn, "UARFCN", psc, ca, if (tech != TYPE_NONE) tech else TYPE_UMTS)
                }
                is CellIdentityGsm -> {
                    val arfcn = id.arfcn.takeIf { it != CellInfo.UNAVAILABLE && it >= 0 } ?: -1
                    return RfDetails("", totalBw, arfcn, "ARFCN", -1, ca, if (tech != TYPE_NONE) tech else TYPE_GPRS)
                }
            }
        }
        return RfDetails(bandwidthKhz = totalBw, carrierAggregation = ca)
    }

    private data class SignalMetrics(val bars: Int, val dbm: Int, val snrDb: Int?, val rsrqDb: Int?)

    private fun extractSignal(sig: SignalStrength?, radioType: Int): SignalMetrics {
        if (sig == null) return SignalMetrics(0, -113, null, null)
        val bars = sig.level.coerceIn(0, 4)
        val all = runCatching { sig.cellSignalStrengths }.getOrDefault(emptyList())
        if (radioType == TYPE_NR) {
            all.filterIsInstance<CellSignalStrengthNr>().firstOrNull()?.let { nr ->
                val rsrp = nr.ssRsrp.takeIf { it in -156..-31 } ?: nr.dbm.takeIf { it in -156..-31 }
                val rsrq = nr.ssRsrq.takeIf { it in -43..20 }
                val sinr = nr.ssSinr.takeIf { it in -23..40 }
                return SignalMetrics(bars, rsrp ?: UNKNOWN_DBM, sinr, rsrq)
            }
        }
        if (radioType == TYPE_LTE) {
            all.filterIsInstance<CellSignalStrengthLte>().firstOrNull()?.let { lte ->
                val rsrp = lte.rsrp.takeIf { it in -140..-43 } ?: lte.dbm.takeIf { it in -140..-43 }
                val rsrq = lte.rsrq.takeIf { it in -30..3 }
                val rssnr = lte.rssnr.takeIf { it in -20..30 }
                return SignalMetrics(bars, rsrp ?: UNKNOWN_DBM, rssnr, rsrq)
            }
        }
        if (radioType == TYPE_UMTS || radioType == TYPE_HSPA) {
            all.filterIsInstance<CellSignalStrengthWcdma>().firstOrNull()?.let { w ->
                val dbm = w.dbm.takeIf { it in -125..-25 } ?: UNKNOWN_DBM
                return SignalMetrics(bars, dbm, null, null)
            }
        }
        if (radioType == TYPE_GPRS || radioType == TYPE_EDGE) {
            all.filterIsInstance<CellSignalStrengthGsm>().firstOrNull()?.let { g ->
                val dbm = g.dbm.takeIf { it in -120..-40 } ?: UNKNOWN_DBM
                return SignalMetrics(bars, dbm, null, null)
            }
        }
        val fallbackDbm = all.firstNotNullOfOrNull { it.dbm.takeIf { d -> d in -156..-31 } } ?: UNKNOWN_DBM
        return SignalMetrics(bars, fallbackDbm, null, null)
    }

    @Suppress("MissingPermission")
    private fun computeSlotSnapshot(slot: Int): Snapshot {
        val permitted = hasPermission()
        val dataUp = cellNetwork != null || isActiveDefaultCellular()
        val base = telephony
        val simState = runCatching { base?.getSimState(Sims.androidSlot(context, slot)) ?: TelephonyManager.SIM_STATE_UNKNOWN }
            .getOrDefault(TelephonyManager.SIM_STATE_UNKNOWN)
        // NOT_READY, CARD_IO_ERROR, CARD_RESTRICTED and PERM_DISABLED describe an inserted card
        // whose app/service is not usable yet; they must not be collapsed into "No SIM" in Windows.
        // UNKNOWN remains unknown until SubscriptionManager or a later SIM-state callback resolves it.
        val cardPresent = simState == TelephonyManager.SIM_STATE_READY ||
            simState == TelephonyManager.SIM_STATE_PIN_REQUIRED ||
            simState == TelephonyManager.SIM_STATE_PUK_REQUIRED ||
            simState == TelephonyManager.SIM_STATE_NETWORK_LOCKED ||
            simState == TelephonyManager.SIM_STATE_NOT_READY ||
            simState == TelephonyManager.SIM_STATE_CARD_IO_ERROR ||
            simState == TelephonyManager.SIM_STATE_CARD_RESTRICTED ||
            simState == TelephonyManager.SIM_STATE_PERM_DISABLED

        if (permitted && base != null) {
            val subId = subscriptionIdForSlot(slot)
            if (SubscriptionManager.isValidSubscriptionId(subId)) {
                val mgr = watchers[slot]?.manager ?: runCatching { base.createForSubscriptionId(subId) }.getOrNull()
                if (mgr != null) {
                    val w = watchers[slot]
                    val simMccmnc = runCatching { mgr.simOperator.orEmpty() }.getOrDefault("")
                    val simName = runCatching { mgr.simOperatorName.orEmpty() }.getOrDefault("")
                    val country = runCatching { mgr.simCountryIso.orEmpty() }.getOrDefault("")
                    val netMccmnc = runCatching { mgr.networkOperator.orEmpty() }.getOrDefault("")
                    val netName = runCatching { mgr.networkOperatorName.orEmpty() }.getOrDefault("")
                    val isDefaultData = subId == SubscriptionManager.getDefaultDataSubscriptionId()
                    val svc = w?.service ?: runCatching { mgr.serviceState }.getOrNull()
                    // A valid active subscription is authoritative evidence that a card is present. Do not
                    // depend on SIM operator strings: Android may withhold them while subscription records settle.
                    val simPresent = cardPresent || SubscriptionManager.isValidSubscriptionId(subId) || simMccmnc.length >= 5
                    val svcState = svc?.state
                    // LTE/NR packet registration can be healthy while the aggregate ServiceState is stale or
                    // reflects only circuit-switched registration. Prefer the WWAN packet-switched registration.
                    val psRegistration = runCatching {
                        svc?.networkRegistrationInfoList
                            ?.filter { it.transportType == AccessNetworkConstants.TRANSPORT_TYPE_WWAN &&
                                it.domain == NetworkRegistrationInfo.DOMAIN_PS }
                            ?.firstOrNull { it.isNetworkRegistered() }
                    }.getOrNull()
                    val inService = simPresent && (
                        psRegistration != null ||
                            svcState == ServiceState.STATE_IN_SERVICE ||
                            (svc == null && netMccmnc.isNotEmpty()) ||
                            (isDefaultData && dataUp)
                        )
                    val roaming = psRegistration?.isNetworkRoaming()
                        ?: runCatching { mgr.isNetworkRoaming }.getOrDefault(false)
                    val emergencyOnly = simPresent && !inService && svcState == ServiceState.STATE_EMERGENCY_ONLY
                    val rf = if (inService || emergencyOnly) extractRf(svc, w?.overrideCa == true) else RfDetails()
                    val dataNetType = runCatching { mgr.dataNetworkType }.getOrDefault(TelephonyManager.NETWORK_TYPE_UNKNOWN)
                    val radioType = when {
                        !inService && !emergencyOnly -> TYPE_NONE
                        w != null && w.type != TYPE_NONE -> w.type
                        rf.tech != TYPE_NONE -> rf.tech
                        else -> mapRadioType(dataNetType, 0)
                    }
                    val sig = w?.signal ?: runCatching { mgr.signalStrength }.getOrNull()
                    val metrics = if (inService || emergencyOnly) extractSignal(sig, radioType) else SignalMetrics(0, -113, null, null)
                    val carrier = netName.ifBlank { simName }.ifBlank { if (inService) "Cellular" else "" }
                    return Snapshot(
                        slot = slot,
                        simPresent = simPresent,
                        inService = inService,
                        emergencyOnly = emergencyOnly,
                        dataConnected = isDefaultData && dataUp,
                        isDefaultData = isDefaultData,
                        roaming = roaming,
                        carrierAggregation = rf.carrierAggregation,
                        bars = metrics.bars,
                        dbm = metrics.dbm,
                        snrDb = metrics.snrDb,
                        rsrqDb = metrics.rsrqDb,
                        radioType = radioType,
                        band = rf.band,
                        bandwidthKhz = rf.bandwidthKhz,
                        channel = rf.channel,
                        channelLabel = rf.channelLabel,
                        pci = rf.pci,
                        simMccmnc = simMccmnc,
                        netMccmnc = netMccmnc,
                        country = country,
                        carrier = carrier,
                        simName = simName,
                        hasPhonePermission = true,
                    )
                }
            }
            // The subscription is not known yet (Android loads them late after a boot), but the card may be there:
            // report the card without carrier, rather than telling Windows that no SIM is in the phone.
            return Snapshot(
                slot = slot,
                simPresent = cardPresent,
                hasPhonePermission = true,
            )
        }

        // Without READ_PHONE_STATE, only mirror active mobile data on slot 0 via ConnectivityManager.
        if (slot == 0) {
            val hasSimHardware = cardPresent
            val opName = runCatching { base?.networkOperatorName?.takeIf { it.isNotBlank() } }.getOrNull()
            val simPresent = hasSimHardware || dataUp || opName != null
            return Snapshot(
                slot = 0,
                simPresent = simPresent,
                // Without READ_PHONE_STATE, Android does not expose RF signal or RAT.
                // Report only the facts available from ConnectivityManager; never invent LTE/full bars.
                inService = dataUp,
                dataConnected = dataUp,
                isDefaultData = dataUp,
                bars = 0,
                dbm = -113,
                radioType = TYPE_NONE,
                netMccmnc = runCatching { base?.networkOperator.orEmpty() }.getOrDefault(""),
                carrier = opName ?: if (simPresent) "Cellular" else "",
                hasPhonePermission = false,
            )
        }
        return Snapshot(slot = slot, hasPhonePermission = false)
    }

    private fun isActiveDefaultCellular(): Boolean {
        val active = connectivity.activeNetwork ?: return false
        val caps = connectivity.getNetworkCapabilities(active) ?: return false
        return caps.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR)
    }

    private fun publishAll() {
        val list = List(MAX_SIMS) { computeSlotSnapshot(it) }
        snapshots = list
        onChange()
        val tell = tell ?: return
        for (snap in list) {
            val line = formatLine(snap)
            if (line != lastLine[snap.slot]) {
                lastLine[snap.slot] = line
                tell(line)
            }
        }
    }

    private fun formatLine(snap: Snapshot): String {
        val simMcc = cleanToken(snap.simMccmnc)
        val netMcc = cleanToken(snap.netMccmnc)
        val country = cleanToken(snap.country)
        val carrierHex = toHex(snap.carrier)
        val simNameHex = toHex(snap.simName)
        val bandHex = toHex(snap.band)
        val snrTok = snap.snrDb?.toString() ?: "-"
        return "C ${snap.slot} ${bit(snap.simPresent)} ${bit(snap.inService)} ${bit(snap.dataConnected)} " +
            "${bit(snap.roaming)} ${snap.bars} ${snap.dbm} ${snap.radioType} " +
            "$simMcc $netMcc $country $carrierHex $simNameHex " +
            "$bandHex ${snap.bandwidthKhz} ${snap.channel} ${snap.pci} $snrTok ${bit(snap.carrierAggregation)} ${bit(snap.emergencyOnly)}"
    }

    private fun cleanToken(s: String): String =
        s.takeIf { it.isNotBlank() && it.none(Char::isWhitespace) } ?: "-"

    private fun toHex(s: String): String {
        if (s.isBlank()) return "-"
        // Keep UTF-8 sequences whole: the kernel decodes this token as a carrier label.
        var end = s.length
        while (end > 0) {
            if (s.substring(0, end).toByteArray(Charsets.UTF_8).size <= 30) break
            end--
            if (end > 0 && Character.isHighSurrogate(s[end - 1])) end--
        }
        return s.substring(0, end).toByteArray(Charsets.UTF_8)
            .joinToString("") { "%02X".format(it) }
            .ifEmpty { "-" }
    }

    fun radioLabel(type: Int, ca: Boolean = false): String = when (type) {
        TYPE_GPRS -> "2G"
        TYPE_EDGE -> "E"
        TYPE_UMTS -> "3G"
        TYPE_HSPA -> "H+"
        TYPE_LTE -> if (ca) "4G+" else "4G"
        TYPE_NR -> if (ca) "5G+" else "5G"
        else -> ""
    }

    fun bandwidthLabel(khz: Int): String {
        if (khz <= 0) return ""
        return if (khz % 1000 == 0) "${khz / 1000} MHz" else "${"%.1f".format(khz / 1000.0)} MHz"
    }

    private fun bit(yes: Boolean) = if (yes) 1 else 0

    companion object {
        private const val TAG = "WinDroidCellular"
        private const val UNKNOWN_DBM = -999
        private const val DIAL_TIMEOUT_MS = 10_000L
        const val MAX_SIMS = 2
        const val TYPE_NONE = 0
        const val TYPE_GPRS = 1
        const val TYPE_EDGE = 2
        const val TYPE_UMTS = 3
        const val TYPE_HSPA = 4
        const val TYPE_LTE = 5
        const val TYPE_NR = 6

        fun mapRadioType(networkType: Int, overrideType: Int): Int {
            when (overrideType) {
                TelephonyDisplayInfo.OVERRIDE_NETWORK_TYPE_NR_NSA,
                TelephonyDisplayInfo.OVERRIDE_NETWORK_TYPE_NR_ADVANCED -> return TYPE_NR
                TelephonyDisplayInfo.OVERRIDE_NETWORK_TYPE_LTE_CA,
                TelephonyDisplayInfo.OVERRIDE_NETWORK_TYPE_LTE_ADVANCED_PRO -> return TYPE_LTE
            }
            return when (networkType) {
                TelephonyManager.NETWORK_TYPE_NR -> TYPE_NR
                TelephonyManager.NETWORK_TYPE_LTE -> TYPE_LTE
                TelephonyManager.NETWORK_TYPE_HSDPA,
                TelephonyManager.NETWORK_TYPE_HSUPA,
                TelephonyManager.NETWORK_TYPE_HSPA,
                TelephonyManager.NETWORK_TYPE_HSPAP -> TYPE_HSPA
                TelephonyManager.NETWORK_TYPE_UMTS,
                TelephonyManager.NETWORK_TYPE_EVDO_0,
                TelephonyManager.NETWORK_TYPE_EVDO_A,
                TelephonyManager.NETWORK_TYPE_EVDO_B,
                TelephonyManager.NETWORK_TYPE_EHRPD,
                TelephonyManager.NETWORK_TYPE_TD_SCDMA -> TYPE_UMTS
                TelephonyManager.NETWORK_TYPE_EDGE -> TYPE_EDGE
                TelephonyManager.NETWORK_TYPE_GPRS,
                TelephonyManager.NETWORK_TYPE_CDMA,
                TelephonyManager.NETWORK_TYPE_1xRTT,
                TelephonyManager.NETWORK_TYPE_GSM -> TYPE_GPRS
                else -> TYPE_NONE
            }
        }

        /** Downlink EARFCN -> LTE band per 3GPP TS 36.101 Table 5.7.3-1 (used when CellIdentityLte.bands is empty/-1). */
        fun lteBandFromEarfcn(earfcn: Int): Int? = when (earfcn) {
            in 0..599 -> 1
            in 600..1199 -> 2
            in 1200..1949 -> 3
            in 1950..2399 -> 4
            in 2400..2649 -> 5
            in 2750..3449 -> 7
            in 3450..3799 -> 8
            in 4150..4749 -> 11
            in 5010..5179 -> 12
            in 5180..5279 -> 13
            in 5730..5849 -> 17
            in 5850..5999 -> 18
            in 6000..6149 -> 19
            in 6150..6449 -> 20
            in 8040..8689 -> 25
            in 8690..9039 -> 26
            in 9210..9659 -> 28
            in 36000..36199 -> 33
            in 36200..36349 -> 34
            in 37750..38249 -> 38
            in 38250..38649 -> 39
            in 38650..39649 -> 40
            in 39650..41589 -> 41
            in 41590..43589 -> 42
            in 43590..45589 -> 43
            in 66436..67335 -> 66
            in 68586..68935 -> 71
            else -> null
        }

        /** Downlink UARFCN -> common UMTS/WCDMA bands per 3GPP TS 25.101. */
        fun wcdmaBandFromUarfcn(uarfcn: Int): Int? = when (uarfcn) {
            in 10562..10838 -> 1
            in 9662..9938 -> 2
            in 4357..4458 -> 5
            in 2937..3088 -> 8
            else -> null
        }
    }
}
