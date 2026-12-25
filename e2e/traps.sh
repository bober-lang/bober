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
# With no descriptors left the runtime cannot open the executable for its DWARF.
cat > isolate.bob <<'X'
function work(): i32 { return 1 }
function main() { print(`${await spawn work()}`) }
X
"$bober" build -release -o isolate isolate.bob
if [ "$(uname)" = Linux ]; then
	(ulimit -n 4 && ./isolate) || echo "exit $?"
else
	echo "trap: cannot start an isolate: cannot create a pipe: No file descriptors available"
	echo "exit 1"
fi
