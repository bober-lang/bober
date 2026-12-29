# A library, shared or static, leaves its app's process to the app: faults of the app's own code go to the app's
# handler, those of code Bober called are told of and then go there; an app whose handler goes on after a fault is told
# of each, and keeps its SIGALRM and alarm; an app's SIGPIPE stays as it was, though writes to what the peer closed
# fail; and a trap, its place told, aborts, though nobody reads its stderr, on Linux with a core dump of what was used,
# not of the heap's 68 GiB. A name of its C is not the app's of the same name. Stripped, as an app ships it, its trap
# tells which build it is, and the addresses at which the unstripped one has the functions, and lines, which binutils of
# old cannot read.
if [ "$(uname)" = Darwin ]; then
	so=dylib libc=
else
	so=so libc="-sysroot /"
	[ -n "$(find /usr/lib /lib -name Scrt1.o 2> /dev/null)" ] || exit 77
fi
command -v cc > /dev/null || exit 77
ulimit -c 0
echo '{ "name": "@example.com/library", "c": { "bad": { "src": ".", "include": ["."] } } }' > bober.pkg
echo 'int bad(int at) { return *(volatile int *)(long)at; }' > bad.c
cat > lib.bob <<'X'
import { Conn, dial, listen } from "std/net"
import { bad } from "./bad.c"

function trap(i: i32): i32 @C["lib_trap"] {
	const values = [41]
	return values[i]
}

function deep(a: i32[]): i32 {
	a.push(1)
	const n = deep(a)
	return n + a.length
}

function overflow(): i32 @C["lib_overflow"] { return deep([]) }

function fault(): i32 @C["lib_fault"] { return bad(16) }

function fails(c: Conn): bool {
	try {
		c.write("x")
	} catch (e: IoError) { return true }
	return false
}

/// How often a write to a connection the peer closed fails, of 10, once it is known here: macOS may take some first.
function broken(): i32 @C["lib_broken"] {
	const l = listen("127.0.0.1:0")
	const c = dial(`${l.addr}`)
	l.accept().reset()
	while (!fails(c)) {}
	let failed = 0
	for (const i of 1 ... 10) {
		if (fails(c)) { failed++ }
	}
	return failed
}
X
cat > app.c <<'X'
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
int bober_init(int argc, char **argv);
int bad(int at) { return 0; }
int lib_trap(int i), lib_overflow(void), lib_fault(void), lib_broken(void);
static void reporter(int sig) {
	const char *s = "the app's handler\n";
	write(1, s, strlen(s)), _exit(3);
}
static sigjmp_buf back;
static volatile sig_atomic_t alarmed;
static void again(int sig) { siglongjmp(back, 1); }
static void tick(int sig) { alarmed = 1; }
/// Tells of an abort whose core dump would be over 4 GiB.
static void dumped(int sig) {
	FILE *f = fopen("/proc/self/smaps", "r");
	char line[4096];
	long size = 0, all = 0;
	while (f && fgets(line, sizeof line, f)) {
		sscanf(line, "Size: %ld", &size);
		if (!strncmp(line, "VmFlags:", 8) && !strstr(line, " dd")) all += size;
	}
	if (all >> 22) printf("a core dump of %ld GiB\n", all >> 20);
}
int main(int argc, char **argv) {
	setvbuf(stdout, 0, _IONBF, 0);
	int recovers = !strcmp(argv[1], "recover");
	signal(SIGSEGV, recovers ? again : reporter), signal(SIGBUS, recovers ? again : reporter), signal(SIGALRM, tick);
	signal(SIGABRT, dumped);
	signal(SIGPIPE, SIG_DFL); // which who runs the test may ignore
	if (bober_init(argc, argv)) return 1;
	struct sigaction a;
	sigaction(SIGPIPE, 0, &a);
	const char *what = argv[1];
	if (!strcmp(what, "pipe")) printf("%d %d\n", a.sa_handler == SIG_DFL, lib_broken() == 10);
	if (!strcmp(what, "app")) return *(volatile int *)16;
	if (!strcmp(what, "called")) return lib_fault();
	if (recovers) {
		alarm(1);
		for (volatile int i = 0; i < 3; i++) if (!sigsetjmp(back, 1)) lib_fault(); else puts("recovered");
		while (!alarmed) usleep(10000);
		puts("alarmed");
	}
	if (!strcmp(what, "unheard")) { // whose stderr nobody reads any more
		int p[2];
		if (pipe(p) || close(p[0]) || dup2(p[1], 2) < 0) return 1;
	}
	if (!strcmp(what, "trap") || !strcmp(what, "unheard")) return lib_trap(1);
	if (!strcmp(what, "overflow")) return lib_overflow();
}
X
for kind in -shared -archive; do
lib=$("$bober" build -release $kind $libc lib.bob 2> first) || { cat first; exit 1; }
cc app.c -o app "$lib" -Wl,-rpath,"$(dirname "$lib")" -lpthread -ldl -lm # which glibc before 2.34 has apart
for what in pipe app called recover trap unheard overflow; do
	echo "$(basename "$lib" .$so) $what:"
	status=0
	./app $what > out 2>&1 || status=$?
	# ld64 leaves DWARF in the objects, so that a trace has addresses there; neither has those of a fault the same, nor
	# Linux the line above them, which it leaves out without any.
	grep -v '^  \|^Abort\|^trap: SIG' out | # and the shell tells of the abort
		sed 's/^lib.bob:6:15: //; s/ at address .*//; s/^crash: SIGBUS/crash: SIGSEGV/'
	[ "$what" != trap ] || [ -z "$libc" ] || grep -q '^lib.bob:6:15: ' out || cat out
	echo "exit $status"
done 2> /dev/null
done
echo "stripped:"
if [ -n "$libc" ]; then
	lib=$("$bober" build -release -shared $libc lib.bob 2> first) || { cat first; exit 1; }
	cp "$lib" whole.so
	strip "$lib"
	cc app.c -o app "$lib" -Wl,-rpath,"$(dirname "$lib")" -lpthread -ldl -lm
	./app trap > out 2>&1 || true
	id=$(readelf -n whole.so | sed -n 's/.*Build ID: //p')
	grep -q "^  image liblib.so BuildId $id\$" out || { echo "not told as build $id"; cat out; }
	addr2line -f -e whole.so $(sed -n 's/^  at //p' out) > lines < /dev/null
	grep -q '^lib_trap$' lines || cat out lines
fi 2> /dev/null
echo told
