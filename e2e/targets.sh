# A package compiles for each target whose C sources it has (targets.sh), its own too: a program of Bober alone, one of std/'s
# C libraries and one of its own C on the target's headers, which run where the host or qemu can. The first build for each target but the
# host's builds its C library and what std/ links, once.
pkg=$(dirname "$(dirname "$bober")")
[ -d "$pkg/sysroot/asm/aarch64" ] && [ -d "$pkg/sysroot/asm/x86_64" ] || exit 77
cat > hello.bob <<'E'
import { arch, os } from "std/os"

function main() { print(`${arch}-${os}`) }
E
cat > libs.bob <<'E'
import { sha256, sha512 } from "std/crypto/hash"
import { mldsaPublicKey, mlkemPublicKey } from "std/crypto/pq"
import { parse } from "std/decimal"
import { serve, text } from "std/http"
import { args } from "std/process"
import { open } from "std/sqlite"

function main() {
	if (args().length > 9) {
		serve(_ => text(""))
	}
	const sum = parse("0.10").add(parse("0.20"))
	print(`${sha256("").length} ${sha512("").length} ${mldsaPublicKey(sha256("")).length} ${
		mlkemPublicKey(sha512("")).length} ${open(":memory:").query("select 6 * 7")[0][0] as i64} ${sum}`)
}
E
cat > own.c <<'E'
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#ifdef __x86_64__
typedef __float128 quad;
#else
typedef long double quad;
#endif
static volatile double nine = 9;
static int third(void) { return (int)((quad)nine / 3) == 3 && (int)((_Float16)nine / 3) == 3; } // by the builtins
int own(void) { struct stat s; return stat("/", &s) == 0 && S_ISDIR(s.st_mode) && third() ? (int)strlen("own") : -1; }
E
cat > own.bob <<'E'
import { own } from "./own.c"

function main() { print(`${own()}`) }
E
host=$(cat "$pkg/lib/target")
BOBER_CACHE=$PWD/cache
export BOBER_CACHE
for t in arm64-linux x86_64-linux; do
	case $t in arm64-linux) qemu=qemu-aarch64 ;; *) qemu=qemu-x86_64 ;; esac
	if [ $t = "$host" ]; then run=env; else run=$(command -v $qemu) || run=; fi
	for n in hello libs own; do
		exe=$("$bober" run -release -target $t $n.bob 2>> err) || { cat err; echo "$exe"; exit 1; }
		case $n in hello) want=$t ;; libs) want="32 64 1952 1184 42 0.30" ;; own) want=3 ;; esac
		[ -z "$run" ] || got=$($run "$exe") && [ "${got-$want}" = "$want" ] || echo "$n prints $got"
		echo "$t $n of ELF machine $(od -An -tu1 -j18 -N1 "$exe" | tr -d ' ')"
		unset got
	done
	[ $t = "$host" ] || [ "$(cat err)" = "compiling runtime for $t" ] || cat err
	rm err
done
"$bober" run -release -target riscv-linux hello.bob || echo "exit $?"
"$bober" run -target arm64-linux hello.bob || echo "exit $?"
