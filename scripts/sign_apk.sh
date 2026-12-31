#!/usr/bin/env bash
# Signs an APK with the project's key: sign_apk.sh IN.apk OUT.apk
#
#   WINDROID_KEYSTORE       the key; default ~/.windroid-signing/windroid.jks
#   WINDROID_KEY_PASSWORD   its password as it is, which is what the CI sets; takes the place of the file below
#   WINDROID_KEYSTORE_PASS  a file with its password; default: "password" beside the key
#   WINDROID_KEY_ALIAS      the alias in the key; default windroid
#   WINDROID_LINEAGE        the proof that this key follows the one used until 0.7.2; default: signing-lineage.bin beside this script
#
# Android takes an update only from the key of the version before. The proof lets it take one from the first key to this
# one, so an old installation keeps its Windows; it holds no secret. Whoever loses the key cannot update the app any more.
# Only signature scheme 3 can carry the proof; every Android that can run WinDroid (12 and later) has it.
set -euo pipefail
[[ $# = 2 && -f "$1" ]] || { sed -n '2,8s/^# \{0,1\}//p' "$0" >&2; exit 2; }
KEY="${WINDROID_KEYSTORE:-$HOME/.windroid-signing/windroid.jks}" DIR="$(dirname "$KEY")"
ALIAS="${WINDROID_KEY_ALIAS:-windroid}" LINEAGE="${WINDROID_LINEAGE:-$(cd "$(dirname "$0")" && pwd)/signing-lineage.bin}"
PASS="${WINDROID_KEYSTORE_PASS:-$DIR/password}" PASSARG="file:$PASS"
[[ -z "${WINDROID_KEY_PASSWORD:-}" ]] || PASSARG="pass:$WINDROID_KEY_PASSWORD"
[[ -f "$KEY" && ( -n "${WINDROID_KEY_PASSWORD:-}" || -f "$PASS" ) ]] || { echo "no key: $KEY" >&2; exit 1; }
SDK="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}}"
BT="$(ls -d "$SDK"/build-tools/* | sort -V | tail -1)"
follows=(); [[ ! -f "$LINEAGE" ]] || follows=(--lineage "$LINEAGE")
"$BT/apksigner" sign --ks "$KEY" --ks-key-alias "$ALIAS" --ks-pass "$PASSARG" --key-pass "$PASSARG" \
  ${follows[@]+"${follows[@]}"} --min-sdk-version 31 --rotation-min-sdk-version 28 \
  --v1-signing-enabled false --v2-signing-enabled false --out "$2" "$1"
rm -f "$2.idsig"
"$BT/apksigner" verify --min-sdk-version 31 --print-certs "$2" | sed -n 's/^Signer #1 certificate SHA-256 digest: /[sign] /p'
