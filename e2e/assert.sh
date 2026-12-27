# Reuse the same source and cache across application and test builds.
cat > main.bob <<'X'
function read(): i32 {
	print("read once")
	return 3
}
function verify() { assert read() == 7 }
function main() { verify() }
test "detail" { verify() }
X
failed() {
	if "$bober" "$@" main.bob > report 2>&1; then echo "assert passed"; exit 1; fi
	grep -q 'trap: assert failed' report || { cat report; exit 1; }
}
for flags in -release '-release -Os'; do
	failed run $flags
	grep -x 'read once' report
	grep 'trap: assert failed$' report | sed 's/.*trap:/trap:/'
	if grep -q 'read()' report; then cat report; exit 1; fi
	failed test $flags
	grep -q 'trap: assert failed: read() == 7' report
	grep -q 'read(): 3' report
done
failed run -O1
grep -q 'trap: assert failed: read() == 7' report
grep -q 'read(): 3' report
