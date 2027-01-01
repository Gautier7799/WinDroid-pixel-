package run.w10m.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** What arrives by SMS, put together: duplicates, the parts of a long message, the order, and a restart. */
class SmsInboxTest {
    private class Memory : SmsInbox.SmsStore {
        var text = ""
        override fun load(): String = text
        override fun save(state: String) {
            text = state
        }
    }

    private fun part(
        text: String,
        ts: Long = 1_700_000_000_000L,
        ref: Int? = null,
        total: Int? = null,
        seq: Int? = null,
        address: String = "+491710000001",
        slot: Int = 0,
    ) = SmsInbox.Part(slot, address, text, ts, ref, total, seq)

    @Test
    fun `a single message is ready at once`() {
        val inbox = SmsInbox(Memory())
        val r = inbox.add(part("hello"))
        assertTrue(r.accepted)
        assertEquals("hello", r.complete!!.text)
        assertEquals(1, inbox.pending().size)
    }

    @Test
    fun `the same part twice is taken once`() {
        val inbox = SmsInbox(Memory())
        assertTrue(inbox.add(part("hello")).accepted)
        assertFalse("a repeated delivery must be dropped", inbox.add(part("hello")).accepted)
        assertEquals(1, inbox.pending().size)
    }

    @Test
    fun `a long message is whole only when its last part arrives, in any order`() {
        val inbox = SmsInbox(Memory())
        val second = inbox.add(part("world", ref = 7, total = 2, seq = 2))
        assertTrue(second.accepted)
        assertNull("one part of two is not a message", second.complete)
        assertEquals(1, inbox.waitingParts())

        val first = inbox.add(part("Hello ", ref = 7, total = 2, seq = 1))
        val done = first.complete!!
        assertEquals("Hello world", done.text)
        assertEquals(0, inbox.waitingParts())
        assertEquals(1, inbox.pending().size)
    }

    @Test
    fun `a part that arrives twice in a long message is not counted twice`() {
        val inbox = SmsInbox(Memory())
        inbox.add(part("Hello ", ref = 9, total = 3, seq = 1))
        assertFalse(inbox.add(part("Hello ", ref = 9, total = 3, seq = 1)).accepted)
        inbox.add(part(" middle", ref = 9, total = 3, seq = 2))
        val done = inbox.add(part(" end", ref = 9, total = 3, seq = 3)).complete!!
        assertEquals("Hello  middle end", done.text)
    }

    @Test
    fun `messages wait oldest first, and what Windows took is not offered again`() {
        val inbox = SmsInbox(Memory())
        val newer = inbox.add(part("newer", ts = 2_000L)).complete!!
        val older = inbox.add(part("older", ts = 1_000L)).complete!!
        assertEquals(listOf("older", "newer"), inbox.pending().map { it.text })

        inbox.markDelivered(older)
        assertEquals(listOf("newer"), inbox.pending().map { it.text })
        assertEquals(newer.key, inbox.pending().single().key)
    }

    @Test
    fun `what is waiting survives a restart`() {
        val store = Memory()
        val first = SmsInbox(store)
        first.add(part("Hello ", ref = 3, total = 2, seq = 1))
        first.add(part("taken", ts = 5_000L)).let { first.markDelivered(it.complete!!) }

        val second = SmsInbox(store)
        assertEquals("the unfinished long message is still here", 1, second.waitingParts())
        assertTrue("a message Windows took must not come back", second.pending().isEmpty())

        val done = second.add(part("world", ref = 3, total = 2, seq = 2)).complete
        assertNotNull(done)
        assertEquals("Hello world", done!!.text)
    }

    @Test
    fun `the same message on another SIM is another message`() {
        val inbox = SmsInbox(Memory())
        val a = inbox.add(part("same", slot = 0)).complete
        val b = inbox.add(part("same", slot = 1)).complete
        assertNotNull(a)
        assertNotNull(b)
        assertEquals(2, inbox.pending().size)
    }

    @Test
    fun `a long message in Arabic is put together in the order it was sent`() {
        val inbox = SmsInbox(Memory())
        val second = inbox.add(part("في العالم", ref = 51, total = 2, seq = 2))
        assertNull(second.complete)
        val first = inbox.add(part("مرحبا بك", ref = 51, total = 2, seq = 1))
        assertEquals("مرحبا بكفي العالم", first.complete!!.text)
        assertEquals(1, inbox.pending().size)
    }

    @Test
    fun `parts of one message that arrive minutes apart still belong together`() {
        val inbox = SmsInbox(Memory())
        inbox.add(part("Hello ", ts = 1_700_000_010_000L, ref = 5, total = 2, seq = 1))
        val done = inbox.add(part("world", ts = 1_700_000_170_000L, ref = 5, total = 2, seq = 2)).complete
        assertEquals("Hello world", done!!.text)
    }

    @Test
    fun `a reference used again later does not join an older message`() {
        val inbox = SmsInbox(Memory())
        val old = 1_700_000_000_000L
        inbox.add(part("old one", ts = old, ref = 9, total = 2, seq = 1))
        val fresh = inbox.add(part("new one", ts = old + 2 * 60 * 60 * 1000L, ref = 9, total = 2, seq = 2))
        assertNull("a part two hours older belongs to another message", fresh.complete)
        assertEquals(1, inbox.waitingParts())
    }
}
