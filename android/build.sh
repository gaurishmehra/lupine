#!/bin/sh
# Build btssh.apk straight from the SDK tools: aapt2 -> javac -> d8 ->
# zipalign -> apksigner. No Gradle, no Android Gradle Plugin, no network, so
# the same command works on a machine that has only command-line tools.
#
#   ./build.sh            # -> ./btssh.apk, signed with a throwaway key
#
# The signing key is generated once in build/ and is NOT a release key: it is
# for sideloading on your own phone. Keep it if you want to upgrade in place
# without uninstalling.
set -e

HERE=$(cd "$(dirname "$0")" && pwd)
SDK=${ANDROID_SDK_ROOT:-/opt/android-sdk}
BT=${BUILD_TOOLS:-$SDK/build-tools/36.0.0}
PLATFORM=${PLATFORM:-$SDK/platforms/android-35/android.jar}
OUT=$HERE/build

for tool in aapt2 d8 zipalign apksigner; do
	[ -x "$BT/$tool" ] || { echo "missing $BT/$tool (set ANDROID_SDK_ROOT/BUILD_TOOLS)" >&2; exit 1; }
done
[ -f "$PLATFORM" ] || { echo "missing $PLATFORM (set PLATFORM=...)" >&2; exit 1; }

rm -rf "$OUT"
mkdir -p "$OUT/gen" "$OUT/classes" "$OUT/dex"

echo "== aapt2: resources"
"$BT/aapt2" compile --dir "$HERE/res" -o "$OUT/res.zip"

echo "== aapt2: link (manifest + R.java)"
"$BT/aapt2" link \
	-o "$OUT/base.apk" \
	-I "$PLATFORM" \
	--manifest "$HERE/AndroidManifest.xml" \
	--java "$OUT/gen" \
	--min-sdk-version 23 \
	--target-sdk-version 34 \
	--version-code 1 \
	--version-name 1.0 \
	"$OUT/res.zip"

echo "== javac"
javac --release 17 -Xlint:-options \
	-classpath "$PLATFORM" \
	-d "$OUT/classes" \
	$(find "$HERE/src" "$OUT/gen" -name '*.java')

echo "== d8: dex"
"$BT/d8" --release --lib "$PLATFORM" --min-api 23 \
	--output "$OUT/dex" \
	$(find "$OUT/classes" -name '*.class')

echo "== package"
# classes.dex has to sit at the root of the APK. `zip` is not installed
# everywhere (Arch dropped it), so python's zipfile does the same job.
if command -v zip >/dev/null 2>&1; then
	(cd "$OUT/dex" && zip -q "$OUT/base.apk" classes.dex)
else
	python3 - "$OUT/base.apk" "$OUT/dex/classes.dex" <<'PY'
import sys, zipfile
apk, dex = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(apk, "a", zipfile.ZIP_DEFLATED) as z:
    z.write(dex, "classes.dex")
PY
fi
"$BT/zipalign" -f 4 "$OUT/base.apk" "$OUT/aligned.apk"

echo "== sign"
# Beside build.sh, not inside build/: that directory is wiped on every build,
# and a new key means the phone refuses an in-place upgrade.
KEYSTORE=$HERE/btssh.keystore
if [ ! -f "$KEYSTORE" ]; then
	keytool -genkeypair -keystore "$KEYSTORE" \
		-storepass btssh-app -keypass btssh-app -alias btssh \
		-keyalg RSA -keysize 2048 -validity 10000 \
		-dname "CN=btssh" >/dev/null 2>&1
fi
"$BT/apksigner" sign \
	--ks "$KEYSTORE" --ks-pass pass:btssh-app --key-pass pass:btssh-app \
	--out "$HERE/btssh.apk" "$OUT/aligned.apk"

echo "== verify"
"$BT/apksigner" verify --print-certs "$HERE/btssh.apk" | head -4
"$BT/aapt2" dump badging "$HERE/btssh.apk" | head -3
ls -l "$HERE/btssh.apk" | awk '{print "APK:", $NF, $5, "bytes"}'
