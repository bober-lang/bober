# A shared library is loaded by a C program: it exports what is tagged @C and what starts it alone, so that two of them in
# one process, each with a run time and a heap of its own, take nothing of each other's.
if [ "$(uname)" = Darwin ]; then
	so=dylib libc=
else
	so=so libc="-sysroot /"
	[ -n "$(find /usr/lib /lib -name Scrt1.o 2> /dev/null)" ] || exit 77
fi
command -v cc > /dev/null || exit 77
echo '{ "name": "@example.com/shared", "c": { "twice": { "src": ".", "include": ["."] } } }' > bober.pkg
echo 'int twice(int x) { return 2 * x; }' > twice.c
cat > one.bob <<'X'
import { GC } from "std/runtime"
import { twice } from "./twice.c"

const words = ["zero", "one"]
let calls = 0

function add(a: i32, b: i32): i32 @C["one_add"] {
	calls++
	return twice(a) + b + words.length
}

/// Collects while the caller's frames, which are not Bober's, are below.
function churn(n: i32): i32 @C["one_churn"] {
	let kept: string[] = []
	for (const i of 0 ... n) {
		kept.push(`${i}`)
		if (kept.length > 100) { kept = [] }
	}
	GC.collect()
	return kept.length + calls
}

function sum(n: i32): i32 {
	let s = 0
	for (const i of 1 ... n) { s += i }
	return s
}

function main() {
	print("one starts")
	print(`${await spawn sum(100)}`)
}
X
sed 's/one/two/g; s/words.length/100/' one.bob > two.bob
cat > app.c <<'X'
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
typedef int I(int, char **), F(int, int), G(int);
static void *sym(void *lib, const char *name) {
	void *s = dlsym(lib, name);
	return s ? s : (puts(dlerror()), exit(1), s);
}
int main(int argc, char **argv) {
	setvbuf(stdout, 0, _IONBF, 0);
	void *a = dlopen(argv[1], RTLD_NOW | RTLD_GLOBAL), *b = dlopen(argv[2], RTLD_NOW | RTLD_GLOBAL);
	if (!a || !b) return puts(dlerror()), 1;
	printf("%d\n", ((I *)sym(a, "bober_init"))(argc, argv));
	printf("%d\n", ((I *)sym(b, "bober_init"))(argc, argv));
	printf("%d %d\n", ((F *)sym(a, "one_add"))(1, 2), ((F *)sym(b, "two_add"))(1, 2));
	printf("%d %d\n", ((G *)sym(a, "one_churn"))(1000000), ((G *)sym(b, "two_churn"))(1000000));
}
X
cat > linked.c <<'X'
#include <stdio.h>
int bober_init(int argc, char **argv);
int one_add(int a, int b);
int main(int argc, char **argv) { return bober_init(argc, argv) || printf("%d\n", one_add(20, 2)) < 0; }
X
one=$("$bober" build -release -shared $libc one.bob 2> first) || { cat first; exit 1; }
basename "$one" .$so
"$bober" build -release -shared $libc -o libtwo.$so two.bob
nm ${libc:+-D} -g "$one" | awk '$2 == "T" { sub(/^_/, "", $3); print $3 }' | sort
nm ${libc:+-D} -g "$one" | awk 'NF == 3 && $2 != "T"'
# A program that loads its C library exports the same but its start.
exe=$("$bober" build -release $libc one.bob)
nm ${libc:+-D} -g "$exe" | awk 'NF == 3 && $2 != "U" { sub(/^_/, "", $3); print $3 }' | sort
"$exe"
cc app.c -o app -ldl
./app "$one" ./libtwo.$so
cc linked.c -o linked "$one" -Wl,-rpath,"$(dirname "$one")"
./linked
# What a library is made of may have an @ in its name, which the linker is not to take a symbol's version to follow.
mkdir a@b
printf embedded > a@b/a.txt
cat > a@b/at.bob <<'X'
import text from "./a.txt" @Embed

class Box[X] {
	static made: X[] = []
	static "@boxes": string[] = ["none"]
	constructor(x: X) { Box[X].made.push(x) }
}

export let boxes = 0

export function box(): i32 {
	boxes++
	const t: { "@type": string } = { "@type": text }
	new Box[{ "@type": string }](t)
	print(`${Box[{ "@type": string }].made} ${Box[{ "%40type": string }].made}`)
	return boxes
}
X
cat > at.bob <<'X'
import { box, boxes } from "./a@b/at"

function main() { print(`${box()} ${boxes}`) }
X
at=$("$bober" build -release -shared $libc at.bob 2> first) || { cat first; exit 1; }
cat > at.c <<'X'
int bober_init(int argc, char **argv);
int main(int argc, char **argv) { return bober_init(argc, argv); }
X
cc at.c -o at "$at" -Wl,-rpath,"$(dirname "$at")"
./at
cp at.bob at@2.bob # whose name those of the run time in its static library end in
"$bober" build -release -archive $libc -o at.a at@2.bob 2> first || { cat first; exit 1; }
nm at.a 2> /dev/null | awk 'NF > 1' > symbols # not the members' names, which have an @ on macOS
grep -q "bober_init" symbols && ! grep @ symbols && echo "no version"
"$bober" build -shared one.bob 2>&1 | head -1
"$bober" build -release -shared -archive one.bob 2>&1 | head -1
