package run.w10m.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

/** The protocol that carries a call, as the kernel and the app must both read it. */
class CallLinesTest {
    @Test
    fun `a dial is read with its slot, its token and its number`() {
        val r = CallLines.request("C dial 1 7 +491710000001")!!
        assertEquals(CallLines.Action.Dial, r.action)
        assertEquals(1, r.slot)
        assertEquals(7, r.token)
        assertEquals("+491710000001", r.number)
    }

    @Test
    fun `answer and hang up carry no number`() {
        val a = CallLines.request("C answer 0 8")!!
        assertEquals(CallLines.Action.Answer, a.action)
        assertEquals(0, a.slot)
        assertEquals(8, a.token)
        val h = CallLines.request("C hangup 1 9")!!
        assertEquals(CallLines.Action.Hangup, h.action)
        assertEquals(1, h.slot)
    }

    @Test
    fun `a line that does not say all of it is not acted on`() {
        assertNull("a dial without a number", CallLines.request("C dial 0 5"))
        assertNull("no token", CallLines.request("C answer 0"))
        assertNull("no slot", CallLines.request("C hangup"))
        assertNull("a slot that is not a number", CallLines.request("C dial x 5 123"))
        assertNull("a command the app does not act on", CallLines.request("C hold 0 5"))
        assertNull("another kind of line", CallLines.request("C panel"))
        assertNull("empty", CallLines.request(""))
    }

    @Test
    fun `the answer names the token the request came with`() {
        assertEquals("C callres 1 7 ok", CallLines.result(1, 7, true))
        assertEquals("C callres 0 8 fail", CallLines.result(0, 8, false))
    }

    @Test
    fun `Telecom's three states are the three Windows numbers`() {
        assertEquals(3, CallLines.statusOf(1)) // ringing
        assertEquals(4, CallLines.statusOf(2)) // off the hook
        assertEquals(5, CallLines.statusOf(0)) // idle
        assertEquals(5, CallLines.statusOf(42))
        assertEquals("C call 0 4", CallLines.stateLine(0, 2))
    }

    @Test
    fun `only what a number can carry is dialled`() {
        assertEquals("+491710000001", CallLines.dialable("+49 171 000 001"))
        assertEquals("*100##", CallLines.dialable("*100#,#"))
        assertNull("letters are not a number", CallLines.dialable("CALL me"))
        assertNull("nothing is not a number", CallLines.dialable(""))
        assertEquals(40, CallLines.dialable("1".repeat(60))!!.length)
    }
}
