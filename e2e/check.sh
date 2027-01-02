# Group repeated warnings within a file, keeping each location and every error.
cat > schedules.bob <<'X'
class ApiError {}
class OtherError {}
function first() { throw new ApiError() }
function other() { throw new OtherError() }
function second() {
	throw new ApiError()
}
function third() { throw new ApiError() }
X
cat > tasks.bob <<'X'
class ApiError {}
function task() { throw new ApiError() }
X
"$bober" check schedules.bob tasks.bob

# A dependency's warnings are left to it; a use of what it deprecates is this package's, and may be expected.
mkdir app lib
echo '{ "name": "@local/lib" }' > lib/bober.pkg
echo '{ "name": "@local/app", "deps": { "@local/lib": "../lib" } }' > app/bober.pkg
cat > lib/lib.bob <<'X'
class LibError {}
export function fail() { throw new LibError() }
export function old(): i32 @Deprecated { return 1 }
X
cat > app/main.bob <<'X'
import { old } from "@local/lib"
function main() {
	// expect-lint: deprecated, there is no other
	print(old())
	print(old())
}
X
(cd app && "$bober" check)
echo both
"$bober" check app/main.bob lib/lib.bob

# Installed library files inside a project belong to their own packages.
pkg=$(cd "$(dirname "$bober")/.." && pwd -P)
if [ -f "$pkg/lib/version" ]; then
	mkdir -p nested/compiler
	echo '{"name":"@local/nested"}' > nested/bober.pkg
	echo 'function main() { print("hello") }' > nested/main.bob
	cp -R "$pkg/builtin" "$pkg/std" nested/compiler/
	(cd nested && "$bober" check && CI=1 "$bober" build)
fi

cat > errors.bob <<'X'
const a: i32 = "bad"
const b: i32 = "bad"
X
"$bober" check errors.bob
