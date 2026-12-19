# The same import paths work in a checkout and in a package without sources.
"$bober" ls std/fs/
"$bober" grep -Hn '^export function readFile' std/fs
"$bober" decompile std/fs.bob | grep 'return readAll(new File(h))'

mkdir -p api/sub
cat >api/sub/shape.bob <<'BOB'
//! Two-dimensional shapes.

/// Double the width.
export function twice(width: i32): i32 { return hidden(width) }

function hidden(n: i32): i32 { return n * 2 }
BOB
echo 'test "ignored" {}' >api/sub/shape.test.bob
"$bober" ls api
"$bober" grep -n 'shapes|Double|twice' api
if "$bober" grep hidden api; then exit 1; else [ "$?" = 1 ]; fi
"$bober" grep -source -n 'function hidden' api
"$bober" grep -iFw 'double' api/sub/shape
"$bober" grep -inFo 'TWICE(' api/sub/shape
"$bober" grep --source -on hidden api/sub/shape
"$bober" grep -nC1 -e 'shapes' -e 'Double' api/sub/shape
"$bober" grep -v -m1 '^#|^$' api/sub/shape
"$bober" grep -c -e twice -e width api/sub/shape
"$bober" grep -il 'TWICE' api
"$bober" grep -q 'Double' api
if "$bober" grep -c hidden api/sub/shape; then exit 1; else [ "$?" = 1 ]; fi
if "$bober" grep -q -- -n api; then exit 1; else [ "$?" = 1 ]; fi
"$bober" decompile api/sub/shape
if "$bober" grep '[' api; then exit 1; else [ "$?" = 2 ]; fi
if "$bober" decompile api/missing; then exit 1; fi
