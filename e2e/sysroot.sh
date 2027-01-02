# With `-sysroot /` a program, its tests and its debugger use the system's C library and a shared library of a package,
# beside the builds without it, whose files stay as they are; a changed header or library is seen at once.
[ "$(uname)" = Linux ] && command -v cc > /dev/null || exit 77
find /usr/lib /usr/lib64 -name Scrt1.o 2> /dev/null | grep -q . || exit 77
mkdir -p own
cat > bober.pkg <<'X'
{
	"name": "@local/app",
	"c": { "own": { "src": "own", "include": ["."], "flags": ["-L.", "-lown"] } }
}
X
own() { cc -shared -fPIC "-Wl,-soname,$PWD/own/libown.so" -o own/libown.so own.c; }
echo 'int answer(void) { return 42; }' > own.c
printf '#define SCALE 1\nint answer(void);\n' > own/own.h
own
cat > main.bob <<'X'
import { SCALE, answer } from "./own/own.h"
import { Failed, fail } from "./fail"
import { indexOf } from "std/algo"
import { readFile } from "std/fs"

function main() {
	const local = answer() * SCALE
	print(local)
	try {
		fail()
	} catch (e: Failed) {
		print(e.msg)
	}
}

test "of the system's C library" {
	const maps = readFile("/proc/self/maps")
	assert ["/libc.so.6", "/libc-2", "/ld-musl-"].some(f => indexOf(maps, f) >= 0)
}
X
cat > fail.bob <<'X'
export class Failed { msg = "caught" }

export function fail() throws Failed { throw new Failed() }
X
cat > plain.bob <<'X'
import { twice } from "./twice.c"

function main() { print(twice(21)) }
X
mkdir plain && mv plain.bob plain/main.bob && echo '{ "name": "@local/plain" }' > plain/bober.pkg

echo 'int twice(int x) { return 2 * x; }' > plain/twice.c

"$bober" run -sysroot / main.bob > first 2>&1 || cat first # which may say it compiles the runtime
"$bober" run -sysroot / main.bob
"$bober" run -release -sysroot / main.bob
"$bober" test -sysroot / main.bob | tail -1

echo "one build directory for each C library, neither's C compiled again after the other's builds"
all() {
	(cd plain && for r in "" "-sysroot /"; do
		"$bober" run $r main.bob
		"$bober" run -release $r main.bob
	done)
}
files() { find plain/build -name 'glue@*' -type f -exec stat -c '%n %y %s' {} + | sort; }
all
files > before
all
files > after
cmp before after
grep -c 'build/[^/]*+.*glue@' after
ls plain/build | grep -c +

echo "a header, then a library, changed"
sed 's/SCALE 1/SCALE 2/' own/own.h > h && mv h own/own.h
"$bober" run -sysroot / main.bob
echo 'int answer(void) { return 1000; }' > own.c
own
"$bober" run -sysroot / main.bob
"$bober" run -release -sysroot / main.bob

echo "the debugger"
"$bober" dbg -sysroot / -o 'b main.bob:8' -o run -o 'frame variable' -o continue main.bob > session 2>&1 || cat session
grep -c 'stop reason = breakpoint' session
grep -Fx '(i32) local = 2000' session

echo "a library with compressed debug info, as the C library of Alpine Linux is"
mkdir -p packed/own
echo '{ "name": "@local/packed", "c": { "own": { "src": "own", "include": ["."], "flags": ["-L.", "-lpacked"] } } }' \
	> packed/bober.pkg
for i in $(seq 200); do echo "int packed$i(int number) { return number + $i; }"; done > packed.c
cc -g -gz=zlib -c packed.c
readelf -tW packed.o | grep -c ZLIB | sed 's/^[1-9].*/compressed/'
ar rcs packed/own/libpacked.a packed.o
echo 'int packed200(int number);' > packed/own/own.h
cat > packed/main.bob <<'X'
import { packed200 } from "./own/own.h"

function main() { print(packed200(1)) }
X
(cd packed && "$bober" run main.bob && "$bober" run -release main.bob)

echo "libraries that call C functions of the program, one of its package's and the C library, which allocates by its malloc"
mkdir -p back/own
echo '{ "name": "@local/back", "c": { "own": { "src": "own", "include": ["."], "flags": ["-L.", "-lback"] } } }' \
	> back/bober.pkg
printf 'int callback(void);\nint answer(void) { return callback(); }\n' > back.c
cc -shared -fPIC "-Wl,-soname,$PWD/back/own/libback.so" -o back/own/libback.so back.c
echo 'int answer(void);' > back/own/own.h
cat > back/program.c <<'X'
#include "own/own.h"
#include <stdlib.h>
#include <string.h>
static _Alignas(16) char heap[1 << 24];
static size_t used;
static int calls;
void *malloc(size_t size) {
	__atomic_fetch_add(&calls, 1, __ATOMIC_RELAXED);
	return heap + __atomic_fetch_add(&used, (size + 15) & ~(size_t)15, __ATOMIC_RELAXED);
}
void free(void *p) {}
int callback(void) { return 42; }
int copied(void) {
	int before = calls;
	char *(*volatile copy)(const char *) = strdup;
	copy("text");
	return calls - before;
}
X
cat > back/main.bob <<'X'
import { answer } from "./own/own.h"
import { copied } from "./program.c"

function main() { print(`${answer()} ${copied()}`) }
X
(cd back && "$bober" run -release -sysroot / main.bob)

echo "a directory without a C library"
mkdir empty
"$bober" run -sysroot empty main.bob 2>&1 | sed "s,$PWD,DIR,g; s,for [a-z0-9_]*-linux,for CPU-linux,; s,for $(uname -m)\, .*,for CPU,"

# From the installation root, its local builtin/ must not override the runtime selected for -sysroot.
pkg=$(cd "$(dirname "$bober")/.." && pwd -P)
if [ -f "$pkg/lib/version" ]; then
	(
		cd plain
		for d in builtin std vendor src lib; do ln -s "$pkg/$d" "$d"; done
		"$bober" run -sysroot / main.bob > result
		grep -qx 42 result
	)
fi
