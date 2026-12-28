# With `-sysroot /` C++'s exceptions, thrown and caught in a package's library or in the app a library is linked in, are
# unwound by the system's unwinder, which runs destructors on the way, and Bober's by its own, in turns.
[ "$(uname)" = Linux ] && command -v c++ > /dev/null || exit 77
find /usr/lib /usr/lib64 -name Scrt1.o 2> /dev/null | grep -q . || exit 77
cat > bober.pkg <<'X'
{ "name": "@local/cpp", "c": { "own": { "src": "inc", "include": ["inc"], "flags": ["-L..", "-lown", "-l:libstdc++.so.6"] } } }
X
mkdir inc
echo 'int cpp_try(int x);' > inc/own.h
echo '#include "own.h"' > inc/own.c
cat > own.cc <<'X'
#include <stdexcept>
#include <string>
struct Count { int *n; ~Count() { ++*n; } };
static void thrower(int x) { if (x) throw std::runtime_error("cpp " + std::to_string(x)); }
__attribute__((noinline)) static void mid(int x, int *n) { Count c{n}; thrower(x); }
extern "C" int cpp_try(int x) {
	int n = 0;
	try { mid(x, &n); } catch (std::exception &e) { return n * 100 + (int)std::string(e.what()).size(); }
	return 0;
}
X
c++ -O1 -fPIC -c own.cc -o own.o
ar rcs libown.a own.o
cat > main.bob <<'X'
import { cpp_try } from "./inc/own.h"

class Failed { msg = "caught" }

function fail() throws Failed { throw new Failed() }

function go(): i32 @C["lib_go"] {
	try {
		fail()
	} catch (e: Failed) {
		print(e.msg)
	}
	const n = cpp_try(7)
	try {
		fail()
	} catch (e: Failed) {
		print(e.msg)
	}
	return n
}

function main() { print(go()) }
X
cat > app.cc <<'X'
#include <cstdio>
#include <stdexcept>
extern "C" { int bober_init(int, char **); int lib_go(); }
struct Said { ~Said() { std::puts("destroyed"); } };
int main(int argc, char **argv) {
	std::setvbuf(stdout, 0, _IONBF, 0);
	if (bober_init(argc, argv)) return 1;
	try { Said s; throw std::runtime_error("the app's"); } catch (std::exception &e) { std::puts(e.what()); }
	std::printf("%d\n", lib_go());
}
X
"$bober" run -sysroot / main.bob 2> first || cat first # which may say it compiles the runtime
"$bober" run -release -sysroot / main.bob
echo "a shared library"
"$bober" build -release -shared -sysroot / -o libmain.so main.bob
c++ app.cc -o app ./libmain.so -Wl,-rpath,. && ./app
echo "a static library, linked in a program, in one that loads no library, and in a shared one"
"$bober" build -release -archive -sysroot / -o libmain.a main.bob 2> /dev/null # which says it needs libstdc++
c++ app.cc -o app libmain.a libown.a -lpthread -ldl -lm && ./app > linked && cat linked
c++ -static -Wl,--eh-frame-hdr app.cc -o app libmain.a libown.a -lpthread -ldl -lm && ./app | cmp - linked
c++ -shared -o libboth.so -Wl,--whole-archive libmain.a -Wl,--no-whole-archive libown.a -lpthread -ldl -lm
c++ app.cc -o app ./libboth.so -Wl,-rpath,. && ./app | cmp - linked
