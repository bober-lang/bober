#!/bin/sh
# dist.sh: makes build/dist/bober.tar.gz, bober to unpack anywhere: bin/bober, built -release; lib/, the bundle of
# builtin/ and std/ it writes, with the C they link compiled (src/root.bob), the launcher of images, version, the line
# naming the commit (src/update.bob), and target, that of all these, others being targets.sh's to add; skills/;
# spec.xml, the spec (src/spec.bob); and the C sysroot, build/musl, but C++'s headers and libraries, with libc.so, which
# loads images; macOS's is the system's. On Linux also sysroot/, the sources that src/sysroot.bob builds another
# target's of: musl, mimalloc, and of LLVM (src/backend/llvm/Makefile) the builtins and libunwind, with the host's
# headers of Linux, those of its CPU in asm/<CPU>, the other CPU's being targets.sh's to add. With LICENSE, and NOTICES,
# the licences of the code of others it holds: each as it lies in vendor/, or in vendor/NOTICES if its code is fetched
# (bober.pkg) or ported into std/, and on Linux the host's of the sysroot's Linux headers. Runs in the repo.
set -e
notice() { printf '== %s\n\n' "$1"; shift; cat "$@"; echo; }
rm -rf build/dist
mkdir -p build/dist/bober/bin
cp build/bober build/dist/bober/bin/
build/bober bundle build/dist/bober/lib
git log -1 --format='bober %h %cs' > build/dist/bober/lib/version
cp -R skills LICENSE build/dist/bober/
build/bober run src/spec.bob src/*.bob src/c/bind.bob builtin/*.bob > build/dist/bober/spec.xml
{
	notice "Mbed TLS, Apache-2.0 OR GPL-2.0-or-later" vendor/mbedtls/LICENSE
	notice "Monocypher, BSD-2-Clause OR CC0-1.0" vendor/monocypher/LICENCE.md
	notice "SQLite, public domain" vendor/sqlite/VENDORED
	notice "mlkem-native, Apache-2.0 OR ISC OR MIT" vendor/mlkem-native/LICENSE
	notice "mldsa-native, Apache-2.0 OR ISC OR MIT" vendor/mldsa-native/LICENSE
	notice "lwIP, BSD-3-Clause" vendor/lwip/COPYING
	notice "TPDE, Apache-2.0 WITH LLVM-exception" vendor/tpde/LICENSES/Apache-2.0.txt vendor/tpde/LICENSES/LLVM-exception.txt
	notice "fadec, of TPDE, BSD-3-Clause" vendor/tpde/deps/fadec/LICENSE
	notice "disarm, of TPDE, BSD-3-Clause" vendor/tpde/deps/disarm/LICENSE
	notice "musl, MIT" vendor/musl/COPYRIGHT
	notice "Go, BSD-3-Clause" vendor/parse-tests/go/LICENSE
	cat vendor/NOTICES
} > build/dist/bober/NOTICES
if [ "$(uname)" != Darwin ]; then
	{
		find build/musl/usr/include -path '*/c++' -prune -o -type f -print
		find build/musl/usr/lib -name '*.[ao]' ! -name 'libc++*' -o -name libc.so
	} | tar -cf - -T - | tar -xf - -C build/dist/bober
	s=build/dist/bober/sysroot
	mkdir -p $s/musl/arch $s/mimalloc $s/include $s/asm
	cp -R build/musl/src/builtins build/musl/src/libunwind $s/
	(cd vendor/musl && cp -R VERSION crt include src "$OLDPWD/$s/musl/")
	for a in $(ls vendor/musl/arch); do # but the CPUs bober has not
		case $a in
			aarch64 | x86_64 | generic) cp -R "vendor/musl/arch/$a" $s/musl/arch/ ;;
			*) rm -rf $s/musl/src/*/"$a" "$s/musl/crt/$a" ;;
		esac
	done
	cp -R vendor/mimalloc/include vendor/mimalloc/src $s/mimalloc/
	cp -R build/musl/usr/include/linux build/musl/usr/include/asm-generic $s/include/
	cp -R build/musl/usr/include/asm "$s/asm/$(uname -m)"
	{
		notice "mimalloc, MIT" vendor/mimalloc/LICENSE
		notice "Linux's headers, GPL-2.0 WITH Linux-syscall-note" /usr/share/doc/linux-libc-dev/copyright \
			/usr/share/common-licenses/GPL-2
	} >> build/dist/bober/NOTICES
fi
tar -czf build/dist/bober.tar.gz -C build/dist bober
