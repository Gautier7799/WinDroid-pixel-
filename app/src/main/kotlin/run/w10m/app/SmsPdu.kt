package run.w10m.app

/**
 * GSM 03.40 TPDUs, as they come from Android and as Windows hands them over to be sent.
 *
 * Nothing here touches Android, so the parsing is checked by unit tests on a computer (`SmsPduTest`).
 */
object SmsPdu {
    /** A message that arrived (SMS-DELIVER), or one to send (SMS-SUBMIT), decoded. */
    data class Message(
        val deliver: Boolean,
        /** The other end: the sender of a delivered message, the destination of one to send. */
        val address: String,
        val text: String,
        /** TP-SCTS of a delivered message, in milliseconds since the epoch; 0 when it carried none. */
        val timestampMs: Long,
        /** Concatenation of a long message: reference, how many parts, and which part this is (1-based). */
        val ref: Int? = null,
        val total: Int? = null,
        val seq: Int? = null,
        /** "gsm7", "ucs2" or "8bit". */
        val encoding: String = "gsm7",
    )

    private val GSM7 =
        "@£\$¥èéùìòÇ\nØø\rÅåΔ_ΦΓΛΩΠΨΣΘΞ\u001BÆæßÉ !\"#¤%&'()*+,-./0123456789:;<=>?" +
            "¡ABCDEFGHIJKLMNOPQRSTUVWXYZÄÖÑÜ§¿abcdefghijklmnopqrstuvwxyzäöñüà"

    /** The extension table that follows an escape (0x1B) in the 7-bit alphabet. */
    private val GSM7_EXT = mapOf(
        0x0A to "\u000C", 0x14 to "^", 0x28 to "{", 0x29 to "}", 0x2F to "\\", 0x3C to "[", 0x3D to "~",
        0x3E to "]", 0x40 to "|", 0x65 to "€",
    )

    /**
     * A PDU as Android hands it over, whose first octet may or may not be the length of an SMSC: both readings are
     * tried, and the one that yields a sender with a message in it wins.
     */
    fun decodeAny(pdu: ByteArray): Message? {
        val withSmsc = decode(pdu, withSmsc = true)
        if (withSmsc != null && withSmsc.address.isNotEmpty()) return withSmsc
        return decode(pdu, withSmsc = false) ?: withSmsc
    }

    /**
     * The message reference of an SMS-SUBMIT, as Android reports one after sending it, or null if the PDU is not a
     * submit. The SMSC in front is recognised by the octet it is followed by, since Android includes it only sometimes.
     */
    fun submitReference(pdu: ByteArray): Int? = referenceOf(pdu, 1)

    /** The message reference a status report answers, or null if the PDU is not one. */
    fun statusReference(pdu: ByteArray): Int? = referenceOf(pdu, 2)

    private fun referenceOf(pdu: ByteArray, mti: Int): Int? {
        if (pdu.size < 2) return null
        val afterSmsc = 1 + (pdu[0].toInt() and 0xFF)
        for (start in intArrayOf(0, afterSmsc)) {
            if (start + 1 < pdu.size && (pdu[start].toInt() and 0x03) == mti) return pdu[start + 1].toInt() and 0xFF
        }
        return null
    }

    /** Decodes a PDU as Android reports it: with the SMSC in front unless [withSmsc] says otherwise. */
    fun decode(pdu: ByteArray, withSmsc: Boolean = true): Message? = runCatching {
        var i = 0
        if (withSmsc) {
            val n = pdu[0].toInt() and 0xFF
            i = 1 + n
        }
        require(i < pdu.size) { "short pdu" }
        val first = pdu[i].toInt() and 0xFF
        i += 1
        val mti = first and 0x03
        val udhi = (first and 0x40) != 0
        when (mti) {
            0 -> decodeDeliver(pdu, i, udhi)
            1 -> decodeSubmit(pdu, i, udhi, (first and 0x18) shr 3)
            else -> null
        }
    }.getOrNull()

    private fun decodeDeliver(p: ByteArray, start: Int, udhi: Boolean): Message? {
        var i = start
        val (address, next) = readAddress(p, i) ?: return null
        i = next
        i += 1  // TP-PID
        val dcs = p[i++].toInt() and 0xFF
        val scts = readTimestamp(p, i) ?: 0L
        i += 7
        val (text, concat, encoding) = readUserData(p, i, dcs, udhi) ?: return null
        return Message(
            deliver = true,
            address = address,
            text = text,
            timestampMs = scts,
            ref = concat?.ref,
            total = concat?.total,
            seq = concat?.seq,
            encoding = encoding,
        )
    }

    private fun decodeSubmit(p: ByteArray, start: Int, udhi: Boolean, vpf: Int): Message? {
        var i = start
        // TP-MR, the destination address, TP-PID, TP-DCS, a validity period whose length TP-VPF gives, then the text.
        i += 1
        val (address, next) = readAddress(p, i) ?: return null
        i = next
        i += 1  // TP-PID
        val dcs = p[i++].toInt() and 0xFF
        // TP-VPF, 23.040 9.2.3.1: 01 and 10 are a relative period of one octet, 11 an absolute one of seven.
        when (vpf) {
            1, 2 -> i += 1
            3 -> i += 7
            else -> Unit       // 00: no period present
        }
        if (i > p.size) return null
        val (text, concat, encoding) = readUserData(p, i, dcs, udhi) ?: return null
        return Message(
            deliver = false,
            address = address,
            text = text,
            timestampMs = 0L,
            ref = concat?.ref,
            total = concat?.total,
            seq = concat?.seq,
            encoding = encoding,
        )
    }

    private data class Concat(val ref: Int, val total: Int, val seq: Int)

    private fun readAddress(p: ByteArray, at: Int): Pair<String, Int>? {
        if (at >= p.size) return null
        val digits = p[at].toInt() and 0xFF
        if (at + 1 >= p.size) return null
        val toa = p[at + 1].toInt() and 0xFF
        val ton = (toa shr 4) and 0x07
        // A number counts digits, two to an octet; a sender's name counts 7-bit characters, packed whole octets.
        val bytes = if (ton == 5) (digits * 7 + 7) / 8 else (digits + 1) / 2
        if (at + 2 + bytes > p.size) return null
        val sb = StringBuilder()
        if (ton == 5) {
            sb.append(unpack7(p.copyOfRange(at + 2, at + 2 + bytes), 0, digits))
        } else {
            // Two digits to an octet, the lower one first; 0xF is the filler after the last digit, not a digit.
            outer@ for (k in 0 until bytes) {
                val b = p[at + 2 + k].toInt() and 0xFF
                for (v in intArrayOf(b and 0x0F, (b shr 4) and 0x0F)) {
                    if (sb.length >= digits) break@outer
                    when {
                        v <= 9 -> sb.append(v)
                        v == 0x0A -> sb.append('*')
                        v == 0x0B -> sb.append('#')
                        v == 0x0C -> sb.append('a')
                        v == 0x0D -> sb.append('b')
                        v == 0x0E -> sb.append('c')
                        else -> break@outer
                    }
                }
            }
            // International numbers start with '+', as Windows shows them.
            if (ton == 1) sb.insert(0, '+')
        }
        return sb.toString() to (at + 2 + bytes)
    }

    private fun readTimestamp(p: ByteArray, at: Int): Long? {
        if (at + 7 > p.size) return null
        fun bcd(i: Int): Int {
            val b = p[at + i].toInt() and 0xFF
            val lo = b and 0x0F
            val hi = (b shr 4) and 0x0F
            return hi * 10 + lo
        }
        val yy = bcd(0)
        val year = if (yy >= 90) 1900 + yy else 2000 + yy
        val month = bcd(1)
        val day = bcd(2)
        val hour = bcd(3)
        val minute = bcd(4)
        val second = bcd(5)
        val tzRaw = p[at + 6].toInt() and 0xFF
        val tzQuarters = ((tzRaw shr 4) and 0x07) * 10 + (tzRaw and 0x0F)
        val tzMinutes = tzQuarters * 15 * (if ((tzRaw and 0x08) != 0) -1 else 1)
        val cal = java.util.Calendar.getInstance(java.util.TimeZone.getTimeZone("UTC"))
        cal.clear()
        cal.set(year, (month - 1).coerceIn(0, 11), day.coerceIn(1, 31), hour, minute, second)
        return cal.timeInMillis - tzMinutes * 60_000L
    }

    private data class UserData(val text: String, val concat: Concat?, val encoding: String)

    private fun readUserData(p: ByteArray, at: Int, dcs: Int, udhi: Boolean): UserData? {
        if (at >= p.size) return null
        val udl = p[at].toInt() and 0xFF
        val body = p.copyOfRange(at + 1, p.size)
        val alphabet = (dcs shr 2) and 0x03  // 0: 7-bit default, 1: 8-bit, 2: UCS2
        var concat: Concat? = null
        var udhBytes = 0
        if (udhi && body.isNotEmpty()) {
            val udhl = body[0].toInt() and 0xFF
            udhBytes = udhl + 1
            var k = 1
            while (k + 1 < udhBytes && k + 1 < body.size) {
                val iei = body[k].toInt() and 0xFF
                val iel = body[k + 1].toInt() and 0xFF
                val data = k + 2
                if (data + iel > body.size) break
                if (iei == 0x00 && iel >= 3) {
                    concat = Concat(body[data].toInt() and 0xFF, body[data + 1].toInt() and 0xFF, body[data + 2].toInt() and 0xFF)
                } else if (iei == 0x08 && iel >= 4) {
                    val ref = ((body[data].toInt() and 0xFF) shl 8) or (body[data + 1].toInt() and 0xFF)
                    concat = Concat(ref, body[data + 2].toInt() and 0xFF, body[data + 3].toInt() and 0xFF)
                }
                k = data + iel
            }
        }
        if (alphabet == 0) {
            // The UD length counts septets, and the header takes whole septets, padded to a septet boundary.
            val headerSeptets = (udhBytes * 8 + 6) / 7
            val raw = if (udhBytes > 0) body.copyOfRange(udhBytes, body.size) else body
            val septets = (udl - headerSeptets).coerceIn(0, 160 * 4)
            val skipBits = if (udhBytes > 0) (headerSeptets * 7 - udhBytes * 8) else 0
            val text = unpack7(raw, skipBits, septets)
            return UserData(text, concat, "gsm7")
        }
        val raw = if (udhBytes > 0) body.copyOfRange(udhBytes, body.size) else body
        return when (alphabet) {
            2 -> {
                val n = minOf(raw.size, udl)
                UserData(String(raw, 0, n - (n % 2), Charsets.UTF_16BE), concat, "ucs2")
            }
            else -> {
                val n = minOf(raw.size, udl)
                UserData(String(raw, 0, n, Charsets.ISO_8859_1), concat, "8bit")
            }
        }
    }

    /** 7-bit characters packed into octets, most significant bit first; [skipBits] are the fill bits of a header. */
    fun unpack7(raw: ByteArray, skipBits: Int, count: Int): String {
        val sb = StringBuilder(count)
        var bit = skipBits
        var escape = false
        while (sb.length < count && (bit + 7) <= raw.size * 8) {
            var v = 0
            for (k in 0 until 7) {
                val pos = bit + k
                val byte = raw[pos ushr 3].toInt() and 0xFF
                val set = (byte shr (pos and 7)) and 1
                v = v or (set shl k)
            }
            bit += 7
            if (escape) {
                sb.append(GSM7_EXT[v] ?: ' ')
                escape = false
            } else if (v == 0x1B) {
                escape = true
            } else {
                sb.append(GSM7[v])
            }
        }
        return sb.toString()
    }
}
