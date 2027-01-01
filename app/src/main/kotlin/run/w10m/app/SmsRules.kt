package run.w10m.app

/**
 * What stops a message from leaving, in the order the checks run.
 *
 * It is kept apart from Android so that the order can be tested: a missing permission must be reported as that, not as
 * a missing SIM, and a slot without a subscription must not be blamed on the SMS manager.
 */
internal object SmsRules {
    enum class Stop { None, NoPermission, NoSim, NoManager }

    fun check(hasPermission: Boolean, validSubscription: Boolean, managerFound: Boolean): Stop = when {
        !hasPermission -> Stop.NoPermission
        !validSubscription -> Stop.NoSim
        !managerFound -> Stop.NoManager
        else -> Stop.None
    }
}
