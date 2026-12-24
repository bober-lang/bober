#!/bin/sh
# targets.sh <bober.tar.gz> <Linux's bober.tar.gz>...: adds to the first package, as dist.sh makes it, the sysroot/ of
# each of the others, of the same commit: the sources its bober compiles the C of their targets from (src/sysroot.bob),
# with NOTICES, their licences. The rest is of every target.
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
	cmp "$from/lib/version" "$to/lib/version"
	mkdir -p "$to/sysroot"
	cp -R "$from/sysroot/." "$to/sysroot/"
done
tar -czf "$package" -C "$d/to" bober
