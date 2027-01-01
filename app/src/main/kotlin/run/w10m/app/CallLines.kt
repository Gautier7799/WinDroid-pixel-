package run.w10m.app

/**
 * The lines that carry a call between the kernel and the app, and the number a call may be placed with.
 *
 * Nothing here touches Android, so the protocol is checked by unit tests on a computer (`CallLinesTest`), and the
 * kernel checks the same shapes in `kernel/tests/host/call_lines_test.cpp`.
 */
internal object CallLines {
    enum class Action { Dial, Answer, Hangup }

    data class Request(val action: Action, val slot: Int, val token: Int, val number: String = "")

    /**
     * A request from the kernel: `C dial <slot> <token> <number>`, `C answer <slot> <token>` or
     * `C hangup <slot> <token>`. Null when the line does not say all of it, so a damaged line is never acted on.
     */
    fun request(line: String): Request? {
        val f = line.trim().split(' ')
        if (f.size < 4 || f[0] != "C") return null
        val slot = f[2].toIntOrNull() ?: return null
        val token = f[3].toIntOrNull() ?: return null
        return when (f[1]) {
            "dial" -> if (f.size >= 5) Request(Action.Dial, slot, token, f[4]) else null
            "answer" -> Request(Action.Answer, slot, token)
            "hangup" -> Request(Action.Hangup, slot, token)
            else -> null
        }
    }

    /** What the app tells the kernel Android did: anything but "ok" is a refusal. */
    fun result(slot: Int, token: Int, ok: Boolean): String = "C callres $slot $token ${if (ok) "ok" else "fail"}"

    /** Telecom's state as Windows numbers it: 3 ringing, 4 off the hook, 5 no call any more. */
    fun statusOf(androidState: Int): Int = when (androidState) {
        1 -> 3 // CALL_STATE_RINGING
        2 -> 4 // CALL_STATE_OFFHOOK
        else -> 5 // CALL_STATE_IDLE
    }

    fun stateLine(slot: Int, androidState: Int): String = "C call $slot ${statusOf(androidState)}"

    /**
     * The number to give Telecom: digits and the marks a number can carry, nothing else. Null when nothing usable is
     * left, because a call must not be placed to a number this app made up.
     */
    fun dialable(number: String): String? {
        val kept = number.filter { it in "0123456789+*#" }
        return kept.takeIf { it.isNotEmpty() }?.take(40)
    }
}
