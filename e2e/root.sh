# The C library of a root that is not the system's, whose links are absolute, as those of a root filesystem unpacked for
# another machine: programs are linked with it and run on it, and a link leads to the root's own file, not the system's.
# Bobers at once that all find its headers changed each compile the run time for it, not in each other's way.
[ "$(uname)" = Linux ] || exit 77
crt=$(find /usr/lib /lib -name Scrt1.o 2> /dev/null | head -1)
[ -n "$crt" ] || exit 77
starts=$(dirname "$crt")
root=$PWD/root
cpu=$(uname -m)
copy() { # the file $1 to where it is in the root, all under usr
	if [ -f "$1" ]; then mkdir -p "$root/usr$(dirname "${1#/usr}")" && cp -L "$1" "$root/usr${1#/usr}"; fi
}
for f in /lib64/ld-linux-x86-64.so.2 /lib/ld-linux-aarch64.so.1 /lib/ld-musl-$cpu.so.1; do copy $f; done
for d in /lib64 /usr/lib64 /lib /usr/lib /lib/$cpu-linux-gnu /usr/lib/$cpu-linux-gnu; do
	for f in $d/libc.so* $d/libm.so* $d/libpthread.so* $d/libdl.so* $d/librt.so* $d/libgcc_s.so.1 $d/libc_nonshared.a; do
		copy $f
	done
done
ln -s /usr/lib "$root/lib"
ln -s /usr/lib64 "$root/lib64"
mkdir "$root/store"
for f in Scrt1.o crti.o crtn.o; do
	copy "$starts/$f"
	mv "$root/usr${starts#/usr}/$f" "$root/store/"
	ln -s /store/$f "$root/usr${starts#/usr}/$f"
done
for d in /usr/include /usr/include/$cpu-linux-gnu; do
	for f in $d/*.h $d/sys $d/bits $d/gnu $d/asm $d/asm-generic $d/linux $d/net $d/netinet $d/arpa; do
		if [ -e $f ]; then mkdir -p "$root$d" && cp -RL $f "$root$d/"; fi
	done
done
echo '{ "name": "@local/root" }' > bober.pkg
cat > main.bob <<'X'
import { indexOf } from "std/algo"
import { readFile } from "std/fs"
import * as process from "std/process"
import { chr, split } from "std/string"

function main() {
	const libs = split(readFile("/proc/self/maps"), "\n").filter(l =>
		["/libc.so", "/libc-2", "/ld-musl-", "/ld-linux"].some(f => indexOf(l, f) >= 0))
	print(`${libs.length > 0} ${libs.every(l => indexOf(l, `${process.args()[0]}/`) >= 0)}`)
}
X
echo "of the root alone"
"$bober" run -sysroot root main.bob "$root" 2> first || cat first # which may say it compiles the runtime
"$bober" run -release -sysroot root main.bob "$root"

echo "built for elsewhere, so that it runs on the C library of the system it is on"
"$bober" build -release -target $(uname -m | sed s/aarch64/arm64/)-linux -sysroot root -o elsewhere main.bob
./elsewhere "$root"

echo "by several bobers, a header changed"
echo '/* changed */' >> root/usr/include/stdlib.h
for i in 1 2 3; do
	mkdir at$i && cp main.bob bober.pkg at$i
	(cd at$i && "$bober" run -release -sysroot "$root" main.bob "$root" > out 2> err || cat err) &
done
wait
cat at1/out at2/out at3/out

echo "without its start file"
rm "$root/store/Scrt1.o"
"$bober" run -sysroot root main.bob 2>&1 | sed "s,$PWD,DIR,g; s,for [a-z0-9_]*-linux,for CPU-linux,"
