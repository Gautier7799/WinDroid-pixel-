package run.w10m.app

/**
 * Windows takes its phone from the first slot. When Android's only SIM is in the second, the two change places, so
 * that Windows sees the card as SIM 1. Nothing about the card is made up.
 */
object SlotOrder {
    fun swapped(first: Boolean, second: Boolean): Boolean = !first && second

    /** From a Windows slot to Android's and back: the same exchange both ways. */
    fun map(slot: Int, swapped: Boolean): Int = if (swapped && slot in 0..1) 1 - slot else slot
}
