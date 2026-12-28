# A program may have the name of any file or directory of build/: neither it nor what bober keeps there replaces the other.
unset CI
printf 'test "it" { assert "a".length == 1 }\n' > a.test.bob
names="bin dbg hashes image.reconcile image.so kept obj tmp x86_64-linux"
for n in $names; do
	printf 'function main() { print("%s") }\n' $n > $n.bob
	"$bober" build -release $n.bob > /dev/null
	"$bober" test a.test.bob
done
"$bober" run bin.bob
for n in $names; do build/bin/$n; done
