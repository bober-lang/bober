#!/bin/sh
# e2e/run.sh [bober [name]]: runs each scenario e2e/<name>.sh, or the one named, by $bober, the bober given, else
# build/bin/bober, in a directory of its own outside any package; it passes if what it prints, then "exit <status>", is
# e2e/<name>.out, which UPDATE=1 writes instead. A scenario exiting 77 is skipped; the directory of one that failed is
# kept, its output beside it.
bober=$(cd "$(dirname "${1:-build/bin/bober}")" && pwd)/$(basename "${1:-build/bin/bober}")
e2e=$(cd "$(dirname "$0")" && pwd)
export bober LC_ALL=C # LC_ALL lest the locale order a glob
unset CI GITHUB_STEP_SUMMARY # lest CI's level, -j and step summary apply to the scenarios' bober
failed=0
for s in "$e2e"/${2:-*}.sh; do
	n=$(basename "$s" .sh)
	[ "$n" = run ] && continue
	d=$(mktemp -d)
	(cd "$d" && sh -e "$s") > "$d.out" 2>&1
	status=$?
	[ $status = 77 ] && echo "skipped $n" && rm -rf "$d" "$d.out" && continue
	echo "exit $status" >> "$d.out"
	[ -n "$UPDATE" ] && cp "$d.out" "$e2e/$n.out"
	if diff -u "$e2e/$n.out" "$d.out"; then echo "passed $n" && rm -rf "$d" "$d.out"; else echo "failed $n: $d" && failed=1; fi
done
exit $failed
