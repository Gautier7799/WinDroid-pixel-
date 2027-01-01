package run.w10m.app

/**
 * What arrives by SMS, put together: the parts of a long message, the duplicates Android sends twice, the order, and
 * what must survive a restart of the app or of the bridge to Windows.
 *
 * Nothing here touches Android, so it is checked by unit tests on a computer (`SmsInboxTest`).
 */
class SmsInbox(private val store: SmsStore, private val clock: () -> Long = System::currentTimeMillis) {
    /** Where the inbox keeps what it must not forget when the app is killed. */
    interface SmsStore {
        fun load(): String
        fun save(state: String)
    }

    /** One part, as Android handed it over. */
    data class Part(
        val slot: Int,
        val address: String,
        val text: String,
        val timestampMs: Long,
        val ref: Int? = null,
        val total: Int? = null,
        val seq: Int? = null,
        val encoding: String = "gsm7",
    ) {
        /** What makes two deliveries of the same part the same: the network repeats a part on purpose. */
        val key: String
            get() = listOf(slot, address, timestampMs, ref ?: -1, seq ?: -1, encoding, text).joinToString("|")
    }

    /** A message that is whole and waits for Windows. */
    data class Complete(
        val slot: Int,
        val address: String,
        val text: String,
        val timestampMs: Long,
        val key: String,
        val delivered: Boolean = false,
    )

    private val seen = LinkedHashSet<String>()
    private val parts = LinkedHashMap<String, MutableList<Part>>()  // group key -> parts, in arrival order
    private val ready = ArrayList<Complete>()

    init {
        load(store.load())
    }

    /**
     * The group a part belongs to: a long message shares its sender, its reference and its length. The time is not part
     * of it, because the parts of one message can arrive minutes apart; a group whose parts stopped arriving is dropped
     * instead, so that a reference used again later does not join an older message.
     */
    private fun groupKey(p: Part): String =
        if (p.ref == null || p.total == null) "" else "${p.slot}|${p.address}|${p.ref}|${p.total}"

    /** The last time a part of this group arrived, and how long parts may keep arriving before it is given up. */
    private val groupAge = HashMap<String, Long>()
    private val groupLifeMs = 30 * 60 * 1000L

    private fun pruneStale(now: Long) {
        val old = groupAge.filterValues { now - it > groupLifeMs }.keys.toList()
        for (g in old) {
            groupAge.remove(g)
            parts.remove(g)
        }
    }

    /** What adding a part did: whether it was new, and the whole message when this part completed one. */
    data class Result(val accepted: Boolean, val complete: Complete? = null)

    /**
     * Adds a part. A part that was seen before is dropped, which is what keeps a delivery the network repeated from
     * showing up twice; the message comes back when this part completes it.
     */
    fun add(part: Part): Result {
        if (part.key in seen) return Result(false)
        seen.add(part.key)
        trimSeen()
        val group = groupKey(part)
        if (group.isEmpty()) {
            val done = Complete(part.slot, part.address, part.text, part.timestampMs, part.key)
            ready.add(done)
            persist()
            return Result(true, done)
        }
        pruneStale(part.timestampMs)
        groupAge[group] = part.timestampMs
        val list = parts.getOrPut(group) { ArrayList() }
        if (list.any { it.seq == part.seq }) {
            persist()
            return Result(true)
        }
        list.add(part)
        val total = part.total ?: 0
        if (list.size < total) {
            persist()
            return Result(true)
        }
        val ordered = list.sortedBy { it.seq ?: 0 }
        val text = ordered.joinToString("") { it.text }
        val first = ordered.first()
        val key = "$group|$total|${text.hashCode()}"
        if (ready.none { it.key == key }) {
            val done = Complete(first.slot, first.address, text, first.timestampMs, key)
            ready.add(done)
            parts.remove(group)
            groupAge.remove(group)
            persist()
            return Result(true, done)
        }
        parts.remove(group)
        groupAge.remove(group)
        persist()
        return Result(true)
    }

    /** The messages that Windows has not taken yet, oldest first: a message that arrived before comes first. */
    fun pending(): List<Complete> = ready.filter { !it.delivered }.sortedWith(compareBy({ it.timestampMs }, { it.key }))

    /** Windows has taken this message: it is not handed over again after a restart. */
    fun markDelivered(message: Complete) {
        val i = ready.indexOfFirst { it.key == message.key }
        if (i >= 0) ready[i] = ready[i].copy(delivered = true)
        persist()
    }

    /** How many parts of a long message are here, and how many it has: for the log. */
    fun waitingParts(): Int = parts.values.sumOf { it.size }

    fun state(): String = buildString {
        append("v1\n")
        for (k in seen) append("s\t").append(esc(k)).append('\n')
        for ((group, list) in parts) {
            for (p in list) {
                append("p\t").append(esc(group)).append('\t').append(p.slot).append('\t').append(esc(p.address))
                append('\t').append(p.timestampMs).append('\t').append(p.ref ?: -1).append('\t').append(p.total ?: -1)
                append('\t').append(p.seq ?: -1).append('\t').append(esc(p.encoding)).append('\t').append(esc(p.text)).append('\n')
            }
        }
        for (m in ready) {
            append("r\t").append(m.slot).append('\t').append(esc(m.address)).append('\t').append(m.timestampMs)
            append('\t').append(esc(m.key)).append('\t').append(if (m.delivered) 1 else 0).append('\t').append(esc(m.text)).append('\n')
        }
    }

    private fun persist() {
        store.save(state())
    }

    private fun load(text: String) {
        if (text.isBlank()) return
        for (line in text.lineSequence()) {
            val f = line.split('\t')
            when (f.getOrNull(0)) {
                "s" -> if (f.size >= 2) seen.add(unesc(f[1]))
                "p" -> if (f.size >= 10) {
                    val p = Part(
                        slot = f[2].toIntOrNull() ?: continue,
                        address = unesc(f[3]),
                        text = unesc(f[9]),
                        timestampMs = f[4].toLongOrNull() ?: 0L,
                        ref = f[5].toIntOrNull()?.takeIf { it >= 0 },
                        total = f[6].toIntOrNull()?.takeIf { it >= 0 },
                        seq = f[7].toIntOrNull()?.takeIf { it >= 0 },
                        encoding = unesc(f[8]),
                    )
                    val group = unesc(f[1])
                    parts.getOrPut(group) { ArrayList() }.add(p)
                    if (p.timestampMs > (groupAge[group] ?: 0L)) groupAge[group] = p.timestampMs
                }
                "r" -> if (f.size >= 7) {
                    ready.add(
                        Complete(
                            slot = f[1].toIntOrNull() ?: continue,
                            address = unesc(f[2]),
                            text = unesc(f[6]),
                            timestampMs = f[3].toLongOrNull() ?: 0L,
                            key = unesc(f[4]),
                            delivered = f[5] == "1",
                        ),
                    )
                }
            }
        }
    }

    private fun trimSeen() {
        while (seen.size > MAX_SEEN) {
            val it = seen.iterator()
            if (it.hasNext()) {
                it.next()
                it.remove()
            }
        }
    }

    private fun esc(s: String) = s.replace("\\", "\\\\").replace("\t", "\\t").replace("\n", "\\n")

    private fun unesc(s: String): String {
        val sb = StringBuilder(s.length)
        var i = 0
        while (i < s.length) {
            val c = s[i]
            if (c == '\\' && i + 1 < s.length) {
                when (s[i + 1]) {
                    't' -> sb.append('\t')
                    'n' -> sb.append('\n')
                    '\\' -> sb.append('\\')
                    else -> sb.append(s[i + 1])
                }
                i += 2
            } else {
                sb.append(c)
                i += 1
            }
        }
        return sb.toString()
    }

    private companion object {
        /** Enough to recognise a message the network delivers twice, and small enough to write on every part. */
        const val MAX_SEEN = 400
    }
}
