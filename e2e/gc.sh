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
