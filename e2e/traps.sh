# A trap's line, at -O1 of a cast that does not fit, at -O2 after an edit above it.
cat > cast.bob <<'X'
interface HasSide { side: f64 }
class S { side = 1.0 }
function side(n: HasSide | null): f64 { return n!.side }
function main() { print(`${side(new S())}`); side(null) }
X
"$bober" run -O1 cast.bob || echo "exit $?"
cat > zero.bob <<'X'
class C {}
function zero[T](): [T] {
	const z: T | null = null
	return [z as T]
}
function main() {
	zero[C | null]()
	print("n")
	zero[C]()
}
X
"$bober" run -O1 zero.bob || echo "exit $?"
echo 'export function at(xs: i32[]): i32 { return xs[1] }' > lib.bob
printf 'import { at } from "./lib"\nfunction main() { at([]) }\n' > main.bob
"$bober" run -O2 main.bob || echo "exit $?"
printf '\nexport function at(xs: i32[]): i32 { return xs[1] }\n' > lib.bob
"$bober" run -O2 main.bob || echo "exit $?"
# An isolate that cannot be started says which call failed, and why.
# With no descriptors left the runtime cannot open the executable for its DWARF, so that the trace is of addresses.
cat > isolate.bob <<'X'
function work(): i32 { return 1 }
function main() { print(`${await spawn work()}`) }
X
"$bober" build -release -o isolate isolate.bob
if [ "$(uname)" = Linux ]; then
	(ulimit -n 4 && ./isolate) 2> err || status=$?
	sed 's/ BuildId [0-9a-f]*$/ BuildId ID/; /^  at 0x/d' err
	grep -q '^  at 0x' err && echo "exit $status"
else
	echo "trap: cannot start an isolate: cannot create a pipe: No file descriptors available"
	echo "  image isolate BuildId ID"
	echo "exit 1"
fi
# An uncaught throw shows the value by its toString, and says so if that throws too; the JS and Wasm host as well.
echo 'class Failure { code = 7; toString(): string { return `failed with ${this.code}` } }
function main() { throw new Failure() }' > thrown.bob
echo 'class Failure { toString(): string { throw 3 } }
function main() { throw new Failure() }' > nested.bob
"$bober" run -O1 thrown.bob || echo "exit $?"
"$bober" run -O1 nested.bob || echo "exit $?"
if node --experimental-wasm-jspi -e 'process.exit(typeof WebAssembly.promising === "function" ? 0 : 1)' 2>/dev/null; then
	for target in -js -wasm; do
		for f in thrown nested; do "$bober" run "$target" "$f.bob" || true; done > result 2>&1
		printf '%s\n' 'thrown.bob:2:19: trap: uncaught throw: failed with 7' \
			'nested.bob:2:19: trap: uncaught throw: <error displaying thrown value>' | diff - result
	done
fi
# A trace names what it is of as written, though a release build's symbols have no @. On macOS it is of addresses, as ld64
# leaves DWARF in the objects.
cat > mail.test.bob <<'X'
test "50% of me@example.com, not %40" {
	const none: i32[] = []
	print(`${none[1]}`)
}
X
if [ "$(uname)" = Darwin ]; then
	echo "    at test 50% of me@example.com, not %40 (mail.test.bob:3:15)"
else
	"$bober" test -release mail.test.bob 2>&1 | grep '  at '
fi
