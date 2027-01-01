package run.w10m.app

import android.app.Activity
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.os.Build
import android.os.Handler
import android.provider.Telephony
import android.telephony.SmsManager
import android.telephony.SubscriptionManager
import android.util.Log
import java.io.File

/**
 * SMS between Android and Windows.
 *
 * In: Android's SMS_RECEIVED broadcast gives the parts of a message. Each part that was not seen before goes to the
 * kernel as `C sms in <slot> <time> <pdu>`, which keeps it and tells Windows, as a modem does: Windows puts the parts
 * of a long message together itself.
 *
 * Out: Windows asks with `C sms send <id> <slot> <pdu>`. The PDU is decoded here, the SIM of that slot is chosen, and
 * the text goes out through that subscription's SmsManager only. The answer comes from Android's own result
 * broadcast, so Windows is told that the message was sent only after Android says so.
 */
class Sms(private val context: Context) {
    private val inbox = SmsInbox(FileStore(File(context.filesDir, "sms-inbox.txt")))
    private var tell: ((String) -> Unit)? = null
    private var results: BroadcastReceiver? = null
    private val waiting = LinkedHashMap<String, Request>()
    private val multipart = LinkedHashMap<String, Group>()
    private var reference = 1
    private val main = Handler(context.mainLooper)

    /** One `C sms send` from Windows. */
    private class Request(val id: String, val slot: Int, val message: SmsPdu.Message)

    /** The parts of a long message that Windows asked to send, until the last one is here. */
    private class Group(val slot: Int, val total: Int, val parts: MutableMap<Int, Request> = LinkedHashMap())

    /** Both permissions this bridge needs: one to hear a message arrive, one to send what Windows asks for. */
    fun hasPermissions(): Boolean =
        hasPermission(android.Manifest.permission.RECEIVE_SMS) && hasPermission(android.Manifest.permission.SEND_SMS)

    fun begin(tell: (String) -> Unit) {
        this.tell = tell
        SmsRelay.current = this
        SmsSpool.drain(context).forEach(tell)
        val filter = IntentFilter().apply {
            addAction(ACTION_SENT)
            addAction(ACTION_DELIVERED)
        }
        val r = object : BroadcastReceiver() {
            override fun onReceive(c: Context, intent: Intent) = onResult(intent, resultCode)
        }
        results = r
        if (Build.VERSION.SDK_INT >= 33) {
            context.registerReceiver(r, filter, Context.RECEIVER_NOT_EXPORTED)
        } else {
            @Suppress("UnspecifiedRegisterReceiverFlag")
            context.registerReceiver(r, filter)
        }
    }

    fun stop() {
        tell = null
        if (SmsRelay.current === this) SmsRelay.current = null
        results?.let { runCatching { context.unregisterReceiver(it) } }
        results = null
        waiting.clear()
        multipart.clear()
    }

    fun hasPermission(permission: String = android.Manifest.permission.RECEIVE_SMS): Boolean =
        context.checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED

    /** A message that arrived, as Android's SMS_RECEIVED gives it. */
    fun onReceive(intent: Intent) {
        val messages = runCatching { Telephony.Sms.Intents.getMessagesFromIntent(intent) }.getOrNull() ?: return
        val subId = subscriptionOf(intent)
        val slot = Sims.slotForSubscription(context, subId).let { if (it < 0) 0 else it }
        var taken = 0
        for (m in messages) {
            val pdu = runCatching { m.getPdu() }.getOrNull() ?: continue
            val message = SmsPdu.decodeAny(pdu) ?: continue
            val part = SmsInbox.Part(
                slot = slot,
                address = message.address,
                text = message.text,
                timestampMs = message.timestampMs,
                ref = message.ref,
                total = message.total,
                seq = message.seq,
                encoding = message.encoding,
            )
            val result = inbox.add(part)
            if (!result.accepted) {
                Log.i(TAG, "part seen before, dropped: ${part.address} ${part.seq}/${part.total}")
                continue
            }
            taken += 1
            val arrived = "C sms in $slot ${part.timestampMs} ${hex(pdu)}"
            tell?.invoke(arrived) ?: SmsSpool.add(context, arrived)
            Log.i(TAG, "sms in slot=$slot from=${part.address} part=${part.seq}/${part.total} ${part.encoding} ${pdu.size}B")
        }
        if (taken == 0) Log.i(TAG, "sms broadcast with nothing new (${messages.size} part(s))")
    }

    /** The subscription a message came in on: Android puts it in the broadcast, under "subscription". */
    private fun subscriptionOf(intent: Intent): Int = runCatching {
        val subId = intent.getIntExtra("subscription", SubscriptionManager.INVALID_SUBSCRIPTION_ID)
        if (SubscriptionManager.isValidSubscriptionId(subId)) subId else SubscriptionManager.getDefaultSubscriptionId()
    }.getOrDefault(SubscriptionManager.INVALID_SUBSCRIPTION_ID)

    /** A command from the kernel. */
    @Synchronized
    fun take(line: String) {
        val f = line.split(' ')
        if (f.size < 3 || f[0] != "C" || f[1] != "sms") return
        when (f[2]) {
            "send" -> {
                if (f.size < 6) {
                    Log.w(TAG, "malformed send: $line")
                    return
                }
                val id = f[3]
                val slot = f[4].toIntOrNull() ?: 0
                val pdu = unhex(f[5]) ?: return refuse(id, "the PDU is not hexadecimal")
                submit(id, slot, pdu)
            }
            else -> Log.w(TAG, "unknown sms command: $line")
        }
    }

    private fun submit(id: String, slot: Int, pdu: ByteArray) {
        val message = SmsPdu.decode(pdu, withSmsc = false)
        if (message == null || message.deliver) {
            refuse(id, "the PDU is not a message to send")
            return
        }
        val request = Request(id, slot, message)
        if (message.total != null && message.total > 1 && message.ref != null) {
            val key = "$slot|${message.ref}|${message.total}"
            val group = multipart.getOrPut(key) {
                Group(slot, message.total).also { g -> main.postDelayed({ expire(key, g) }, PART_TIMEOUT_MS) }
            }
            group.parts[message.seq ?: 1] = request
            if (group.parts.size < group.total) {
                Log.i(TAG, "part ${message.seq}/${group.total} of ${message.address} kept, ${group.parts.size} of ${group.total} here")
                return
            }
            multipart.remove(key)
            val ordered = group.parts.toSortedMap().values.toList()
            send(ordered, multipartText = ordered.map { it.message.text })
            return
        }
        send(listOf(request), multipartText = null)
    }

    /** The other parts did not come: the ones held are answered as failed rather than left waiting. */
    @Synchronized
    private fun expire(key: String, group: Group) {
        if (multipart[key] !== group) return
        multipart.remove(key)
        group.parts.values.forEach { refuse(it.id, "the other parts of the long message did not arrive") }
    }

    /** Sends one message, or all the parts of a long one, through the SIM of the slot it came for. */
    private fun send(requests: List<Request>, multipartText: List<String>?) {
        val first = requests.first()
        val slot = first.slot
        val address = first.message.address
        val subId = Sims.subscriptionForSlot(context, slot)
        val valid = SubscriptionManager.isValidSubscriptionId(subId)
        val manager = if (valid) runCatching { base().createForSubscriptionId(subId) }.getOrNull() else null
        val why = when (SmsRules.check(hasPermission(android.Manifest.permission.SEND_SMS), valid, manager != null)) {
            SmsRules.Stop.NoPermission -> "no permission to send SMS"
            SmsRules.Stop.NoSim -> "no SIM in slot ${slot + 1}"
            SmsRules.Stop.NoManager -> "no SMS manager for subscription $subId"
            SmsRules.Stop.None -> null
        }
        if (why != null || manager == null) {
            requests.forEach { refuse(it.id, why ?: "no SMS manager for subscription $subId") }
            return
        }
        val sent = requests.map { intentFor(ACTION_SENT, it.id) }
        val delivered = requests.map { intentFor(ACTION_DELIVERED, it.id) }
        for (r in requests) waiting[r.id] = r
        try {
            if (multipartText != null && multipartText.size > 1) {
                manager.sendMultipartTextMessage(address, null, ArrayList(multipartText), ArrayList(sent), ArrayList(delivered))
                Log.i(TAG, "sending ${multipartText.size} parts to $address on slot ${slot + 1} (sub $subId)")
            } else {
                manager.sendTextMessage(address, null, first.message.text, sent.first(), delivered.first())
                Log.i(TAG, "sending to $address on slot ${slot + 1} (sub $subId)")
            }
        } catch (e: Exception) {
            requests.forEach { fail(it.id, ERR_GENERIC, "$e") }
        }
    }

    private fun base(): SmsManager = context.getSystemService(SmsManager::class.java)

    private fun intentFor(action: String, id: String): PendingIntent {
        val intent = Intent(action).setPackage(context.packageName).putExtra(EXTRA_ID, id)
        return PendingIntent.getBroadcast(
            context,
            (id.hashCode() and 0x7FFFFFFF),
            intent,
            PendingIntent.FLAG_MUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
    }

    private fun onResult(intent: Intent, code: Int) {
        val id = intent.getStringExtra(EXTRA_ID) ?: return
        val request = waiting[id] ?: return
        when (intent.action) {
            ACTION_SENT -> {
                waiting.remove(id)
                if (code == Activity.RESULT_OK) {
                    // The reference the PDU Android sent carries, so that Windows' send status names the message the
                    // network saw rather than a number counted here.
                    val ref = pduReference(intent, submit = true) ?: reference++
                    tell?.invoke("C sms result $id ok $ref 0")
                    Log.i(TAG, "sent $id to ${request.message.address} on slot ${request.slot + 1} ref=$ref")
                } else {
                    fail(id, errorCode(intent), "Android refused the message")
                }
            }
            ACTION_DELIVERED -> {
                // A delivery report is a second, later answer from the network, about a message that may already have
                // been reported as sent: it is passed on as a report, never as another "sent".
                val ref = pduReference(intent, submit = false) ?: 0
                val ok = code == Activity.RESULT_OK
                tell?.invoke("C sms delivered $ref ${if (ok) "ok" else "fail"}")
                Log.i(TAG, "delivery of $id ref=$ref ${if (ok) "reached the phone" else "failed ($code)"}")
            }
        }
    }

    /** The message reference of the PDU Android reports on: a submit's, or a status report's. */
    private fun pduReference(intent: Intent, submit: Boolean): Int? {
        val pdus = intent.extras?.get("pdus") as? Array<*> ?: return null
        val pdu = pdus.firstOrNull() as? ByteArray ?: return null
        return if (submit) SmsPdu.submitReference(pdu) else SmsPdu.statusReference(pdu)
    }

    private fun errorCode(intent: Intent): Int =
        intent.getIntExtra("errorCode", SmsManager.RESULT_ERROR_GENERIC_FAILURE)

    private fun refuse(id: String, why: String) {
        Log.w(TAG, "not sending $id: $why")
        fail(id, ERR_NOT_SENT, why)
    }

    private fun fail(id: String, code: Int, why: String) {
        tell?.invoke("C sms result $id fail 0 $code")
        Log.w(TAG, "send $id failed ($code): $why")
    }

    /** For the log of the network page: what is waiting to be put together, or to be answered. */
    fun waiting(): String = "inbox ${inbox.waitingParts()} part(s), ${waiting.size} to send, ${multipart.size} long message(s)"

    private class FileStore(private val file: File) : SmsInbox.SmsStore {
        override fun load(): String = runCatching { if (file.isFile) file.readText() else "" }.getOrDefault("")

        override fun save(state: String) {
            runCatching {
                val tmp = File(file.parentFile, file.name + ".tmp")
                tmp.writeText(state)
                if (!tmp.renameTo(file)) {
                    file.delete()
                    tmp.renameTo(file)
                }
            }
        }
    }

    companion object {
        private const val TAG = "WinDroidSms"
        const val ACTION_SENT = "run.w10m.app.SMS_SENT"
        const val ACTION_DELIVERED = "run.w10m.app.SMS_DELIVERED"
        const val EXTRA_ID = "run.w10m.app.SMS_ID"
        const val ERR_NOT_SENT = 100
        const val ERR_GENERIC = 1
        private const val PART_TIMEOUT_MS = 30_000L

        fun hex(bytes: ByteArray): String {
            val sb = StringBuilder(bytes.size * 2)
            for (b in bytes) {
                val v = b.toInt() and 0xFF
                sb.append(HEX[v ushr 4]).append(HEX[v and 0x0F])
            }
            return sb.toString()
        }

        fun unhex(s: String): ByteArray? {
            if (s.length % 2 != 0) return null
            val out = ByteArray(s.length / 2)
            for (i in out.indices) {
                val hi = Character.digit(s[i * 2], 16)
                val lo = Character.digit(s[i * 2 + 1], 16)
                if (hi < 0 || lo < 0) return null
                out[i] = ((hi shl 4) or lo).toByte()
            }
            return out
        }

        private const val HEX = "0123456789ABCDEF"
    }
}

/** The Sms of the running session, for the broadcast receiver, which Android creates on its own. */
object SmsRelay {
    @Volatile var current: Sms? = null
}

/** Android's SMS_RECEIVED, which comes to the app only when it holds RECEIVE_SMS. */
class SmsReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        // With no session running, a Sms of its own has nobody to tell and puts the message aside.
        (SmsRelay.current ?: Sms(context.applicationContext)).onReceive(intent)
    }
}

/** Messages that arrived while Windows was not running, until the next session takes them. The newest 32 are kept. */
private object SmsSpool {
    private fun file(context: Context) = File(context.filesDir, "sms-spool.txt")

    @Synchronized
    fun add(context: Context, line: String) {
        runCatching {
            val f = file(context)
            val lines = if (f.isFile) f.readLines() else emptyList()
            f.writeText((lines + line).takeLast(32).joinToString("\n"))
        }
    }

    @Synchronized
    fun drain(context: Context): List<String> = runCatching {
        val f = file(context)
        val lines = if (f.isFile) f.readLines().filter { it.isNotBlank() } else emptyList()
        f.delete()
        lines
    }.getOrDefault(emptyList())
}
