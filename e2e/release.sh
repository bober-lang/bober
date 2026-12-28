# -release, after an edit, makes anew what another module's changed function changes of it: the catch of a call that
# now throws, a copy of a function whose closure changed.
lib() {
	printf 'export function step(n: i32): i32 {\n'
	printf "$1"
	printf '\tlet s = n\n'
	i=0
	while [ $i -le 20 ]; do
		printf '\ts = s / 2 + %d\n' $i # of small ops or more, so no copy of main's module
		i=$((i + 1))
	done
	printf '\treturn s\n}\n'
}
lib '' > lib.bob
cat > main.bob <<'X'
import { step } from "./lib"

function twice(n: i32): i32 { return step(n) * 2 }

function main() {
	try {
		print(`${twice(1)}`)
	} catch (e: string) {
		print(e)
	}
}
X
"$bober" run -release main.bob
lib '\tif (n > 0) {\n\t\tthrow "thrown"\n\t}\n' > lib.bob
"$bober" run -release main.bob
echo 'export function f(xs: i32[]): i32 { return xs.map(x => x + 1)[0] }' > f.bob
printf 'import { f } from "./f"\n\nfunction main() {\n\tprint(`${f([1])}`)\n}\n' > copies.bob
"$bober" run -release copies.bob
echo 'export function f(xs: i32[]): i32 { return xs.map(x => x + 2)[0] }' > f.bob
"$bober" run -release copies.bob
# -Os, whose modules share one definition of what they copy, has another provide it once an edit has its own not use it.
cat > sum.bob <<'X'
export function sum[T](xs: T[], of: (x: T) => i32): i32 {
	let s = 0
	for (const x of xs) {
		s += of(x)
	}
	return s
}
X
for n in a b; do
	printf 'import { sum } from "./sum"\n\nexport function %s(xs: i32[]): i32 { return sum(xs, x => x * 2) }\n' $n > $n.bob
done
printf 'import { a } from "./a"\nimport { b } from "./b"\n\nfunction main() { print(`${a([1, 2])} ${b([3])}`) }\n' > shared.bob
"$bober" run -release -Os shared.bob
printf 'export function a(xs: i32[]): i32 { return xs.length as i32 }\n' > a.bob
"$bober" run -release -Os shared.bob
printf 'import { sum } from "./sum"\n\nexport function b(xs: i32[]): i32 { return sum(xs, x => x * 3) }\n' > b.bob
printf 'import { sum } from "./sum"\n\nexport function a(xs: i32[]): i32 { return sum(xs, x => x) }\n' > a.bob
"$bober" run -release -Os shared.bob
# Nor does it link mimalloc, but C's malloc of the C library.
"$bober" build -release -Os -o small shared.bob
./small
if grep -q mi_malloc small; then echo "-Os links mimalloc"; fi
# It holds nothing the program does not reach, of Bober or C, though another program of the same modules does; and runs
# the initializers that do something, also those of a module imported by one that holds nothing.
cat > both.c <<'X'
int c_one(void) { return 1; }
int c_two(void) { return 2; }
X
cat > both.bob <<'X'
import { c_one, c_two } from "./both.c"

export function bobOne(): i32 { return c_one() + 40 }

export function bobTwo(): i32 { return c_two() + 40 }
X
cat > said.bob <<'X'
function say(s: string): i32 {
	print(s)
	return 1
}

export const said = say("init")
X
cat > between.bob <<'X'
import { said } from "./said"

const unread = [1.5, 2.5]

export function neverCalled(): f64 { return unread[said] }
X
for n in One Two; do
	printf 'import { neverCalled } from "./between"\nimport { bob%s } from "./both"\n\n' $n > $n.bob
	printf 'function main() {\n\tif (bob%s() == 0) {\n\t\tprint(`${neverCalled()}`)\n\t}\n\tprint(`${bob%s()}`)\n}\n' $n $n >> $n.bob
done
printf 'import { neverCalled } from "./between"\nimport { bobOne } from "./both"\n\n' > unread.bob
printf 'function unused() { print(`${neverCalled()}`) }\n\nfunction main() { print(`${bobOne()}`) }\n' >> unread.bob
without() { # program, then what of Bober and of C it is not to hold
	"$bober" run -release $1.bob
	for s in $2; do
		if grep -q ":$s" build/bin/$1; then echo "$1 has $s"; fi
	done
	[ "$(uname)" = Darwin ] && return # whose linker drops no C
	if tr '\0' '\n' < build/bin/$1 | grep -xq $3; then echo "$1 has $3"; fi
}
without One bobTwo c_two
without Two bobOne c_one
without unread "bobTwo neverCalled unused" c_two
# build -release -emit-llvm writes the LLVM of what it links, a file per module, again as before, but not beside another
# program's.
ll() { CI=1 "$bober" build -release -emit-llvm -o ll $1.bob 2>&1; }
ll unread
ll unread
ls ll | grep -v '%2Fbober\|both.c'
if grep -l 'define.*neverCalled\|define.*bobTwo' ll/*; then echo "ll has what main does not reach"; fi
grep -c 'define.*@main(' ll/main.ll
if ll One; then echo "took another program's directory"; fi
# What a program sees of what it embeds is the same by value.
cp "$(dirname "$0")/../tests/embed.bob" embed.test.bob
"$bober" test -release embed.test.bob
