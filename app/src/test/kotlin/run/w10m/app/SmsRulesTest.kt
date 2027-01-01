package run.w10m.app

import org.junit.Assert.assertEquals
import org.junit.Test

/** The order of the reasons a message does not leave, which decides what Windows is told. */
class SmsRulesTest {
    @Test
    fun `a message leaves when everything is there`() {
        assertEquals(SmsRules.Stop.None, SmsRules.check(hasPermission = true, validSubscription = true, managerFound = true))
    }

    @Test
    fun `a missing permission is not blamed on the SIM`() {
        assertEquals(
            SmsRules.Stop.NoPermission,
            SmsRules.check(hasPermission = false, validSubscription = true, managerFound = true),
        )
        assertEquals(
            SmsRules.Stop.NoPermission,
            SmsRules.check(hasPermission = false, validSubscription = false, managerFound = false),
        )
    }

    @Test
    fun `a slot without a subscription is not blamed on the SMS manager`() {
        assertEquals(
            SmsRules.Stop.NoSim,
            SmsRules.check(hasPermission = true, validSubscription = false, managerFound = false),
        )
        assertEquals(
            SmsRules.Stop.NoSim,
            SmsRules.check(hasPermission = true, validSubscription = false, managerFound = true),
        )
    }

    @Test
    fun `a subscription without an SMS manager is its own reason`() {
        assertEquals(
            SmsRules.Stop.NoManager,
            SmsRules.check(hasPermission = true, validSubscription = true, managerFound = false),
        )
    }
}
