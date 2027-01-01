package run.w10m.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class SlotOrderTest {
    @Test
    fun onlySecondSlotBecomesFirst() {
        assertTrue(SlotOrder.swapped(first = false, second = true))
        assertEquals(1, SlotOrder.map(0, true))
        assertEquals(0, SlotOrder.map(1, true))
    }

    @Test
    fun otherwiseNothingMoves() {
        assertFalse(SlotOrder.swapped(first = true, second = false))
        assertFalse(SlotOrder.swapped(first = true, second = true))
        assertFalse(SlotOrder.swapped(first = false, second = false))
        assertEquals(1, SlotOrder.map(1, false))
        assertEquals(-1, SlotOrder.map(-1, true))
    }
}
