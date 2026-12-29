# A crash in C says where, and then the trace of what called it, though the C library's assembly has no unwind tables;
# its address is a multiple of 16, as strlen may read from one before.
told() { ("$bober" "$@" 2>&1 || echo "exit $?") 2>&1 | grep -v 'Segmentation fault' | sed 's/pc 0x[1-9a-f][0-9a-f]*/pc …/'; }
cat > crash.bob <<'X'
import { args } from "std/process"
import { sleep } from "std/time"
import { strlen } from "string.h"

function length(): u64 {
	sleep(1)
	return strlen(32)
}

function main() {
	print("before")
	switch (args()[0]) {
		case "main": length()
		case "fiber": await async length()
		case "isolate": await spawn length()
		case "isolates": {
			const all = [1, 2, 3, 4].map(_ => spawn length())
			for (const a of all) { await a }
		}
	}
}
X
for how in main fiber isolate isolates; do
	told run -O1 crash.bob $how
	told run -O2 crash.bob $how
done
# C functions that throw nothing have an unwind table too; macOS's -release trace is of addresses.
cat > plain.c <<'X'
__attribute__((noinline)) static int load(long p) { return *(volatile int *)p; }
int plain(void) { return load(64) + 1; }
X
cat > plain.bob <<'X'
import { plain } from "./plain.c"

function main() { print(`${plain()}`) }
X
level=-release
[ "$(uname)" = Darwin ] && level=-O2
told run $level plain.bob
# So have functions of Bober, though all of their module throw nothing: here an initializer too large to be inlined.
cat > first.bob <<'X'
class Node {
	next: Node | null = null
}

export class First {
	node: Node | null = null

	constructor(a: i32 = 9, b: i32 = 9, c: i32 = 9, d: i32 = 9, e: i32 = 9, f: i32 = 9, g: i32 = 9, h: i32 = 9) {
		const xs = [1]
		for (const n of [a, b, c, d, e, f, g, h]) {
			for (const i of 0 ... n) {
				const node = new Node()
				node.next = this.node
				this.node = node
				xs[i]++
			}
		}
	}
}
X
cat > outer.bob <<'X'
import { First } from "./first"

export class Outer {
	first: ...First
}
X
cat > quiet.bob <<'X'
import { Outer } from "./outer"

let last: Outer | null = null

function main() { last = new Outer() }
X
# main may be inlined, and its frame then has no name.
for level in -O1 -O2 $level; do told run $level quiet.bob | sed 's/at main (\(.*\))$/at \1/'; done
# So has the C library, in which printf's crash is some functions deep.
cat > show.c <<'X'
#include <stdio.h>
int show(long p) { return printf("%s", (const char *)p) + 1; }
X
cat > printf.bob <<'X'
import { show } from "./show.c"

function main() { print(`${show(64)}`) }
X
for level in -O1 -O2 $level; do told run $level printf.bob; done
# A call of no code, from C inlined.
echo 'static inline int call(long p) { return ((int (*)(void))p)() + 1; }' > call.h
cat > call.bob <<'X'
import { call } from "./call.h"

function main() { call(0) }
X
told run -O1 call.bob
printf 'import { strlen } from "string.h"\n\ntest "crashes" { strlen(32) }\n' > crash.test.bob
told test crash.test.bob
