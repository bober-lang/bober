# A trap skips the rest of the C call. With one job the subtest and its caller run in the
# same process, so the next collection and callback exercise the state left by the trap.
cat > call.c <<'X'
int lookup(int index);
static int returned;
int calls(void) { return returned; }
int through(int index) {
	int value = lookup(index);
	returned++;
	return value + 1;
}
X
cat > callback.bob <<'X'
import { GC } from "std/runtime"
import { calls, through } from "./call.c"

function lookup(i: i32): i32 @C["lookup"] {
	const values = [41]
	GC.collect()
	return values[i]
}

test "callback" {
	const held = [42]
	test "out of bounds" { through(1) }
	assert calls() == 0
	GC.collect()
	assert through(0) == held[0] && calls() == 1
}

function invoke(i: i32): i32 { return through(i) }

test "isolate" {
	let message = ""
	try {
		await spawn invoke(1)
	} catch (e: Trap) {
		message = e.message
	}
	assert message == "callback.bob:7:15: trap: index out of range\n  at lookup (callback.bob:7:15)\n  at invoke (callback.bob:18:46)"
	assert await spawn invoke(0) == 42
}

function main() { through(1) }
X
"$bober" test -O1 -j 1 callback.bob || echo "exit $?"
"$bober" run -release callback.bob || echo "exit $?"

# A release build used to merge two exports into one LLVM function. Across modules the
# linker diagnoses the conflict, naming both definitions.
cat > duplicate.bob <<'X'
function first(): i32 @C["same"] { return 1 }
function second(): i32 @C["same"] { return 2 }
function main() { print(first() + second()) }
X
"$bober" run -release duplicate.bob || echo "exit $?"
sed -n '1s/^/export /p' duplicate.bob > first.bob
echo 'import { first } from "./first"' > separate.bob
sed '1d' duplicate.bob >> separate.bob
"$bober" run -O1 separate.bob > link.log 2>&1 || echo "exit $?"
grep -Fx 'duplicate symbol: `same`, defined by `second` in separate.bob and `first` in first.bob' link.log > /dev/null || { cat link.log; exit 1; }
