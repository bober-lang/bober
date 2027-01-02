#!/bin/sh
# dist.sh: makes build/dist/bober.tar.gz, bober to unpack anywhere: bin/bober, built -release; builtin/ and std/
# source with the headers they import and the WebAssembly host; lib/ with the native runtime, C libraries, launcher
# (only its object on macOS), version and target; skills/;
# spec.xml, the spec (src/spec.bob); and the C sysroot, build/musl, but C++'s headers and libraries, with libc.so, which
# loads images, both first compiled anew by bobcc, for the build's own programs too; macOS's is the system's. On Linux also sysroot/, the sources that src/sysroot.bob builds another
# target's of: musl, mimalloc, and of LLVM (src/backend/llvm/Makefile) the builtins and libunwind, with the host's
# headers of Linux, those of its CPU in asm/<CPU>, the other CPU's being targets.sh's to add, as macOS's package gets
# all of sysroot/; and in bober/, laid out as the repo, the C that lib/ holds compiled. With LICENSE, and NOTICES,
# the licences of the code of others it holds: each as it lies in vendor/, or in vendor/NOTICES if its code is fetched
# (bober.pkg) or ported into std/, and on Linux the host's of the sysroot's Linux headers. Runs in the repo.
set -e
notice() { printf '== %s\n\n' "$1"; shift; cat "$@"; echo; }
rm -rf build/dist
mkdir -p build/dist/bober/bin
[ "$(uname)" = Darwin ] || build/bin/bober compile-musl
cp build/bin/bober build/dist/bober/bin/
build/bin/bober compile-runtime build/dist/bober/lib
{
	find builtin std -type f \( -name '*.bob' ! -name '*.test.bob' -o -name '*.h' \)
	echo builtin/wasm/host.mjs
	echo std/bober.pkg
	echo src/rt.h
	find vendor/monocypher vendor/mpdecimal vendor/sqlite vendor/mlkem-native vendor/mldsa-native \
		vendor/mbedtls/include vendor/mbedtls/tf-psa-crypto -name '*.h' -o -name '*.inc'
} | tar -cf - -T - | tar -xf - -C build/dist/bober
# Keep a project's directory-wide commands out of an installation unpacked inside it.
echo '{"name":"@bober-lang/builtin"}' > build/dist/bober/builtin/bober.pkg
git log -1 --format='bober %h %cs' > build/dist/bober/lib/version
cp -R skills LICENSE build/dist/bober/
build/bin/bober run src/spec.bob src/*.bob src/c/bind.bob builtin/*.bob > build/dist/bober/spec.xml
{
	notice "Mbed TLS, Apache-2.0 OR GPL-2.0-or-later" vendor/mbedtls/LICENSE
	notice "Monocypher, BSD-2-Clause OR CC0-1.0" vendor/monocypher/LICENCE.md
	notice "libmpdec, BSD-2-Clause" vendor/mpdecimal/COPYRIGHT.txt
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
	mkdir $s/bober
	{
		ls src/rt.c src/gc.c src/fiber.c src/io.c src/net.c src/launch.c src/*.h src/os/*.[ch] std/bober.pkg \
			std/tls/*.h std/net/*.h std/log/*.h std/decimal/*.h vendor/mpdecimal/*.[ch] \
			vendor/monocypher/*.[ch] vendor/sqlite/sqlite3.[ch]
		find vendor/mlkem-native vendor/mldsa-native vendor/mbedtls/include vendor/mbedtls/library \
			vendor/mbedtls/tf-psa-crypto src/net vendor/lwip/src/core vendor/lwip/src/include -name '*.[chS]' -o -name '*.inc'
	} | tar -cf - -T - | tar -xf - -C $s/bober
	{
		notice "mimalloc, MIT" vendor/mimalloc/LICENSE
		notice "Linux's headers, GPL-2.0 WITH Linux-syscall-note" /usr/share/doc/linux-libc-dev/copyright \
			/usr/share/common-licenses/GPL-2
	} > $s/NOTICES
	cat $s/NOTICES >> build/dist/bober/NOTICES
fi
tar -czf build/dist/bober.tar.gz -C build/dist bober
