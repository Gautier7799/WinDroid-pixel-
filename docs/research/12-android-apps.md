# 12 Android's apps in Windows

State (2026-12-30): the phone's Android apps can be in Windows' list of apps and on Start, and WinDroid can be the phone's home screen. Both are
off until the user switches them on (Settings > Android apps).

Marks: [measured] has run in the VM; [static] comes from reading code or files; [inferred] there is no direct evidence.
**Scope**: Android 16 virtual machine with 105 apps that a launcher shows, 100 of them open-source apps from F-Droid. Not tried on a real phone.

## 1. What happens

| Step | Who | Section |
|---|---|---|
| The names and icons of the chosen apps become packages in `C:\Data\Programs\W10MAndroid` | `AndroidApps.kt`, `AppPackages.kt`, `Sign.kt` | 2, 5 |
| Windows registers those folders where they are | setup.exe, `mode=android` | 2 |
| Start and the list show them like any app; a tap asks Windows to start the entry's program | Windows, unchanged | |
| The kernel makes no process of that program. It tells the app which entry it was | `kernel/src/nt/android.cpp` | 3 |
| Android opens the app, in full, over Windows | `AndroidApps.open` | 4 |

The Android app runs in Android, as if its launcher had opened it. No window of it is in Windows, and Windows' task switcher does not know it;
Android's does.

## 2. The packages

**Registered as folders.** A folder with an `AppxManifest.xml` is registered as it is (`RegisterPackageAsync(DevelopmentMode)`): nothing is
packed, signed or unpacked. That needs developer mode, like our own apps (11, section 2).

**Many apps in one package.** A manifest may have many `<Application>`. Each is an app of its own in the list, with its own name, icon and
colour, and can be pinned.

| | Windows needs [measured] |
|---|---|
| a package with 1 entry | 0.7 s |
| a package with 100 entries | 6.2 s |
| a package with 101 entries | refused, `80080204` (the manifest is not valid) |
| more than about 20 packages of developers in all, ours and the user's | refused, `80073d11` |

The last line decides it: one package for each app would not only be slow, it would end after some 18 apps. That limit is a value of Windows'
licence policy, which we leave alone.

**Why not all in one.** When one app in a package changes, Windows does the whole package anew, and the user can only uninstall a whole
package. So a package has 24 apps, and there are at most 5; with more than 120 apps the packages grow, up to 100 in each. An app stays in its
package, because a pinned tile belongs to the package; a new one goes to the smallest.

**When Windows has no room.** At the limit Windows does not take a newer version of a package it has either [measured]. Then the smallest of our packages
is removed and the others take its apps; if there is only one, it is removed and registered again. What still does not fit is left out, and
the settings say how many there are and what to do. [measured: with one free place 100 of 105 apps were listed; after a package of the user's
was gone, "Try again" brought the other 5 in 1.0 s.]

**Developer mode is the user's.** setup.exe switches it on for these apps only as it does for our own: once, and never against a "no". The job of
the installer (11) switches it on each time, because the user has asked for that very package; a list that keeps itself up to date must not do so. While
it is off, what is listed stays and opens, nothing new comes, and the settings say why (`80073cff`) [measured].

**Versions.** Each change has a higher version (`1.0.<n>.0`). `list.json` beside the folders says what is in which version; without it everything is made
anew [measured]. Of a replaced version Windows leaves an empty folder in `AppRepository\Packages`; the app takes it away.

**When it is done again.** Android says when an app is installed, updated or removed (3 s later, for they come in groups); also at each start of
Windows, after a change in the settings or of the language. If nothing looks different, Windows is not asked at all. If the user uninstalls one in
Windows, its whole package goes; it comes back a few seconds later, with a hint where single apps can be hidden.

**The job.** `Queue\*.job` with `mode=android`, `loose=<folder>|<folder>`, `pkg_name=<package to remove>|...`, `anew=1`. The answer in `Status` has
`message=<folder>:<HRESULT>|...`. After a removal, or with `anew`, Start is started again: it keeps some of the old pictures when many change at once
[measured with a change of all colours].

**The chosen ones.** All apps at first. An app that is installed later is added (this can be switched off). Whoever has been left out stays
out, also when it is installed again.

## 3. No process: the kernel answers

A tap leads to `NtCreateUserProcess` for the entry's program, with `-ServerName:<Id>.AppX<hash>.mca`. `start_android_app()` looks at the path
first: `\??\C:\Data\Programs\W10MAndroid\...\android.exe`. For every other program it is one comparison, and nothing changes.

- It sends `A <Id>` to the app and returns `STATUS_CANCELLED`. No process, no memory, no DLL, no splash screen of Windows.
- `android.exe` is a line of text. Windows only asks that the file is there [measured].
- The Id is "A" and 12 hexadecimal digits of the SHA-256 of the Android app's name, so it is the same for ever, and pinned tiles stay valid. The
  kernel takes letters and digits only, and the app opens nothing but what it finds under an Id in its own list. A Windows program that starts such an entry
  can therefore open a listed app, as a tap can, and nothing else.
- **Why an error is the right answer**: a success would have to come with a process that somebody waits for. The shell shows no message for the error,
  does not try again, and turns back to where the tap was [measured]. A placeholder that runs and ends at once looks the same, but takes longer and
  costs a process.

30 launches in a row: 30 opened, and as many Windows processes after as before [measured]. The test is `android` in `kernel/tests`.

## 4. Opening, and the way back

- `FLAG_ACTIVITY_NO_ANIMATION`: otherwise Android pushes the app in from the side while Windows' list turns away and back behind it. An animation of
  our own is ignored for a new task [measured].
- `SPLASH_SCREEN_STYLE_SOLID_COLOR` (Android 13 and later): the app's colour, without its icon, until it has drawn. Android 12 shows the icon.
- [measured, single frames of recordings]: about 0.1 s after the tap the app's page is there; its content after about 0.45 s when it was not running, and
  0.28 s when it was. These depend on the app and the device.
- "Zero flashes" is not reached in full: an app that is not running has a page of one colour for as long as it needs to draw.
- Back leads to Windows' list as it was left.
- While WinDroid is pinned (Android's lock task), Android opens no other app. The app says so.

**The home screen.** `.HomeScreen` is a second entrance to the same activity with Android's category HOME. It is switched off in the manifest, and so
WinDroid is not among the launchers, until the user switches it on and answers Android's own question. A "no" there switches it off again.

- Android's Home button comes as a new intent and becomes the Windows key: Start [measured].
- After a restart of the VM Windows began by itself, and Start was there about 3 s after Android was ready [measured]. A phone will take longer.
- **A phone must not be without a way to its apps.** Whenever Windows is off, starting or broken, the page has a link to a plain list of all Android
  apps (`AppsActivity`), which needs nothing of Windows.
- Android asks which home screen to use after it has been switched off here, if there is more than one other [measured].

## 5. The icons

An icon in Windows 10 Mobile is a white sign on a plate in the user's accent colour. Android's are coloured, with a plate of their own shape. `Sign.kt`
makes one of the other, on the phone, without a list of known apps:

1. The app has a layer for icons of one colour (Android 13): that is the sign.
2. An adaptive icon: the front layer is the sign. If it is empty or fills everything, both layers together are taken as a picture.
3. An old icon: the colour that is the same or changes evenly along the shape's edge is the plate; what differs from it is the sign.
4. No sign can be found (photographs, drawings): the picture itself, up to the edges, as games have it in Windows. Its cut corners get the colour of its rim.

Two pictures for each: 176 pixels for the list and small tiles, 300 for the others. They are PNG files with grey and opacity only. The signs take up 66 %
and 42 % of the width, as Windows' own do. Instead of the accent each app can have the colour of its own icon, darkened until white can be read on it.

Looked at one by one: 105 apps. Most look as if they were made for Windows. Weak ones: a sign that consists of a full disc only, and a compass of which the ring is
left. Much of a coloured icon's detail is lost; the style wants it so.

## 6. Measured

| | |
|---|---|
| 105 apps for the first time, into 5 packages | pictures 0.8 s, Windows 11 to 12.5 s |
| one app installed or removed in Android | Windows 1.0 to 2.4 s, after the 3 s of waiting |
| nothing has changed | no job |
| storage for 105 apps, pictures and manifests | about 2.2 MB, 21 KB for each |
| switched off | all packages, tiles and the folder are gone after 5 s |

What saves storage: a line of text instead of a program, grey pictures, no copy of an unchanged picture, no left-over versions.

## 7. Limits, and what is open

- Not tried on a real phone. There, times, memory pressure on Windows in the background, and launchers that insist on being the home screen are open.
- "Recently added" in Windows' list shows all apps of a package after a change of one, because the package is new to Windows.
- Only apps of the phone's main user; none of a work profile.
- Notifications, badges and live tiles of Android apps are not in Windows.
- Android's gestures and its task switcher are as before. With gestures and another home screen than the maker's own some phones lose the animation
  between apps [inferred].
