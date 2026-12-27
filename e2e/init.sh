# A diamond through a type-only import and an otherwise empty module. Each module runs once per phase,
# regardless of the order of the imports and of the references in main.
cat > shared.bob <<'X'
export type Id = i32
export function mark(s: string): i32 { print(s); return 1 }
const c = mark("shared const")
let v = mark("shared let")
X
cat > bridge.bob <<'X'
import { Id } from "./shared"
export type Key = Id
X
cat > a.bob <<'X'
import { Key } from "./bridge"
function mark(s: string): Key { print(s); return 1 }
export const a = mark("a const")
let v = mark("a let")
X
cat > b.bob <<'X'
import { mark } from "./shared"
export const b = mark("b const")
let v = mark("b let")
X
cat > unused.bob <<'X'
import { mark } from "./shared"
const c = mark("unused const")
let v = mark("unused let")
X
main() {
	printf 'import { %s } from "./%s"\n' "$1" "$1" "$2" "$2"
	cat <<'X'
import "./unused"
import * as other from "./a"
function mark(s: string): i32 { print(s); return 1 }
let v = mark("main let")
const c = mark("main const")
class C {
	static n = mark("static let")
	static readonly k = mark("static const")
}
let last = mark("last let")
const end = mark("last const")
X
	printf 'function main() { print(%s + %s + c + v) }\n' "$1" "$2"
}
main b a > main.bob
"$bober" run -O1 main.bob > first
cat first
main a b > main.bob
for target in -O1 -O2 -release; do
	"$bober" run "$target" main.bob > result
	diff first result
done
web=""
if node --experimental-wasm-jspi -e 'process.exit(typeof WebAssembly.promising === "function" ? 0 : 1)' 2>/dev/null; then
	web="-js -wasm"
	for target in $web; do
		"$bober" run "$target" main.bob > result
		diff first result
	done
fi
# The same graph from two working directories, also after loading it from cache.
mkdir -p q r
cat > q/a.bob <<'X'
const a = mark()
function mark(): i32 { print("q/a"); return 1 }
X
sed 's|q/a|r/z|' q/a.bob > r/z.bob
cat > q/main.bob <<'X'
import "./a"
import "../r/z"
import * as again from "./x/../a.bob"
function main() {}
X
printf 'r/z\nq/a\n' > expected
for target in -O1 -O1 -release $web; do
	"$bober" run "$target" q/main.bob > result
	diff expected result
	(cd q && "$bober" run "$target" main.bob) > result
	diff expected result
done

# A spawned isolate repeats only the let pass, including the dependencies of the entry module.
cat > worker.bob <<'X'
import "./b"
import "./a"
function work(): i32 { return 42 }
function main() { print(await spawn work()) }
X
"$bober" run -O1 worker.bob > first
cat first
"$bober" run -release worker.bob > result
diff first result

# Static storage belongs to the module even when the class is local to a function.
cat > local.bob <<'X'
function answer(): i32 { return 42 }
function read(): i32 {
	class Local { static count = answer() }
	return Local.count
}
let count = read()
function main() { assert count == 42 }
X
for target in -O1 -release $web; do
	"$bober" run "$target" local.bob
done

# A hidden read must fail at the read, even for a non-null value, before it can escape into a const.
cat > early.bob <<'X'
class Data { port = 8080 }
let data = new Data()
interface Reader { read(): Data }
class Server { read(): Data { return data } }
const reader: Reader = new Server()
const saved = reader.read()
function main() { print(saved.port) }
X
cat > forward.bob <<'X'
interface Reader { read(): i32 }
class Server { read(): i32 { return later } }
const reader: Reader = new Server()
const saved = reader.read()
const later = answer()
function answer(): i32 { return 42 }
function main() { print(saved) }
X
# A numeric literal can fold into read(), but the initialization check must survive.
sed 's/const later = answer()/const later = 42/' forward.bob > folded.bob
sed 's/const later = answer()/const later: i32 = 42/' forward.bob > typed.bob
cat > cycle.bob <<'X'
interface Reader { read(): i32 }
class Server { read(): i32 { return saved + 1 } }
const reader: Reader = new Server()
const saved: i32 = reader.read()
function main() { print(saved) }
X
cat > lazy.bob <<'X'
import { millisecond, sleep } from "std/time"
class Lazy[T] { static n = slow() }
function slow(): i32 { sleep(millisecond); return 42 }
function read(): i32 { return Lazy[i32].n }
function main() { const job = async read(); print(read()); print(await job) }
X
early() {
	if "$bober" run "$target" "$1.bob" > result 2>&1 ||
		! grep -Fq "trap: read of \`$2\` before initialization" result; then
		cat result
		exit 1
	fi
}
for target in -O1 -O2 -release $web; do
	early early data
	early forward later
	early folded later
	early typed later
	early cycle saved
	early lazy n
done

# A hidden read or write must not start a mutable generic static during the const phase.
cat > mutable.bob <<'X'
class L[T] { static n = 7 }
interface R { read(): i32 }
class S { read(): i32 { return L[i32].n } }
const r: R = new S()
const k = r.read()
function main() { print(k) }
X
sed 's/return L\[i32\].n/L[i32].n = 8; return 8/' mutable.bob > write.bob
cat > allowed.bob <<'X'
class L[T] { static n = 7; static readonly k = 3 }
const k = L[i32].k
let n = L[i32].n
function main() {
	assert k == 3 && n == 7
	L[i32].n = 8
	assert L[i32].n == 8 && L[string].n == 7
}
X
for target in -O1 -O2 -release $web; do
	for file in mutable write; do
		if "$bober" run "$target" "$file.bob" > result 2>&1 ||
			! grep -Fq 'trap: access to mutable static `n` during const initialization' result; then
			cat result
			exit 1
		fi
	done
	"$bober" run "$target" allowed.bob
done

# File reads in the const phase have scratch storage before lets run.
cat > file.bob <<'X'
import { readFile } from "std/fs"
const text = readFile("input")
function main() { assert text == "hello" }
X
printf hello > input
"$bober" run -O1 file.bob

# Loading a function from cached bytecode must not make it legal in a const initializer.
cat > settings.bob <<'X'
let port = 8080
export function read(): i32 { return port }
X
cat > bad.bob <<'X'
import { read } from "./settings"
const saved = read()
function main() { print(saved) }
X
cat > prime.bob <<'X'
import { read } from "./settings"
function main() { assert read() == 8080 }
X
reject() {
	if "$bober" run -O1 bad.bob > result 2>&1 || ! grep -Fq 'cannot depend on a `let`: saved -> read' result; then
		cat result
		exit 1
	fi
}
reject
"$bober" run -O1 prime.bob
reject

# A private body change that introduces a let dependency invalidates a previously valid client.
cp settings.bob original
sed 's/return port/return 8080/' original > settings.bob
"$bober" run -O1 bad.bob > result
grep -qx 8080 result
cp original settings.bob
reject
