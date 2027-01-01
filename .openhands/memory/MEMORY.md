# Project memory — WinDroid (`Gautier7799/WinDroid-pixel-`)

WinDroid: runs unmodified Windows 10 Mobile 10.0.15254 ARM64 natively inside an Android app. No root, no VM.
Fork of `WindySha/WinDroid` (GPL-3.0, `main` = 0.8.1 `d7d73d9`), owned by user GAIDI AMJED (Gautier7799).
Kernel = modified PocketNT. Long detail: daily logs (`2026-12-31.md`); old Lawnchair memory archived in `archive/`.

## Layout
`kernel/` C++ user-mode NT kernel + drivers (`driver/{umd,speaker,camera,forwarders}`) + `kernel/tests`;
`app/` Kotlin Android app; `crates/` Rust (`w10m-image`, `w10m-pack`, native screen/sound/camera);
`apps/` C++ programs inside Windows; `provision/`, `scripts/`. Every doc has a `*.zh-CN.md` twin — change both.

## Rules that bite (AGENTS.md / CONTRIBUTING.md)
- Never commit from `work/` or `ref_program/`; run `scripts/check_tree.py` before committing.
- "A system call without an implementation reports itself and fails; it never pretends to have worked."
  (This is what the review bot cites against simulated call/SMS success.)
- Kernel changes need a `kernel/tests` case if a small Windows program can show the difference.
- User-visible text in `app/src/main/res/values` + `values-zh-rCN`.
- `kernel/driver/*` and `apps/` are compiled into programs whose SHA-256 is pinned in
  `crates/w10m-image/profiles` — any edit there needs a rebuild + new checksum.
- `git commit -s` (DCO). One Windows session per drive (a second destroys the registry journal).
- README scope: **telephony, SMS, Bluetooth and NFC are declared not goals** — relevant to upstream PR #79.

## Build (docs/building.md)
Needs: JDK 21, Android SDK platform 36 + build-tools 36.0.0 + NDK 28.2.13676358, cmake>=3.20, ninja, Rust 1.85+ with
`rustup target add aarch64-linux-android`.
```
export ANDROID_HOME=$HOME/android-sdk ANDROID_NDK_HOME=$ANDROID_HOME/ndk/28.2.13676358
kernel/scripts/build.sh                  # -> work/build/kernel/{pocketnt,pntgpu}
cd app && ./gradlew assembleRelease      # Gradle builds the Rust crates itself
for c in crates/*/; do cargo test --locked --manifest-path "$c/Cargo.toml"; done
kernel/tests/run.sh                      # needs a real arm64 device + a Windows drive (not possible here)
```
APK without `work/pack/core.w10p` contains no Windows files (that is the CI shape; never publish a pack).

## Review bot (upstream)
Claude reviews each PR as `github-actions` (*WinDroid Bot*): rules in `.github/review/prompt.md`, at most 3 rounds per PR,
re-armed by a push or a maintainer command. It only reads (`Read`/`Grep`/`Glob`). Answer it in-thread; the next round reads replies.
Drafts are ignored.

## Upstream PR #79 (`feat(cellular)...`, KhanhNguyen9872:feat/dual-sim-cellular-wwan, head 95b4893)
+2606/-66, 23 files: `Cellular.kt` (app), `kernel/src/nt/wwan.cpp` (virtual `\Device\WwanProt`), big add to
`kernel/src/nt/ril.cpp`, plus `wifi.cpp`/`netguard.cpp` Windows-only toggles. Bot review 2026-12-31:
1 Blocker (Dial/SendMsg pretend success, `ril.cpp:716`,`:818`), 1 Major (u32 overflow in WwanProt length checks,
`wwan.cpp:723`), 5 Minor (invented signal data without READ_PHONE_STATE, synthetic IMEI/IMSI/ICCID + Vietnamese SMSC
`+84980000000`, UTF-8 cut by bytes, cellular toggle disagreement + user lock per packet in `netguard.cpp:32`, no docs/kernel test).
Fork branch `work/pixel8-cellular-review-fixes` carries 95b4893 + a series of review fixes (ril/wwan/net/docs).
No PR open in the fork; no issues in the fork.

## Branch `work/sim-sms-transport` (this fork, off e520014) — 2026-12-31
- `c53b4ad` SIM identities: 'C' slot line carries imsi/iccid/msisdn/smsc; WwanProt READY_INFO -> IMSI+ICCID;
  `RIL_GetSMSC` cmd 80 answers the real SMSC or refuses. Also added the missing `#include <thread>` in ril.cpp
  (the review-fix branch did not compile).
- `d700cf7` real calls: cmd 49/50 -> `s C dial|answer|hangup <slot> <token> [number]`, deferred reply on
  `C callres ... ok|fail`, `C call <slot> 3|4|5` -> RIL_NOTIFY_CALLPROGRESSINFO (0x10000118), CALL_PHONE +
  ANSWER_PHONE_CALLS. Docs EN+zh-CN updated.
- Blocked: SMS (RILSENDMSG cmd-79 request layout unknown; needs one device run), incoming caller id, hold.
- Sandbox build verified: SDK 36 + NDK 28.2.13676358 + JDK21 + rust 1.101; `kernel/scripts/build.sh`,
  `./gradlew --no-daemon assembleDebug`, per-crate `cargo test --locked` all pass.

## Fork CI state (2026-12-31)
- Actions is **enabled** on the fork now (3 workflows, dispatch works). Earlier in the day it was disabled (0 workflows).
- `.github/workflows/apk-debug.yml` builds a Debug APK (kernel + assembleDebug), no secret, artifact `WinDroid-debug-<sha>`.
  The release `apk.yml` fails at "Signing key" until the ANDROID_KEYSTORE secret exists.
- Runner images ship build-tools up to 37.0.0; pin the version you install, or apksigner 37 silently refuses v2-only APKs.
- Branch `work/pixel8-cellular-review-fixes` never compiled until `4ce4869`+`cb42f74`: ril.cpp needed
  `#include <thread>`. apk.yml now also builds `work/**` and bootstraps rustup/cmake/SDK for non-GitHub runners.
- Local CI proof: act 0.2.99 + catthehacker/ubuntu:act-24.04, `act push -W .github/workflows/apk.yml
  -P ubuntu-24.04=catthehacker/ubuntu:act-24.04 --bind` from a clone. upload-artifact@v7 cannot run under act.
- APK delivered at prerelease `ci-f201736` (throwaway signing key, versionCode 28 -> not an upgrade install).
