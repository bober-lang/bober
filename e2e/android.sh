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
grep -qa android_set_abort_message "$lib" || echo "a trap in an app is not in the report of its crash"
unset ANDROID_NDK
[ "$("$bober" build -release -target arm64-android -sysroot "$root" app.bob)" = "$exe" ] && echo "the same"
mkdir logs
echo '{ "name": "@example.com/logs" }' > logs/bober.pkg
cat > logs/main.bob <<'E'
import { info } from "std/log"

function main() { info("started") }
E
echo "std/log writes to Android's log, whose library a program need not link"
logs=$(cd logs && ANDROID_NDK_HOME="$ndk" "$bober" build -release -target arm64-android main.bob 2> ../err) || cat err
grep -qa __android_log_write "$logs" || echo "it writes elsewhere"
if "$(dirname "$root")"/bin/llvm-readelf -d "$logs" 2> /dev/null | grep "liblog"; then echo "it links it"; fi
echo "with a C++ library CMake builds, whose C++ runtime is linked in, as no device has one; not on arm64 Linux, for which the NDK
has no compilers"
if command -v cmake > /dev/null && command -v ninja > /dev/null; then
	mkdir -p cpp/words
	cat > cpp/bober.pkg <<'E'
{
	"name": "@example.com/cpp",
	"c": {
		"words": {
			"src": "words",
			"cmake": { "version": 6, "cacheVariables": { "CMAKE_BUILD_TYPE": "Release" } },
			"link": ["words::words"],
			"include": ["."]
		}
	}
}
E
	cat > cpp/words/CMakeLists.txt <<'E'
cmake_minimum_required(VERSION 3.20)
project(words CXX)
add_library(words words.cpp)
install(TARGETS words EXPORT words)
install(EXPORT words NAMESPACE words:: FILE wordsConfig.cmake DESTINATION lib/cmake/words)
E
	cat > cpp/words/words.cpp <<'E'
#include <iostream>
#include <sstream>
#include <string>
extern "C" int words(const char *s) {
	std::istringstream in(s);
	std::string w;
	int n = 0;
	try {
		while (in >> w) if (++n > 3) throw n;
	} catch (int m) {
		std::cerr << m << std::endl;
	}
	return n;
}
E
	echo '#ifdef __cplusplus
extern "C"
#endif
int words(const char *s);' > cpp/words/words.h
	cat > cpp/main.bob <<'E'
import { words } from "./words/words.h"

function main() { print(`${words("one two three")} ${words("one two three four five")}`) }
E
	(cd cpp && ANDROID_NDK_HOME="$ndk" "$bober" build -release -target arm64-android main.bob) > log 2>&1 || true
	if [ "$(uname -sm)" = "Linux aarch64" ]; then
		grep -q "CMake libraries cannot be built for Android on arm64 Linux" log && echo main || cat log
	else
		cpp=$(tail -1 log)
		built "$cpp" || cat log
		if grep -qa "libc++_shared" "$cpp"; then echo "it loads libc++_shared.so"; fi
		# whose unwinder crashes on Android 11
		if "$(dirname "$root")"/bin/llvm-readelf --dyn-syms "$cpp" | grep "_Unwind_"; then echo "it unwinds by libc.so"; fi
	fi
else
	echo main
fi
echo "of a relative path, below the package's root"
ln -s "$ndk" ndk
mkdir src
cd src
[ "$(ANDROID_NDK_HOME=../ndk "$bober" build -release -target arm64-android ../app.bob)" = "$exe" ] && echo "the same"
