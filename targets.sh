#!/bin/sh
# targets.sh <bober.tar.gz> <Linux's bober.tar.gz>...: adds to the first package, as dist.sh makes it, the files of each
# of the others' targets, of the same commit, so that its bober compiles for them too (src/root.bob): its targets/<target>
# holds what a program links and is checked against, lib/'s bundle, objects and archives, with NOTICES, and its sysroot/
# the sources of the C library of each (src/sysroot.bob), whose own the host's package has built.
set -e
package=$1
shift
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT
mkdir "$d/to"
tar -xzf "$package" -C "$d/to"
to=$d/to/bober
for p in "$@"; do
	rm -rf "$d/from"
	mkdir "$d/from"
	tar -xzf "$p" -C "$d/from"
	from=$d/from/bober
	mkdir -p "$to/sysroot"
	cp -R "$from/sysroot/." "$to/sysroot/"
	cmp "$from/lib/version" "$to/lib/version"
	target=$(cat "$from/lib/target")
	[ "$target" = "$(cat "$to/lib/target")" ] && continue
	mkdir -p "$to/targets/$target/lib"
	cp "$from"/lib/*.[ao] "$from/lib/std.bobc" "$from/lib/version" "$to/targets/$target/lib/"
	cp "$from/NOTICES" "$to/targets/$target/"
done
tar -czf "$package" -C "$d/to" bober
