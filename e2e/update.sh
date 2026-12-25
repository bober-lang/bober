# An installed bober updates itself in a clone of bober's repo too, whose files it compiles with there; one without
# lib/version beside it, as built from source, does not. A curl of the scenario's own stands in for the edge.
mkdir -p pkg/bin pkg/lib clone/builtin path
cp "$bober" pkg/bin/bober
echo "bober 0123456 2026-01-01" > pkg/lib/version
touch clone/builtin/array.bob
cat > path/curl <<'X'
#!/bin/sh
while [ "$1" != -o ]; do shift; done
echo "bober 0123456 2026-01-01" > "$2"
X
chmod +x path/curl
export PATH="$PWD/path:$PATH"
cd clone
../pkg/bin/bober update
rm ../pkg/lib/version
../pkg/bin/bober update
