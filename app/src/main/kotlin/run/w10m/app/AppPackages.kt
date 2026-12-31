package run.w10m.app

import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.security.MessageDigest

/** One of the phone's apps as Windows lists it. [id] is what Windows says when it is tapped, [stamp] what its pictures were made from. */
data class Listed(val key: String, val name: String, val small: String, val tile: String, val plate: String, val stamp: String) {
    val id get() = id(key)

    /** Whether Windows would see no difference: an update of an app seldom changes its name or its icon. */
    fun looksLike(other: Listed) = copy(stamp = other.stamp) == other

    companion object {
        /** An Id in a manifest has letters and digits only, and the kernel takes no others (nt/android.cpp). The same for ever: pinned tiles have it. */
        fun id(key: String) = "A" + MessageDigest.getInstance("SHA-256").digest(key.toByteArray()).take(6).joinToString("") { "%02x".format(it) }
    }
}

/** Several apps in one package. [there]: Windows has taken this version. */
data class Group(val number: Int, val version: Int, val apps: List<Listed>, val there: Boolean = false) {
    val name get() = NAME + number

    companion object {
        const val NAME = "WinDroid.Android"

        /** What Windows makes of "CN=W10M". */
        const val PUBLISHER = "rsp95p9r8zdam"
    }
}

/**
 * The packages by which Windows lists Android apps: docs/research/12-android-apps.md, section 2.
 *
 * Windows registers a folder with a manifest as it is, without a file that is packed and signed, and a manifest may name many apps. Both
 * save most of the time, and the second is needed besides: Windows takes no more than about 20 packages from developers, ours and the
 * user's own together. On the other hand Windows does a whole package anew when one app in it changes, and the user can only uninstall
 * a whole one. So there are a few packages of middling size.
 */
class AppPackages(drive: File) {
    private val programs = WindowsFiles.ensureChildIgnoreCase(WindowsFiles.ensureChildIgnoreCase(drive, "Data"), "Programs")
    val root = WindowsFiles.ensureChildIgnoreCase(programs, FOLDER)
    private val list = File(root, "list.json")

    /** Windows has a folder there for each version of a package that is installed. */
    val installed: File? = listOf("Data", "ProgramData", "Microsoft", "Windows", "AppRepository", "Packages")
        .fold(drive as File?) { dir, name -> dir?.let { WindowsFiles.findChildIgnoreCase(it, name) } }

    fun folder(g: Group) = File(root, "${g.number}")
    fun windowsPath(g: Group) = "C:\\Data\\Programs\\$FOLDER\\${g.number}"

    /**
     * The versions of our packages that Windows has, by the package's number. Of a version that was replaced it leaves the folder, with
     * nothing in it but another empty one; those go away here, for there would be one more with each change.
     */
    fun versions(): Map<Int, List<Int>> = installed?.listFiles().orEmpty().mapNotNull { at ->
        val (number, version) = PACKAGE.matchEntire(at.name)?.destructured ?: return@mapNotNull null
        val within = at.listFiles().orEmpty()
        if (within.none { it.isFile }) {
            within.forEach { it.delete() } // only what is empty
            at.delete()
            return@mapNotNull null
        }
        (number.toIntOrNull() ?: return@mapNotNull null) to (version.toIntOrNull() ?: 0)
    }.groupBy({ it.first }, { it.second })

    /** What was written last. A drive that was made anew has none, and so everything begins from the start there. */
    fun read(): List<Group> = try {
        val all = JSONObject(list.readText())
        if (all.getInt("format") != FORMAT) emptyList() else all.getJSONArray("groups").objects().map { g ->
            val apps = g.getJSONArray("apps").objects().map {
                Listed(it.getString("key"), it.getString("name"), it.getString("small"), it.getString("tile"), it.getString("plate"), it.getString("stamp"))
            }
            Group(g.getInt("number"), g.getInt("version"), apps, g.getBoolean("there"))
        }
    } catch (e: Exception) { // there is none, or it was cut off
        emptyList()
    }

    private fun JSONArray.objects() = (0 until length()).map { getJSONObject(it) }

    fun write(groups: List<Group>) {
        val all = JSONArray(groups.map { g ->
            JSONObject().put("number", g.number).put("version", g.version).put("there", g.there).put("apps", JSONArray(g.apps.map {
                JSONObject().put("key", it.key).put("name", it.name).put("small", it.small).put("tile", it.tile).put("plate", it.plate).put("stamp", it.stamp)
            }))
        })
        put(list, JSONObject().put("format", FORMAT).put("groups", all).toString().toByteArray())
    }

    /** What one of the groups has already of an app: nothing is made twice. */
    fun has(g: Group, app: Listed) = File(folder(g), PICTURES).let { File(it, app.small).isFile && File(it, app.tile).isFile }

    /** The group's folder: the pictures, those that were just made or lie elsewhere; the program that a manifest has to name; the manifest. */
    fun write(g: Group, made: Map<String, ByteArray>) {
        val to = File(folder(g), PICTURES)
        for (name in g.apps.flatMap { listOf(it.small, it.tile) }.distinct()) {
            val at = File(to, name)
            if (at.isFile) continue
            put(at, made[name] ?: root.walk().maxDepth(3).firstOrNull { it.name == name && it.isFile }?.readBytes() ?: throw IOException("no picture $name"))
        }
        // Windows asks only that there is a file. The kernel makes no process of it (nt/android.cpp), so it need not be a program.
        File(folder(g), PROGRAM).let { if (!it.isFile) put(it, "Android opens this app: WinDroid, docs/research/12-android-apps.md\r\n".toByteArray()) }
        put(File(folder(g), "AppxManifest.xml"), manifest(g).toByteArray())
    }

    /** Takes away what no group needs any more. Only when Windows has the new versions: until then it shows what is in the old ones. */
    fun tidy(groups: List<Group>) {
        val wanted = groups.associateBy { "${it.number}" }
        for (f in root.listFiles().orEmpty()) {
            if (!f.isDirectory) continue
            val names = wanted[f.name]?.apps?.flatMapTo(HashSet()) { listOf(it.small, it.tile) }
            if (names == null) f.deleteRecursively() else File(f, PICTURES).listFiles().orEmpty().forEach { if (it.name !in names) it.delete() }
        }
        if (groups.isEmpty()) root.deleteRecursively()
    }

    /** A file is there as a whole or not at all, also if Android ends the app now. */
    private fun put(to: File, bytes: ByteArray) {
        to.parentFile?.mkdirs()
        val new = File(to.path + ".new")
        new.writeBytes(bytes)
        if (!new.renameTo(to)) throw IOException("$to")
    }

    companion object {
        const val FOLDER = "W10MAndroid" // and nt/android.cpp
        private const val PROGRAM = "android.exe" // and nt/android.cpp
        private const val PICTURES = "i"

        /** Another manifest than before: then all packages are written anew. */
        private const val FORMAT = 1
        private val PACKAGE = Regex("""${Regex.escape(Group.NAME)}(\d+)_1\.0\.(\d+)\.0_arm64__${Group.PUBLISHER}""", RegexOption.IGNORE_CASE)

        /** So many apps are in a package, unless there would be more than [MOST] packages. */
        const val EACH = 24
        const val MOST = 5

        /** Windows takes no manifest that names more (measured: 100 are taken, 101 are 0x80080204). */
        const val FULL = 100

        /**
         * Where each app goes. Who is in a group stays there, for a tile that is pinned to Start belongs to the package. A new one goes to
         * the smallest group, which costs Windows the least. Groups come back empty when nothing is left in them.
         */
        fun arrange(old: List<Group>, want: List<Listed>, most: Int = MOST): List<Group> {
            val left = want.associateByTo(LinkedHashMap()) { it.key }
            val groups = old.mapTo(ArrayList()) { g -> g.copy(apps = g.apps.filter { it.key in left }.take(FULL).mapNotNull { left.remove(it.key) }) }
            val room = maxOf(EACH, (want.size + most - 1) / most).coerceAtMost(FULL)
            fun fill(g: Group): Group {
                val more = left.values.take(maxOf(0, room - g.apps.size))
                more.forEach { left.remove(it.key) }
                return g.copy(apps = g.apps + more)
            }
            for (i in groups.indices.sortedBy { groups[it].apps.size }) if (left.isNotEmpty()) groups[i] = fill(groups[i])
            while (left.isNotEmpty()) groups += fill(Group(generateSequence(1) { it + 1 }.first { n -> groups.none { it.number == n } }, 0, emptyList()))
            return groups
        }

        /** A name as a manifest may have it: XML's characters only, no blanks at its ends, and nothing that Windows would look up. */
        fun name(label: CharSequence): String {
            val out = StringBuilder()
            var i = 0
            while (i < label.length && out.length < 200) {
                val c = Character.codePointAt(label, i)
                i += Character.charCount(c)
                when {
                    Character.isWhitespace(c) || Character.isSpaceChar(c) -> if (out.isNotEmpty() && out.last() != ' ') out.append(' ')
                    // Signs that nobody sees are in some names, to sort them; Windows would show boxes.
                    Character.getType(c).toByte() in UNSEEN || c == 0xFFFE || c == 0xFFFF -> Unit
                    else -> out.appendCodePoint(c)
                }
            }
            return out.trim().toString().let { if (it.startsWith("ms-resource:", ignoreCase = true)) it.substring(12) else it }
        }

        private val UNSEEN = setOf(Character.CONTROL, Character.FORMAT, Character.SURROGATE, Character.PRIVATE_USE, Character.UNASSIGNED)

        /** The name of a picture is that of its contents: Windows sees another picture only under another name. */
        fun pictureName(bytes: ByteArray, ends: String) = MessageDigest.getInstance("SHA-256").digest(bytes).take(8).joinToString("") { "%02x".format(it) } + ends

        /** Not more than so many characters, and no half of one at the end. */
        private fun short(name: String, most: Int) = if (name.length <= most) name else name.substring(0, if (name[most - 1].isHighSurrogate()) most - 1 else most).trim()

        private fun xml(s: String) = s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace("\"", "&quot;")

        fun manifest(g: Group): String {
            val product = MessageDigest.getInstance("SHA-256").digest(g.name.toByteArray()).take(16).joinToString("") { "%02x".format(it) }
                .replace(Regex("(.{8})(.{4})(.{4})(.{4})(.{12})"), "$1-$2-$3-$4-$5")
            val apps = g.apps.joinToString("") { a ->
                val name = xml(a.name)
                """
    <Application Id="${a.id}" Executable="$PROGRAM" EntryPoint="Android.${a.id}">
      <uap:VisualElements DisplayName="$name" Description="$name" BackgroundColor="${a.plate}" Square150x150Logo="$PICTURES\${a.tile}" Square44x44Logo="$PICTURES\${a.small}">
        <uap:DefaultTile Square71x71Logo="$PICTURES\${a.small}" ShortName="${xml(short(a.name, 40))}"><uap:ShowNameOnTiles><uap:ShowOn Tile="square150x150Logo" /></uap:ShowNameOnTiles></uap:DefaultTile>
        <uap:SplashScreen Image="$PICTURES\${a.small}" />
      </uap:VisualElements>
    </Application>"""
            }
            return """<?xml version="1.0" encoding="utf-8"?>
<!-- Made by WinDroid: the phone's Android apps, for Windows' list. -->
<Package xmlns="http://schemas.microsoft.com/appx/manifest/foundation/windows10" xmlns:mp="http://schemas.microsoft.com/appx/2014/phone/manifest" xmlns:uap="http://schemas.microsoft.com/appx/manifest/uap/windows10" IgnorableNamespaces="uap mp">
  <Identity Name="${g.name}" Publisher="CN=W10M" Version="1.0.${g.version}.0" ProcessorArchitecture="arm64" />
  <mp:PhoneIdentity PhoneProductId="$product" PhonePublisherId="00000000-0000-0000-0000-000000000000" />
  <Properties><DisplayName>Android ${g.number}</DisplayName><PublisherDisplayName>WinDroid</PublisherDisplayName><Logo>$PICTURES\${g.apps.first().small}</Logo></Properties>
  <Dependencies><TargetDeviceFamily Name="Windows.Universal" MinVersion="10.0.14393.0" MaxVersionTested="10.0.15254.0" /></Dependencies>
  <Resources><Resource Language="en-US" /></Resources>
  <Applications>$apps
  </Applications>
</Package>
"""
        }
    }
}
