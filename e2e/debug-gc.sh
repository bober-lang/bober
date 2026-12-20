# Both the array and the three pieces of word must survive the call to counts.get.
sed 's|"../std/|"std/|g' "$(dirname "$0")/../examples/frequency.bob" > frequency.bob
line=$(grep -nF 'counts.set(' frequency.bob | cut -d: -f1)
echo '["beaver","a much longer otter tail","beaver"]' > words.json
gc='settings set target.env-vars BOBER_GC_EVERY=1 BOBER_GC_VERIFY=1'
"$bober" dbg -o "$gc" -o "b frequency.bob:$line" -o run \
	-o 'p myarr' -o 'p word' -o 'p myarr[i]' -o continue \
	-o 'p word' -o 'p myarr[i]' -o continue \
	-o 'p word' -o 'p myarr[i]' -o 'p previous' -o continue \
	frequency.bob words.json > session 2>&1 || { cat session; exit 1; }
grep -E '^  \[[0-9]+\] = |^\((string|i32)\) ' session

# The next call can reuse the collector's slot for an object whose last use has passed.
cat > reuse.bob <<'X'
class Box {
	x: i32 = 0
}

function make(n: i32): Box {
	const b = new Box()
	b.x = n
	return b
}

function main() {
	const first = make(11)
	const second = make(22)
	print(first.x)
	const third = make(33)
	print(second.x)
	print(third.x)
	checkLoop()
	branch(true)
	branch(false)
}

// Both loop variables initially point to the same object. Their slots must
// hold distinct values after the first iteration, even if a slot is reused.
function checkLoop() {
	const seed = make(10)
	print(seed.x)
	let a = seed
	let b = seed
	for (const i of 1 ... 4) {
		const next = make(i)
		print(a.x * 100 + b.x)
		a = b
		b = next
	}
	print(a.x * 100 + b.x)
}

// Both branches can leave old in the same machine slot. Its location
// must end at the join, before the next allocation reuses that slot.
function branch(left: bool) {
	let old: Box
	if (left) {
		old = make(11)
		make(1)
		print(old.x)
	} else {
		old = make(22)
		make(2)
		print(old.x)
	}
	const fresh = make(33)
	make(3)
	print(fresh.x)
}
X
line=$(grep -nF 'print(fresh.x)' reuse.bob | cut -d: -f1)
"$bober" dbg -o "$gc" -o 'b reuse.bob:14' -o 'b reuse.bob:16' -o 'b reuse.bob:17' \
	-o "b reuse.bob:$line" -o run -o 'frame variable' -o continue -o 'frame variable' -o continue \
	-o 'frame variable' -o continue -o 'frame variable' -o continue -o 'frame variable' -o continue \
	reuse.bob > reuse 2>&1 || { cat reuse; exit 1; }
sed -n -e '/^(bober) frame variable$/p' -e 's/^[(]Box[)] \([a-z]*\) = 0x[0-9a-f]* /\1 /p' reuse
tr -d '\r' < reuse | grep -E '^[0-9]+$'

# Argument fragments can be described just after the copies that get spilled.
cat > argument.bob <<'X'
function work(s: string) {
	const arr = [3, 4]
	print(arr[0])
	print(s)
}

function main() {
	work("this is a very long string")
}
X
"$bober" dbg -o "$gc" -o 'b argument.bob:3' -o run -o 'p s' -o continue \
	argument.bob > argument 2>&1 || { cat argument; exit 1; }
grep -Fx '(string) "this is a very long string"' argument
