package run.w10m.app

import android.content.Context
import android.os.Build
import android.telephony.SubscriptionManager
import android.telephony.TelephonyManager

/**
 * Which Android subscription is the SIM in a Windows slot.
 *
 * Windows counts slots from zero; Android numbers subscriptions, and the number changes when a SIM is taken out and put
 * back. One place decides, so that the cellular bridge, the network page and SMS all mean the same SIM by "slot 1".
 */
object Sims {
    const val MAX = 2

    fun manager(context: Context): SubscriptionManager? =
        runCatching { context.getSystemService(SubscriptionManager::class.java) }.getOrNull()

    fun telephony(context: Context): TelephonyManager? =
        runCatching { context.getSystemService(TelephonyManager::class.java) }.getOrNull()

    /** The Android slot behind a Windows slot: not the same one when the only SIM is in Android's second slot. */
    fun androidSlot(context: Context, windowsSlot: Int): Int = SlotOrder.map(windowsSlot, swapped(context))

    private fun swapped(context: Context): Boolean = SlotOrder.swapped(cardIn(context, 0), cardIn(context, 1))

    private fun cardIn(context: Context, slot: Int): Boolean {
        if (SubscriptionManager.isValidSubscriptionId(subscriptionInAndroidSlot(context, slot))) return true
        val state = runCatching { telephony(context)?.getSimState(slot) }.getOrNull() ?: return false
        return state != TelephonyManager.SIM_STATE_ABSENT && state != TelephonyManager.SIM_STATE_UNKNOWN
    }

    /** The subscription of a Windows slot, or INVALID_SUBSCRIPTION_ID when no SIM is there. */
    fun subscriptionForSlot(context: Context, slot: Int): Int =
        subscriptionInAndroidSlot(context, androidSlot(context, slot))

    private fun subscriptionInAndroidSlot(context: Context, slot: Int): Int = runCatching {
        if (slot !in 0 until MAX) return@runCatching SubscriptionManager.INVALID_SUBSCRIPTION_ID

        // Prefer the slot-index API, then ask the active-subscription list for the same physical slot.
        // The latter is a useful recovery path on vendor builds while the slot->subId cache is settling.
        val direct = if (Build.VERSION.SDK_INT >= 34) {
            SubscriptionManager.getSubscriptionId(slot)
        } else {
            val ids = manager(context)?.getSubscriptionIds(slot)
            ids?.firstOrNull() ?: SubscriptionManager.INVALID_SUBSCRIPTION_ID
        }
        if (SubscriptionManager.isValidSubscriptionId(direct)) return@runCatching direct

        val sm = manager(context) ?: return@runCatching SubscriptionManager.INVALID_SUBSCRIPTION_ID
        val active = runCatching { sm.getActiveSubscriptionInfoForSimSlotIndex(slot) }
            .getOrNull()
        active?.subscriptionId
            ?.takeIf {
                SubscriptionManager.isValidSubscriptionId(it) &&
                    SubscriptionManager.getSlotIndex(it) == slot
            }
            ?: SubscriptionManager.INVALID_SUBSCRIPTION_ID
    }.getOrDefault(SubscriptionManager.INVALID_SUBSCRIPTION_ID)

    /** The slot whose SIM is in a call, or 0 when Android says none is: Windows numbers the call's executor by it. */
    fun slotInCall(context: Context): Int {
        val tm = telephony(context) ?: return 0
        val slot = runCatching {
            (0 until MAX).firstOrNull { slot ->
                val subId = subscriptionForSlot(context, slot)
                SubscriptionManager.isValidSubscriptionId(subId) &&
                    callState(tm, subId) != TelephonyManager.CALL_STATE_IDLE
            }
        }.getOrNull()
        return slot ?: 0
    }

    /** A manager for one subscription: the only public way to ask a single SIM about its own call. */
    private fun callState(tm: TelephonyManager, subId: Int): Int =
        runCatching { tm.createForSubscriptionId(subId).callState }.getOrDefault(TelephonyManager.CALL_STATE_IDLE)

    /** The Windows slot a subscription is in, or -1 when Android does not know it. */
    fun slotForSubscription(context: Context, subId: Int): Int = runCatching {
        if (!SubscriptionManager.isValidSubscriptionId(subId)) return@runCatching -1
        SlotOrder.map(SubscriptionManager.getSlotIndex(subId), swapped(context))
    }.getOrDefault(-1)
}
