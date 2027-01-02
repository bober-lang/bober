# Resolve both breakpoints before dlopen, pass an argument intact and show locals only once available.
cat > main.bob <<'X'
import { args } from "std/process"

function increment(x: i32): i32 {
	const result = x + 1
	return result
}

function main() {
	print(args()[0])
	print(increment(7))
}
X
"$bober" dbg -o 'b increment' -o 'b main.bob:5' -o run -o 'frame variable' -o continue \
	-o 'frame variable' -o continue main.bob 'two words' > session 2>&1 || { cat session; exit 1; }
if grep -E 'target create|target.run-args|Current executable set|\(lldb\)|pending|WARNING:' session; then
	exit 1
fi
grep -Fx '(bober) b increment' session
grep -c 'stop reason = breakpoint' session
grep -c '^[(]i32[)] result =' session
grep -Fx '(i32) result = 8' session
tr -d '\r' < session | grep -Fx 'two words'

# Read a fixed array at its offset inside an embedded class.
cat > fields.bob <<'X'
class Index {
	ids: i32[2] = [3, 5]
}

class Table {
	data: ...Index
}

function main() {
	const t = new Table()
	print(t.data.ids[1])
}
X
"$bober" dbg -o 'b fields.bob:11' -o run -o 'frame variable' -o 'p t.data.ids[1]' -o continue \
	fields.bob > fields 2>&1 || { cat fields; exit 1; }
grep -Fx '(i32) 5' fields

# The element just past a fixed array must not read the next field.
"$bober" dbg -o 'b fields.bob:11' -o run -o 'p t.data.ids[2]' fields.bob > bounds 2>&1 || true
grep -o 'array index 2 is not valid' bounds

# Select variants by the discriminator, including the tag in a string's reference.
cat > variants.bob <<'X'
class Table {
	values: (i32 | null)[] = [null, 7]
	num: i32 | null = 77
	name: string | null = "this is a very long string"
	empty: string | null = ""
	missing: string | null = null
}

function main() {
	const t = new Table()
	print(t.num ?? 0)
}
X
"$bober" dbg -o 'b variants.bob:11' -o run -o 'p t.num' -o 'p t.values[0]' -o 'p t.values[1]' \
	-o 'p t.name' -o 'p t.empty' -o 'p t.missing' -o continue variants.bob > variants 2>&1 || { cat variants; exit 1; }
grep -E '^\(.* \| .*\) ' variants

# Without a .bob file, the arguments are lldb's: open an executable, with an option of its own after --.
cp /bin/sh built
"$bober" dbg -o 'target list' -o 'settings show target.run-args' ./built -- -x > own 2>&1 || { cat own; exit 1; }
grep -o 'target #0: .*/built' own | sed 's|: .*/|: |'
grep -F '[0]: "-x"' own

# Step from the caller into std. LLDB must be able to display the installed source, even after a cached build.
cat > library.bob <<'X'
import { base } from "std/fs/path"

function main() {
	print(base("dir/file"))
}
X
"$bober" run -O1 library.bob > /dev/null
"$bober" dbg -o 'b library.bob:4' -o run -o step -o step -o continue library.bob > steps 2>&1 || { cat steps; exit 1; }
grep -q 'stop reason = step in' steps
grep -q 'frame #0: .*base(.* at path.bob:' steps
grep -q 'export function base(p: string): string' steps
