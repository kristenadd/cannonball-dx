#!/bin/bash
# Builds CannonBall DX for Android with the SDK's command-line tools (no Gradle).
# The APK is 32-bit ARM, for the Arcade1Up Ridge Racer cabinet: see docs/Compiling-On-Android.txt.
#
# Usage: platform/android/build.sh
# Needs: the Android SDK (ANDROID_HOME, or ~/Library/Android/sdk or ~/Android/Sdk) with an NDK, build-tools and a
# platform, a JDK, CMake, Ninja and git.
# Writes build-android/CannonBallDX.apk, signed with the SDK's debug key.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
port=$root/platform/android
out=$root/build-android
abi=armeabi-v7a
min_sdk=24    # 32-bit fseeko

sdk=${ANDROID_HOME:-$HOME/Library/Android/sdk}
[ -d "$sdk" ] || sdk=$HOME/Android/Sdk
newest() { ls -d "$@" | sort -V | tail -1; }
ndk=${ANDROID_NDK:-$(newest "$sdk"/ndk/*)}
tools=$(newest "$sdk"/build-tools/*)
platform=$(newest "$sdk"/platforms/android-*)/android.jar
java_bin=""
if [ -n "${JAVA_HOME:-}" ]; then java_bin=$JAVA_HOME/bin/; fi

version=$(sed -n 's/^#define CANNONBALL_DX_VERSION "\(.*\)"/\1/p' "$root/src/main/globals.hpp")
version_code=${CB_VERSION_CODE:-$(git -C "$root" rev-list --count HEAD 2>/dev/null || echo 1)}

# 1. libSDL2.so and the game, libmain.so
cmake -S "$root" -B "$out/cmake" -G Ninja \
	-DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" \
	-DANDROID_ABI=$abi -DANDROID_PLATFORM=android-$min_sdk -DANDROID_STL=c++_static -DANDROID_ARM_MODE=arm \
	-DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS="-mcpu=cortex-a53" -DCMAKE_CXX_FLAGS="-mcpu=cortex-a53" >/dev/null
cmake --build "$out/cmake" --target cannonball-dx

rm -rf "$out/apk"
mkdir -p "$out/apk/lib/$abi" "$out/apk/assets/roms" "$out/apk/res/mipmap-xxhdpi" "$out/apk/classes" "$out/symbols"
strip=$(newest "$ndk"/toolchains/llvm/prebuilt/*/bin/llvm-strip)
for library in libmain.so libSDL2.so; do
	built=$(find "$out/cmake" -name $library -type f | head -1)
	cp "$built" "$out/symbols/"
	"$strip" --strip-unneeded -o "$out/apk/lib/$abi/$library" "$built"
done

# 2. The game's resources and the icon
cp -R "$root/res" "$out/apk/assets/res"
cp "$root/roms/roms.txt" "$out/apk/assets/roms/"
cp "$root/res/icon.png" "$out/apk/res/mipmap-xxhdpi/icon.png"
if command -v sips >/dev/null; then
	sips -Z 192 "$out/apk/res/mipmap-xxhdpi/icon.png" >/dev/null
fi

# 3. SDL's Java and the activity
sdl_java=$out/cmake/_deps/cannonball_sdl2-src/android-project/app/src/main/java
find "$sdl_java" "$port/src" -name '*.java' >"$out/apk/sources.txt"
"${java_bin}javac" --release 8 -nowarn -Xlint:-options -classpath "$platform" -d "$out/apk/classes" \
	@"$out/apk/sources.txt" 2>&1 | grep -v '^Note:' || true
find "$out/apk/classes" -name '*.class' >"$out/apk/classes.txt"
"$tools/d8" --release --min-api $min_sdk --lib "$platform" --output "$out/apk" @"$out/apk/classes.txt"

# 4. The APK
"$tools/aapt2" compile --dir "$out/apk/res" -o "$out/apk/res.zip"
"$tools/aapt2" link -o "$out/apk/unsigned.apk" -I "$platform" --manifest "$port/AndroidManifest.xml" \
	--version-code "$version_code" --version-name "$version" -A "$out/apk/assets" "$out/apk/res.zip"
(cd "$out/apk" && zip -q unsigned.apk classes.dex && zip -q unsigned.apk lib/$abi/*.so)
"$tools/zipalign" -f -p 4 "$out/apk/unsigned.apk" "$out/apk/aligned.apk"

keystore=$HOME/.android/debug.keystore
if [ ! -f "$keystore" ]; then
	mkdir -p "$(dirname "$keystore")"
	"${java_bin}keytool" -genkeypair -keystore "$keystore" -storepass android -keypass android \
		-alias androiddebugkey -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug,O=Android,C=US"
fi
"$tools/apksigner" sign --ks "$keystore" --ks-pass pass:android --key-pass pass:android \
	--out "$out/CannonBallDX.apk" "$out/apk/aligned.apk"
"$tools/apksigner" verify "$out/CannonBallDX.apk"
echo "Built $out/CannonBallDX.apk ($version, build $version_code)"
