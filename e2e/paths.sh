# CI builds the compiler with the previous release. Check its own debug map and linked runtimes for the checkout too.
checkout=$(cd "$(dirname "$0")/.." && pwd -P)
if grep -aFq "$checkout/" "$bober"; then
	echo "checkout path in bober"
	exit 1
fi

# The executable, including its symbols and debug info, and the web targets must not identify the installation or
# the working directory. Use an absolute input and a separate build directory, as when installing a fetched tool.
project=$(pwd -P)
root=$(cd "$(dirname "$bober")/.." && pwd -P)
export BOBER_BUILD="$project/private-build"
cat > main.bob <<'X'
import { join } from "std/fs/path"

function main() { print(join("one", "two")) }
X
"$bober" run -release "$project/main.bob"
"$bober" build -js -o main.mjs "$project/main.bob"
"$bober" build -wasm -o main.wasm "$project/main.bob"
cat > file.c <<'X'
const char *source(void) { return __FILE__; }
const char *unit(void) { return __BASE_FILE__; }
X
cat > file.bob <<'X'
import { fromCString } from "std/c"
import { source, unit } from "./file.c"

function main() {
	print(fromCString(source()))
	assert fromCString(unit()).length > 0
}
X
"$bober" run -release "$project/file.bob"
# Two cached modules with the same basename and function name must still link separately.
mkdir app
export BOBER_CACHE="$project/private-cache"
for n in 1 2; do
	dir="$BOBER_CACHE/p/$(printf '%064d' "$n")"
	mkdir -p "$dir"
	echo "{\"name\":\"@test/lib$n\"}" > "$dir/bober.pkg"
	echo "export function value(): i32 { return $n }" > "$dir/lib.bob"
done
printf '{"name":"@local/app","deps":{"@test/lib1":["https://example.invalid/a","%064d"],"@test/lib2":["https://example.invalid/b","%064d"]}}\n' 1 2 > app/bober.pkg
cat > app/deps.bob <<'X'
import { value as one } from "@test/lib1/lib"
import { value as two } from "@test/lib2/lib"

function main() { print(one() + two()) }
X
(cd app && "$bober" run -release deps.bob)
for file in private-build/bin/main private-build/bin/file private-build/bin/deps main.mjs main.wasm; do
	if grep -aFq -e "$project/" -e "$root/" -e "$checkout/" "$file"; then
		echo "private path in $file"
		exit 1
	fi
done
grep -aFq '/bober/std/fs/path.bob' private-build/bin/main
