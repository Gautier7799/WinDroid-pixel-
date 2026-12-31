package run.w10m.app

import android.app.role.RoleManager
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager

/**
 * Windows in the place of Android's launcher: the Home button leads to it. Android offers the app for that only after the user has
 * switched it on in the settings, for the entry in the manifest is off until then.
 */
object Home {
    /** Extra: Windows is to be seen as it was left, not with its Start screen. */
    const val AS_IT_IS = "as_it_is"

    /** The entry in the manifest. */
    private const val SCREEN = "run.w10m.app.HomeScreen"

    private fun roles(context: Context) = context.getSystemService(RoleManager::class.java)

    fun held(context: Context) = roles(context)?.isRoleHeld(RoleManager.ROLE_HOME) == true

    fun offer(context: Context, yes: Boolean) = context.packageManager.setComponentEnabledSetting(
        ComponentName(context.packageName, SCREEN),
        if (yes) PackageManager.COMPONENT_ENABLED_STATE_ENABLED else PackageManager.COMPONENT_ENABLED_STATE_DEFAULT, PackageManager.DONT_KILL_APP,
    )

    /** Android's question whether this is to be the home screen; null where there is none. */
    fun question(context: Context): Intent? = roles(context)?.takeIf { it.isRoleAvailable(RoleManager.ROLE_HOME) }?.createRequestRoleIntent(RoleManager.ROLE_HOME)

    /** Leads to Windows. The home screen has a task of its own, which only an intent for the home screen finds. */
    fun windows(context: Context): Intent =
        if (held(context)) Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_HOME).setPackage(context.packageName).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK).putExtra(AS_IT_IS, true)
        else Intent(context, MainActivity::class.java)
}
