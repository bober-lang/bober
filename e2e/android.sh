# A package compiles programs and libraries for Android with the NDK the environment names, or its sysroot given; and what
# to do is told where there is no NDK, or no sysroot in what is named.
pkg=$(dirname "$(dirname "$bober")")
[ -d "$pkg/sysroot" ] || exit 77
ndk=${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-$ANDROID_NDK}}
root=$(ls -d "$ndk"/toolchains/llvm/prebuilt/*/sysroot 2> /dev/null) || exit 77
unset ANDROID_NDK_HOME ANDROID_NDK_ROOT ANDROID_NDK
BOBER_CACHE=$PWD/cache
export BOBER_CACHE
echo '{ "name": "@example.com/app", "c": { "log": { "flags": ["-llog"] } } }' > bober.pkg
cat > app.bob <<'E'
import { __android_log_write } from "android/log.h"
import { get } from "std/http"
import { os } from "std/os"

function fetch(): i32 @C["app_fetch"] { return get("https://example.com/").status }

function main() { __android_log_write(4, "app", `${os} ${fetch()}`) }
E
echo "no NDK, or none there"
"$bober" build -release -target arm64-android app.bob || echo "exit $?"
mkdir empty
ANDROID_NDK_HOME=$PWD/empty "$bober" build -release -target arm64-android app.bob 2> err || echo "exit $?"
sed "s,$PWD,DIR,g" err
ANDROID_NDK_HOME=$PWD/none "$bober" build -release -target arm64-android app.bob 2> err || echo "exit $?"
sed "s,$PWD,DIR,g" err

built() { [ "$(od -An -tu1 -j18 -N1 "$1" | tr -d ' ')" = 183 ] && basename "$1"; }
echo "of the environment, then of its sysroot"
export ANDROID_NDK="$ndk"
exe=$("$bober" build -release -target arm64-android app.bob 2> err) || cat err
built "$exe"
grep -c /system/bin/linker64 "$exe"
lib=$("$bober" build -release -shared -target arm64-android app.bob 2> err) || cat err
built "$lib"
unset ANDROID_NDK
[ "$("$bober" build -release -target arm64-android -sysroot "$root" app.bob)" = "$exe" ] && echo "the same"
echo "of a relative path, below the package's root"
ln -s "$ndk" ndk
mkdir src
cd src
[ "$(ANDROID_NDK_HOME=../ndk "$bober" build -release -target arm64-android ../app.bob)" = "$exe" ] && echo "the same"
