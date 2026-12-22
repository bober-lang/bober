# dbg diagnoses the build modes it cannot use, without advertising them.
"$bober" dbg -h
"$bober" -v dbg -h > verbose
awk '/^  -/ { print $1 }' verbose
grep -q '^ *small ' verbose
for command in run test build; do
	"$bober" "$command" -h -v > "$command.help"
done
reject() {
	status=0
	"$bober" dbg "$1" main.bob || status=$?
	test "$status" = 2
}
for option in -O1 -O2 -Og -release -Os -js -wasm -baseline; do
	reject "$option"
	for command in run test build; do
		grep -q "^  $option " "$command.help"
	done
done
# CI defaults to -O1 for other builds, but dbg always selects its own level.
CI=1 reject -O1
# An option value and the program's own arguments can still look like rejected flags.
echo 'function main() {}' > main.bob
status=0
CI=1 "$bober" dbg main.bob -O1 || status=$?
test "$status" = 2
CI=1 "$bober" dbg -launch -verify -I. -tune small=32 -o -release main.bob -- -O1 -release -js > launch
grep -Fq '"-O1","-release","-js"]' launch
