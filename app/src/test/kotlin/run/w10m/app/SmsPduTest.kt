package run.w10m.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * The PDUs are the ones a network and Windows produce: an SMS-DELIVER with its SMSC in front, the two parts of a long
 * message with a concatenation header, a UCS2 message, and an SMS-SUBMIT as Windows hands it over.
 */
class SmsPduTest {
    private fun bytes(hex: String): ByteArray = hex.chunked(2).map { it.toInt(16).toByte() }.toByteArray()

    @Test
    fun `a delivered message is read with its sender and text`() {
        val pdu = bytes("07911326040000F0040B913141630190F80000208062917314080CC8F71D14969741F977FD07")
        val m = SmsPdu.decode(pdu)!!
        assertTrue(m.deliver)
        assertEquals("+13143610098", m.address)
        assertEquals("How are you?", m.text)
        assertEquals("gsm7", m.encoding)
        assertTrue("timestamp should be decoded, not zero", m.timestampMs > 1_500_000_000_000L)
    }

    @Test
    fun `the parts of a long message carry their reference, count and number`() {
        val one = SmsPdu.decode(bytes("07911326040000F0440B913141630190F80000208062917314080D050003420201906536FB0D02"))!!
        val two = SmsPdu.decode(bytes("07911326040000F0440B913141630190F80000208062917314080C050003420202EE6F399B0C"))!!
        assertEquals("Hello ", one.text)
        assertEquals("world", two.text)
        assertEquals(66, one.ref)
        assertEquals(2, one.total)
        assertEquals(1, one.seq)
        assertEquals(66, two.ref)
        assertEquals(2, two.seq)
    }

    @Test
    fun `a message in UCS2 is read as its own characters`() {
        val m = SmsPdu.decode(bytes("07911326040000F0040B913141630190F80008208062917314080A06450631062D06280627"))!!
        assertEquals("مرحبا", m.text)
        assertEquals("ucs2", m.encoding)
    }

    @Test
    fun `a message Windows wants to send is read with its destination and text`() {
        val m = SmsPdu.decode(bytes("01000C91947101000010000008C834888E2ECBCB"), withSmsc = false)!!
        assertTrue(!m.deliver)
        assertEquals("+491710000001", m.address)
        assertEquals("Hi there", m.text)
    }

    @Test
    fun `a part of a long message to send keeps its place`() {
        val m = SmsPdu.decode(bytes("41000C9194710100001000000B05000311020182C16010"), withSmsc = false)!!
        assertEquals(0x11, m.ref)
        assertEquals(2, m.total)
        assertEquals(1, m.seq)
        assertEquals("AAAA", m.text)
    }

    @Test
    fun `what is not a message is refused instead of guessed`() {
        assertNull(SmsPdu.decode(ByteArray(0)))
        assertNull(SmsPdu.decode(bytes("00")))
        // A status report (TP-MTI 2) is not a message this app can show.
        assertNull(SmsPdu.decode(bytes("0002")))
        // Truncated in the middle of the sender's number.
        assertNull(SmsPdu.decode(bytes("07911326040000F0040B9131416301")))
    }

    @Test
    fun `a PDU without the SMSC in front is read too`() {
        // Android's getPdu() drops the SMSC on some builds; the message must still come out the same.
        val full = bytes("07911326040000F0040B913141630190F80000208062917314080CC8F71D14969741F977FD07")
        val m = SmsPdu.decode(full.copyOfRange(8, full.size), withSmsc = false)!!
        assertEquals("+13143610098", m.address)
        assertEquals("How are you?", m.text)
    }

    @Test
    fun `a message in Arabic that came in two parts is read in both`() {
        val one = SmsPdu.decode(bytes("07911326040000F0440C919471010000100008208062917314081605000333020106450631062D06280627002006280643"))!!
        val two = SmsPdu.decode(bytes("07911326040000F0440C91947101000010000820806291731408180500033302020641064A0020062706440639062706440645"))!!
        assertEquals("مرحبا بك", one.text)
        assertEquals("في العالم", two.text)
        assertEquals(51, one.ref)
        assertEquals(2, one.total)
        assertEquals(1, one.seq)
        assertEquals(2, two.seq)
        assertEquals("ucs2", one.encoding)
    }

    @Test
    fun `the characters of the second alphabet are read as themselves`() {
        val m = SmsPdu.decode(bytes("07911326040000F0040C919471010000100000208062917314080AB54D19B441BDD79B14"))!!
        assertEquals("5€ {ok}", m.text)
        assertEquals("gsm7", m.encoding)
    }

    @Test
    fun `a message of raw data keeps its bytes and says so`() {
        val m = SmsPdu.decode(bytes("07911326040000F0040C9194710100001000042080629173140802C0FF"))!!
        assertEquals("Àÿ", m.text)
        assertEquals("8bit", m.encoding)
    }

    @Test
    fun `a sender can be a name instead of a number`() {
        val m = SmsPdu.decode(bytes("07911326040000F00408D0D637396C7EBBCB00002080629173140802C834"))!!
        assertEquals("Vodafone", m.address)
        assertEquals("Hi", m.text)
    }

    @Test
    fun `a submit that carries its own validity period is read`() {
        val m = SmsPdu.decode(bytes("11000C919471010000100000AA05C8329BFD06"), withSmsc = false)!!
        assertEquals("+491710000001", m.address)
        assertEquals("Hello", m.text)
        assertNull("no concatenation header, so no reference", m.ref)
    }

    @Test
    fun `the reference of the message a report is about is read from the report`() {
        val report = bytes("00062A0C91947101000010208062917314082080629173140800")
        assertEquals(42, SmsPdu.statusReference(report))
        assertNull("a report is not a submit", SmsPdu.submitReference(report))

        val submit = bytes("01000C91947101000010000008C834888E2ECBCB")
        assertEquals(0, SmsPdu.submitReference(submit))
        assertNull("a submit is not a report", SmsPdu.statusReference(submit))
    }

    @Test
    fun `a submit with an absolute validity period is read too`() {
        val m = SmsPdu.decode(bytes("19000C9194710100001000002080629173140805C8329BFD06"), withSmsc = false)!!
        assertEquals("+491710000001", m.address)
        assertEquals("Hello", m.text)
    }
}
