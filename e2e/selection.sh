# A filtered report shares individual results with the full run. Each pattern must match somewhere.
mkdir suite
cat > suite/a.bob <<'X'
import { readFile } from "std/fs"
test "read data" { assert readFile("data.txt") != "" }
test "read more" { test "nested" { assert true } }
test "other" { assert true }
X
echo 'test "elsewhere" { assert nope }' > suite/b.bob
echo a > data.txt
touch -t 202001010100 suite/*.bob data.txt
testfile() { "$bober" test -O1 -explain-cache "$@" suite/a.bob; }
testfile -name '^read data$'
rm -f build/tmp/suite%2Fa.bob.log
testfile -name '^read data$'
[ ! -s build/tmp/suite%2Fa.bob.log ]
testfile -name read -name 'more$'
testfile
testfile -name '^(other|read more)$'
"$bober" test -O1 -name '(?i)READ' suite
"$bober" test -O1 -name read -name absent suite || echo "exit $?"
"$bober" test -O1 -name '[' suite || echo "exit $?"

# Edits to one test and another's input invalidate only the corresponding entries.
echo bb > data.txt
touch -t 202001010101 data.txt
testfile -name data 2>why
sed 's|(.*/data.txt)|(data.txt)|' why
sed 's/"other" { assert true/"other" { assert 1 > 0/' suite/a.bob > edited
mv edited suite/a.bob
touch -t 202001010102 suite/a.bob
testfile -name other
testfile
# Editing an unselected test must not turn a partial cache hit into a pass for the entire file.
sed 's/1 > 0/2 > 0/' suite/a.bob > edited
mv edited suite/a.bob
touch -t 202001010103 suite/a.bob
testfile -name data
ls build | grep -c '^image\.so\..*\.run$' || true
testfile
echo ccc > data.txt
touch -t 209901010000 data.txt
testfile -name data 2>why
sed 's|(.*/data.txt)|(data.txt)|' why

# Side effects prevent storage. A failed subtest is run with its selected parent.
cat > effects.bob <<'X'
import { writeFile } from "std/fs"
import { run } from "std/process"
test "spawn" { assert run(["true"]) == 0 }
test "write" { writeFile("out", "a") }
test "parent" { test "child" { assert false } }
X
touch -t 202001010100 effects.bob
"$bober" test -O1 -explain-cache -name 'spawn|write' effects.bob
"$bober" test -O1 -explain-cache -name parent effects.bob || echo "exit $?"

# The JS and Wasm host also skips the failing test, including when it comes first.
if node --experimental-wasm-jspi -e 'process.exit(typeof WebAssembly.promising === "function" ? 0 : 1)' 2>/dev/null; then
	echo 'test "skip" { assert false }
test "keep" { assert true }' > host.bob
	for target in -js -wasm; do
		"$bober" test "$target" -name '^keep$' host.bob > result
		grep -qx '# 1 of 1 tests passed' result
	done
fi
