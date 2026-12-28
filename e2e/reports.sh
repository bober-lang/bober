# bober test keeps a file's report while what its tests ran is as it was, else reruns those whose code changed: of a
# file read of a time after they started, as one written while they ran; a source written again as it was, as by a
# checkout, or changed; an alias imported; the code a test reaches through a module kept. Each file is written at a time
# of its own in the past, as a file written in the tick of the clock the tests start in reads changed.
n=0
stamp() {
	n=$((n + 1))
	touch -t "$(printf '20200101%02d%02d' $((n / 60)) $((n % 60)))" "$@"
}
ran() { # Of a run of the tests of $1, which ran, by the second line of its log, which a report kept leaves empty.
	rm -f "build/tmp/$1.log"
	"$bober" test "${2:--O1}" "$1" || { echo "exit $?" && return; }
	[ -s "build/tmp/$1.log" ] && sed -n 2p "build/tmp/$1.log" | sed 's/"[^"]*data.txt"/data.txt/' || echo kept
}
put() { # Writes $2 to $1 if it holds other.
	if [ "$(cat "$1" 2>/dev/null)" != "$2" ]; then
		printf '%s\n' "$2" > "$1"
		stamp "$1"
	fi
}

printf a > data.txt
touch -t 209901010000 data.txt
put reads.test.bob 'import { readFile } from "std/fs"
test "t" { assert readFile("data.txt") == "a" }'
ran reads.test.bob
ran reads.test.bob

put written.test.bob 'test "t" { assert 1 > 0 }'
ran written.test.bob
rm written.test.bob
put written.test.bob 'test "t" { assert 1 > 0 }'
ran written.test.bob
put written.test.bob 'test "t" { assert 2 > 0 }'
ran written.test.bob

# Switching to a whole-program build or back must run the tests again.
ran written.test.bob -release
ran written.test.bob -release
ran written.test.bob

put each.test.bob 'import { f, g } from "./each"
test "f" { assert f() == 1 }
test "g" { assert g() == 2 }'
put each.bob 'export function f(): i32 { return 1 }

export function g(): i32 { return 2 }'
ran each.test.bob
put each.bob 'export function f(): i32 { return 1 }

export function g(): i32 { return [2][0] }'
ran each.test.bob

put alias.test.bob 'import { N } from "./alias"

test "t" {
	const n: N = 1
	assert n == 1
}'
put alias.bob 'export type N = i32'
ran alias.test.bob
put alias.bob 'export type N = string'
ran alias.test.bob

put reach.test.bob 'import { a, b } from "./mid"

test "a" { assert a() > 0 }

test "b" { assert b() > 0 }'
put mid.bob 'import { Box, K, c, e, f, make, same, v } from "./lib"

export function a(): i32 { return f() + K + v[0] + new Box[string]("x").n() + make().n() + e() + c() }

export function b(): i32 { return same() }'
# Of part $1 of lib, its value at step $i, edited at step $1 + 1.
s() { if [ $1 -lt $i ]; then echo 2; else echo 1; fi; }
for i in 0 0 1 2 3 4 5 6 7 8 9; do
	put lib.bob "import d from \"./d.txt\" @Embed
import { C } from \"./k.h\"

export function f(): i32 { return h() + $(s 0) }

function h(): i32 { return $(s 1) }

export const K = $(s 2)

export let v = [$(s 3)]

export class Box[T] {
	x: T

	constructor(x: T) { this.x = x }

	n(): i32 { return $(s 4) }
}

export interface I { n(): i32 }

class A { n(): i32 { return $(s 5) } }

export function make(): I { return new A() }

export function other(): i32 { return $(s 6) }

export function e(): i32 { return d.length }

export function c(): i32 { return C }

export function same(): i32 { return 1 }"
	put d.txt "$(if [ $(s 7) = 1 ]; then echo a; else echo ab; fi)"
	put k.h "#define C $(s 8)"
	ran reach.test.bob
done
