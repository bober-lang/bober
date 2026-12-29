# Refs held across collections that move them: of a function holding many over many calls, in an object, and of one of
# more code than a stack map covers, by TPDE and by LLVM; of main at -release, though libunwind does not know main's
# caller.
{
	printf 'class P {\n\tx: i64 = 0\n}\n\nlet last: P[] = []\n\n'
	printf 'function churn() {\n\tconst ps: P[] = []\n\tfor (const i of 0 ... 16383) {\n\t\tps.push(new P())\n\t}\n\tlast = ps\n}\n\n'
	echo 'function made(): P[] {'
	i=0
	while [ $i -lt 200 ]; do
		printf '\tconst p%d = new P()\n\tp%d.x = %d\n\tchurn()\n' $i $i $i
		i=$((i + 1))
	done
	printf '\tconst ps: P[] = []\n'
	i=0
	while [ $i -lt 200 ]; do
		printf '\tps.push(p%d)\n' $i
		i=$((i + 1))
	done
	printf '\treturn ps\n}\n\n'
	printf 'function main() {\n\tlet sum: i64 = 0\n\tfor (const p of made()) {\n\t\tsum += p.x\n\t}\n\tprint(`${sum}`)\n}\n'
} > many.bob
{
	printf 'class P {\n\tx: i64 = 0\n}\n\nlet last: P[] = []\n\n'
	printf 'function step(p: P, i: i64): i64 {\n\tif (i %% 1000 == 0) {\n\t\tconst ps: P[] = []\n'
	printf '\t\tfor (const _ of 0 ... 99999) {\n\t\t\tps.push(new P())\n\t\t}\n\t\tlast = ps\n\t}\n'
	printf '\tp.x += i\n\treturn p.x\n}\n\nfunction main() {\n\tconst p = new P()\n\tconst q = new P()\n'
	i=0
	while [ $i -lt 8000 ]; do
		printf '\tq.x ^= step(p, %d)\n' $i
		i=$((i + 1))
	done
	printf '\tprint(`${p.x} ${q.x}`)\n}\n'
} > long.bob
for level in -O1 -O2; do
	"$bober" run $level many.bob
	"$bober" run $level long.bob
done
cat > held.bob <<'X'
class Box {
	v = 0
	next: Box | null = null
}

function main() {
	let head: Box | null = null
	for (const i of 0 ... 3000000) {
		const b = new Box()
		b.v = i
		b.next = if (i % 1000 == 1) null else head
		head = b
	}
	let n = 0
	while (head != null) {
		n += head.v & 1
		head = head.next
	}
	print(`${n}`)
}
X
"$bober" run -release held.bob
# A struct held over calls in two branches whose same ends LLVM makes one, so that where they join it is each call's as
# moved, not as it was before.
cat > join.bob <<'X'
import { GC } from "std/runtime"

/// Held by value.
class Site {
	readonly url: string
	private n = 7

	constructor(url: string) { this.url = url }

	/// Collects, and writes over where url was.
	add(s: string): string throws IoError {
		if (s == "") {
			throw new IoError("Protocol", "add", s)
		}
		GC.collect()
		let last = ""
		for (const i of 0 ... 999999) {
			last = `https://registry.example/results/${s}/${i}`
		}
		return last
	}

	publish(s: string, t: string): string throws IoError { return this.add(if (s.length > 9) s else t) }

	close() { print(`${this.url} ${this.n}`) }
}

function run(args: string[]): bool throws IoError {
	if (args.length == 2) {
		const s = new Site(`https://registry.example/packages/${args[0]}`)
		try {
			print(s.add(args[1]))
		} finally {
			s.close()
		}
		return true
	} else if (args.length == 3) {
		const s = new Site(`https://registry.example/packages/${args[0]}`)
		try {
			print(s.publish(args[1], args[2]))
		} finally {
			s.close()
		}
		return true
	}
	return false
}

function main() throws IoError { print(`${run(["a", "add"])} ${run(["b", "publish", "it"])}`) }
X
"$bober" run -release join.bob
# Buffers just over what shares a page: each is counted as the page it takes, and freeing one touches no more of its
# page than it used, so that a program that lets go of them stays small.
cat > big.bob <<'X'
import { RUSAGE_SELF, getrusage, rusage } from "sys/resource.h"
import { args } from "std/process"

let last: u8[] = []

function main() {
	for (const i of 0 ... 20000) {
		last = new u8[](9000)
		last[i % 9000] = 1
	}
	const u = new rusage()
	getrusage(RUSAGE_SELF, u)
	const mib = (u.ru_maxrss as i64) / (if (args()[0] == "Darwin") 1 << 20 else 1 << 10)
	print(if (mib < 24) "small" else `${mib} MiB`)
}
X
# Not by run, as whose process the program would count bober's own peak.
"$bober" build -release -o big big.bob
./big "$(uname)"
# A program told to collect often stays small: what is held of each size takes its own bytes of the pages it is moved
# to, not all of each, and what dies old goes soon, not once there are 64 MiB of it.
cat > old.bob <<'X'
import { args } from "std/process"
import { RUSAGE_SELF, getrusage, rusage } from "sys/resource.h"

class Box { v = 0 }

let bytes: u8[][] = []
let boxes: Box[][] = []
let ring: u8[][] = []
let last: u8[] = []

function peak(): i64 {
	const u = new rusage()
	getrusage(RUSAGE_SELF, u)
	return (u.ru_maxrss as i64) / (if (args()[0] == "Darwin") 1 << 10 else 1)
}

function small(kib: i64, most: i64): string {
	return if (kib < most) "small" else `${kib} KiB`
}

function main() {
	const before = peak()
	for (const i of 1 ... 80) {
		bytes.push(new u8[](i * 100))
		boxes.push(new Box[](i * 12))
	}
	for (const _ of 0 ... 100000) {
		last = new u8[](100)
	}
	// The pages of macOS are of 16 KiB, not 4.
	const held = small(peak() - before, if (args()[0] == "Darwin") 4000 else 1000)
	for (const i of 0 ... 100000) {
		const b = new u8[](i * 97 % 8000 + 1)
		if (i < 64) {
			ring.push(b)
		} else {
			ring[i % 64] = b
		}
	}
	print(`${held} ${small(peak(), 24 << 10)}`)
}
X
"$bober" build -release -o old old.bob
BOBER_GC_EVERY=64kb ./old "$(uname)"
BOBER_GC_EVERY=64q ./old "$(uname)" || echo "exit $?"
# Each probe's note is of code that is there, not of a function the linker dropped, whose address was a small offset.
if [ "$(uname)" = Linux ]; then
	readelf -nW old > notes
	grep -q 'Name: alloc' notes && ! grep 'Location: 0x00000000000[01]' notes && echo "probes in place"
else
	echo "probes in place"
fi

# Freezing constants, the default and "full" each count as a major. "minor" only adds to the total.
cat > collect.bob <<'X'
import { GC } from "std/runtime"

function main() {
	GC.collect()
	GC.collect("full")
	GC.collect("minor")
}
X
BOBER_GC_EVERY=32MB BOBER_GC_STATS=1 "$bober" run collect.bob 2> stats || { cat stats; exit 1; }
sed -n 's/^gc: .*, \([0-9]* collections, [0-9]* major\), .*/\1/p' stats
# A program that waits gives back what it no longer holds, though too little was allocated to collect; not if told when
# to collect. Nor does it hold what a collection zeroed while it was busy, just before it waits.
cat > wait.bob <<'X'
import { free, malloc } from "stdlib.h"
import { memset } from "string.h"
import { startsWith } from "std/algo"
import { readFile } from "std/fs"
import { args } from "std/process"
import { split } from "std/string"
import { second, sleep } from "std/time"

let last: u8[] = []

/// The KiB of memory taken but for what is of files, where the system says so in a file.
function anon(): i64 throws IoError {
	if (args()[0] == "Linux") {
		for (const l of split(readFile("/proc/self/status"), "\n")) {
			if (startsWith(l, "RssAnon")) {
				let n: i64 = 0
				for (const c of l) {
					if (c >= "0" && c <= "9") {
						n = n * 10 + ((c - "0") as i64)
					}
				}
				return n
			}
		}
	}
	return 0
}

function main() throws IoError {
	for (const _ of 0 ... if (args()[1] == "zeroed") 33000 else 16000) {
		last = new u8[](1000)
	}
	last = []
	// Leave 16 MiB free in malloc too, both when collecting and when only giving back zeroed pages.
	const blocks: u64[] = []
	for (const _ of 1 ... 256) {
		blocks.push(memset(malloc(65536), 1, 65536))
	}
	for (const p of blocks) {
		free(p)
	}
	sleep(4 * second)
	const kib = anon()
	print(if (kib < 10000) "small" else `${kib} KiB`)
}
X
"$bober" build -release -o wait wait.bob
"$bober" run -O1 wait.bob "$(uname)" zeroed
BOBER_GC_STATS=1 ./wait "$(uname)" held 2> stats
sed -n 's/^gc: .*, \([0-9]* collections, [0-9]* major\), .*/\1/p' stats
BOBER_GC_EVERY=32mb BOBER_GC_STATS=1 ./wait "$(uname)" held 2> stats > /dev/null
sed -n 's/^gc: .*, \([0-9]* collections, [0-9]* major\), .*/\1/p' stats

# After a 1 ms collection, a single 700 ms outlier must still let the next collection fit a 10 ms wait.
# Two slow collections in a row should change the estimate. Advance the clock only during the collection.
cat > pace.c <<'X'
#include <stdint.h>
#include <time.h>

void bober_reserve(int64_t);
int64_t bober_gc_patience(int64_t);
static int64_t now, step;
int clock_gettime(clockid_t id, struct timespec *t) {
  t->tv_sec = now / 1000000000;
  t->tv_nsec = now % 1000000000;
  now += step;
  return 0;
}
void tick(int64_t ns) { step = ns; }
int eligible(void) {
  now += 1000000000;  // long enough since the last collection to give the pages back
  return bober_gc_patience(10000000) > 0;
}
X
cat > pace.bob <<'X'
import { bober_reserve, eligible, tick } from "./pace.c"
import { GC } from "std/runtime"

let held: u8[] = []

function batch(major: bool) {
	bober_reserve(4 << 20)
	held = new u8[](2 << 20)
	if (major) {
		GC.collect("minor") // enough old to make the next idle collection a major
		bober_reserve(1 << 20)
		held = new u8[](600000)
	}
	held = []
}

function main() {
	for (const major of [false, true]) {
		batch(major)
		for (const i of 0 ... 2) {
			tick(if (i == 0) 500000 else 350000000)
			GC.collect(if (major) "full" else "minor")
			tick(0)
			batch(major)
			assert eligible() == (if (i < 2) 1 else 0)
		}
	}
}
X
"$bober" run -O1 pace.bob

# What is new is zero even where the system can no longer map freed pages anew, as a process has as many mappings as it
# may: an object, and an array where the freed one was a file, mapped to be read. macOS has no such limit.
cat > limit.bob <<'X'
import { MAP_ANON, MAP_PRIVATE, PROT_NONE, PROT_READ, PROT_WRITE, mmap, mprotect } from "sys/mman.h"
import { args } from "std/process"
import { mapFile, writeFile } from "std/fs"
import { GC } from "std/runtime"

class Table {
	left: ...u64[262144]
	right: Table | null = null
}

let table: Table | null = null
let bytes: u8[] = []
let text = ""

function fill() {
	const at = mmap(0, 16 << 30, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0) as u64
	let n: u64 = 0
	while (n < 1 << 20 && mprotect(at + n * 16384, 4096, PROT_READ) == 0) {
		n++
	}
	let last = PROT_READ
	for (const _ of 1 ... 2000000) {
		if ((mmap(0, 4096, last, MAP_PRIVATE | MAP_ANON, -1, 0) as i64) == -1) {
			return
		}
		last ^= PROT_WRITE
	}
}

/// How many values are not `v`.
function other(v: u8): i32 {
	let n = 0
	for (const x of table!.left) {
		n += if (x != v) 1 else 0
	}
	for (const b of bytes) {
		n += if (b != v) 1 else 0
	}
	return n
}

function main() throws IoError {
	const xs = new u8[](200000)
	for (const i of 0 ... 199999) {
		xs[i] = 7
	}
	writeFile("big", String.fromBytes(xs))
	text = mapFile("big")
	if (args()[0] == "Linux") {
		fill()
	}
	let stale = 0
	let changed = 0
	for (const _ of 1 ... 5) {
		table = new Table()
		bytes = new u8[](200000)
		stale += other(0)
		for (const i of 0 ... 262143) {
			table!.left[i] = 9
		}
		for (const i of 0 ... 199999) {
			bytes[i] = 9
		}
		writeFile("big", "new")
		changed += other(9)
		table = null
		bytes = []
		text = ""
		GC.collect("full")
	}
	print(`${stale} stale, ${changed} changed`)
}
X
"$bober" run -O1 limit.bob "$(uname)"
# A collection below an initializer that throws nothing, in a module of no other code: where the refs in its frame are,
# its stack map alone says, whether or not it has an unwind table.
cat > inner.bob <<'X'
export class Node {
	next: Node | null = null
	n = 7
}

export class Inner {
	node: Node | null = null

	constructor(a: i32 = 9, b: i32 = 9, c: i32 = 9, d: i32 = 9, e: i32 = 9, f: i32 = 9, g: i32 = 9, h: i32 = 9) {
		for (const n of [a, b, c, d, e, f, g, h]) {
			for (const _ of 0 ... n) {
				const node = new Node()
				node.next = this.node
				this.node = node
			}
		}
	}
}
X
cat > outer.bob <<'X'
import { Inner } from "./inner"

export class Outer {
	inner: ...Inner
}
X
cat > unthrown.bob <<'X'
import { Outer } from "./outer"

let last: Outer | null = null

function main() {
	let wrong = 0
	for (const _ of 0 ... 1000000) {
		last = new Outer()
		let sum = 0
		for (let n = last?.inner.node; n != null; n = n.next) {
			sum += n.n
		}
		if (sum != 560) {
			wrong++
		}
	}
	print(`${wrong} wrong`)
}
X
for level in -O1 -O2 -release; do "$bober" run $level unthrown.bob; done
