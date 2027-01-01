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

    /** The subscription of a slot, or INVALID_SUBSCRIPTION_ID when no SIM is there. */
    fun subscriptionForSlot(context: Context, slot: Int): Int = runCatching {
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

    /** The slot a subscription is in, or -1 when Android does not know it. */
    fun slotForSubscription(subId: Int): Int = runCatching {
        if (SubscriptionManager.isValidSubscriptionId(subId)) SubscriptionManager.getSlotIndex(subId) else -1
    }.getOrDefault(-1)
}
