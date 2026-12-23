# A program links the targets a CMake project installs, with the libraries and linker flags these have, a C library's
# own flags, and once either changes, the new ones, of what is installed now; a flag only lld knows needs a release
# build. A package it installs may need another, and an object library is linked too.
command -v cmake > /dev/null && command -v ninja > /dev/null || exit 77
mkdir -p greet prebuilt
cat > bober.pkg <<'E2'
{
	"name": "@local/app",
	"c": {
		"greet": {
			"src": "greet",
			"cmake": { "version": 6, "cacheVariables": { "CMAKE_BUILD_TYPE": "Release" } },
			"link": ["greet::greet"],
			"include": ["."]
		},
		"prebuilt": { "src": "prebuilt", "include": ["."], "flags": ["-L.", "-ltwice"] }
	}
}
E2
cat > greet/CMakeLists.txt <<'E2'
cmake_minimum_required(VERSION 3.20)
project(greet C)
add_library(inner inner.c)
add_library(greet greet.c)
target_link_libraries(greet PRIVATE inner m)
install(TARGETS greet inner EXPORT greet)
install(EXPORT greet NAMESPACE greet:: FILE greetConfig.cmake DESTINATION lib/cmake/greet)
E2
echo 'int inner(int x) { return x + 1; }' > greet/inner.c
echo 'int inner(int); int greet(int x) { return inner(x); }' > greet/greet.c
echo 'int greet(int x);' > greet/greet.h
echo 'int twice(int x) { return x * 2; }' > twice.c
echo 'int twice(int x);' > prebuilt/twice.h
cc -c twice.c -o twice.o
ar rcs prebuilt/libtwice.a twice.o
cat > main.bob <<'E2'
import { greet } from "./greet/greet.h"
import { twice } from "./prebuilt/twice.h"

function main() { print(`${twice(greet(20))}`) }
E2
last() { "$@" > log 2>&1 && tail -1 log || { s=$?; grep -m1 -oE "no CMake target.*|only a -release.*" log; echo "exit $s"; }; }
last "$bober" run main.bob
last "$bober" run -release main.bob
[ "$(uname)" = Darwin ] && greet=_greet || greet=greet # the symbol of a C function
echo "target_link_options(greet PUBLIC LINKER:-u,$greet)" >> greet/CMakeLists.txt
last "$bober" run main.bob
last "$bober" run -release main.bob
sed 's/greet::greet/greet::gone/' bober.pkg > p && mv p bober.pkg
last "$bober" run main.bob
sed -i.old -e '/target_link_options/d' -e 's/greet::)/hello::)/' -e 's/NAMESPACE greet::/NAMESPACE hello::/' \
	-e 's/FILE greetConfig/FILE helloConfig/' -e 's,cmake/greet,cmake/hello,' -e 's/inner inner.c/inner OBJECT inner.c/' greet/CMakeLists.txt
sed -i.old 's/install(TARGETS greet inner EXPORT greet)/install(TARGETS greet EXPORT greet)\
install(TARGETS inner EXPORT inner OBJECTS DESTINATION lib)\
install(EXPORT inner NAMESPACE inner:: FILE innerConfig.cmake DESTINATION lib\/cmake\/inner)\
install(FILES needs.cmake DESTINATION lib\/cmake\/a RENAME aConfig.cmake)/' greet/CMakeLists.txt
sed -i.old 's/PRIVATE inner m/PRIVATE m/' greet/CMakeLists.txt
echo 'include(CMakeFindDependencyMacro)
find_dependency(hello)
find_dependency(inner)
add_library(a::a INTERFACE IMPORTED)
target_link_libraries(a::a INTERFACE hello::greet)' > greet/needs.cmake
sed 's/greet::gone/greet::greet/' bober.pkg > p && mv p bober.pkg
last "$bober" run main.bob
sed 's/"greet::greet"/"a::a", "inner::inner"/' bober.pkg > p && mv p bober.pkg
echo 'int inner(int x) { return x + 2; }' > greet/inner.c
last "$bober" run main.bob
last "$bober" run -release main.bob
echo 'int twice(int x) { return x * 3; }' > twice.c
cc -c twice.c -o twice.o
ar rcs prebuilt/libthrice.a twice.o
sed 's/-ltwice/-lthrice/' bober.pkg > p && mv p bober.pkg
last "$bober" run main.bob
