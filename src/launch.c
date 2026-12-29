//! The launcher of images, a debug build's programs as shared libraries (src/link): `launch <image> <entry>[@<version>]
//! args...` loads the image and returns what its entry returns, called as C's main with the args, the entry's name, and
//! version if given, first, by which the program knows the code it runs (src/lift.bob's compilerId). Linux runs the
//! distributed launcher as `<sysroot>/usr/lib/libc.so launch ...` to keep it relocatable. For dbg a local launcher
//! names that loader in PT_INTERP, as each does for a given sysroot. macOS uses the system loader, and the launcher is
//! linked by the bober that runs it, as the system treats a program as the SDK its executable names did. An image named
//! `*.run` is a run's own link to it, removed once loaded. The image is locked shared while it runs, as a build writes
//! one in place only if none has it (src/bober.bob). With bober's own C library its malloc, mimalloc, is the images' and
//! the C library's, as it exports it.
//! On macOS a load over half a second is most likely the system's scan for malware, which each new image has unless the
//! terminal is a developer tool: the launcher then says once a build directory how to turn that off.

#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <spawn.h>
#include <sys/wait.h>
#include <time.h>
#else
#include <sys/auxv.h>
#include <sys/personality.h>
#endif

/// Runs this launcher again without ASLR, if it can and has not: tests' addresses, and so the ids of what is outside the
/// heap (src/gc.c), are then the same each run. The processes they start inherit it on Linux.
static void fixed(int argc, char **argv) {
	extern char **environ;
#ifdef __APPLE__
	char path[PATH_MAX];
	uint32_t n = sizeof path;
	posix_spawnattr_t a;
	if (getenv("BOBER_ASLR")) {
		unsetenv("BOBER_ASLR"); // the run again, once, though the system ran it with ASLR still
		return;
	}
	if (_NSGetExecutablePath(path, &n) || posix_spawnattr_init(&a)) return;
	setenv("BOBER_ASLR", "off", 1);
	posix_spawnattr_setflags(&a, POSIX_SPAWN_SETEXEC | 0x100); // _POSIX_SPAWN_DISABLE_ASLR
	posix_spawn(0, path, 0, &a, argv, environ);
#else
	int p = personality(0xffffffff);
	if (p == -1 || p & ADDR_NO_RANDOMIZE || personality(p | ADDR_NO_RANDOMIZE) == -1) return;
	if (!getauxval(AT_BASE)) { // no loader's: the program is the loader, which runs this one
		char **v = malloc((argc + 2) * sizeof *v); // its args, then this one's
		v[0] = "ld.so", memcpy(v + 1, argv, (argc + 1) * sizeof *v);
		argv = v;
	}
	execve("/proc/self/exe", argv, environ);
#endif
}

#ifdef __APPLE__
/// `launch -slow <ms> <stamp>`: says on the terminal that the system took ms to load an image, and what to do, unless
/// it lets this terminal's programs run unscanned, as ExecutionPolicy says, or the file stamp is there, which it makes.
/// Says nothing if it cannot ask, the setting is not the user's to change, or the program runs in the background, whose
/// writes to the terminal may stop it.
static int slow(int ms, const char *stamp) {
	sigset_t alarms;
	sigemptyset(&alarms), sigaddset(&alarms, SIGALRM);
	signal(SIGALRM, SIG_DFL), sigprocmask(SIG_UNBLOCK, &alarms, 0);
	alarm(2); // ends this process, which the program waits for, if the system does not answer
	void *policy = dlopen("/System/Library/Frameworks/ExecutionPolicy.framework/ExecutionPolicy", RTLD_LAZY);
	if (!policy) return 0;
	void *(*class)(const char *) = (void *(*)(const char *))dlsym(policy, "objc_getClass");
	void *(*selector)(const char *) = (void *(*)(const char *))dlsym(policy, "sel_registerName");
	void *(*method)(void *, void *) = (void *(*)(void *, void *))dlsym(policy, "class_getInstanceMethod");
	void *send = dlsym(policy, "objc_msgSend");
	void *tool = class && selector && method && send ? class("EPDeveloperTool") : 0;
	if (!tool || !method(tool, selector("authorizationStatus"))) return 0;
	tool = ((void *(*)(void *, void *))send)(tool, selector("new"));
	long status = tool ? ((long (*)(void *, void *))send)(tool, selector("authorizationStatus")) : 3;
	if (status != 0 && status != 2) return 0; // neither not determined nor denied, but restricted or authorized
	int out = open("/dev/tty", O_WRONLY | O_CLOEXEC); // a test's stderr is its log
	if (out < 0 || tcgetpgrp(out) != getpgrp()) return 0;
	int made = open(stamp, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0666);
	if (made < 0) return 0;
	dprintf(out, "%s"
		"bober: macOS took %d.%d s to load this program, most likely to scan it for malware, as it does each time\n"
		"the program changes. To avoid the wait, turn on your terminal in System Settings > Privacy & Security >\n"
		"Developer Tools, adding it if it is not listed, then restart it. macOS then no longer scans what you run\n"
		"from it. tmux and zellij need their own entry there. To open that page, run:\n"
		"  open 'x-apple.systempreferences:com.apple.preference.security?Privacy_DevTools'\n",
		getenv("BOBER_TTY") ? "\r\x1b[K" : "", ms / 1000, ms / 100 % 10); // over bober test's progress
	return 0;
}

/// Runs slow for the image at path, which took ms to load, and waits for it: a process of its own, as what it asks
/// starts threads, and would move what a test allocates.
static void explain(const char *path, int ms) {
	extern char **environ;
	char self[PATH_MAX], stamp[PATH_MAX], time[16];
	uint32_t n = sizeof self;
	pid_t pid;
	int dir = strrchr(path, '/') - path;
	if (_NSGetExecutablePath(self, &n) || snprintf(stamp, sizeof stamp, "%.*s/slow-load", dir, path) >= sizeof stamp
		|| !access(stamp, F_OK)) return;
	snprintf(time, sizeof time, "%d", ms);
	char *args[] = {"launch", "-slow", time, stamp, 0};
	if (!posix_spawn(&pid, self, 0, 0, args, environ)) waitpid(pid, 0, 0);
}
#endif

int main(int argc, char **argv) {
#ifdef __APPLE__
	if (argc == 4 && !strcmp(argv[1], "-slow")) return slow(atoi(argv[2]), argv[3]);
#endif
	if (argc >= 3 && !strncmp(argv[2], "bober.tests.", 12)) fixed(argc, argv);
	char path[PATH_MAX]; // absolute, as a name without a slash is looked for among the system's libraries
	int fd = argc < 3 ? -1 : open(argv[1], O_RDONLY | O_CLOEXEC);
	if (fd >= 0) flock(fd, LOCK_SH);
	const char *at = argc < 3 ? 0 : realpath(argv[1], path) ? path : argv[1];
#ifdef __APPLE__
	uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#endif
	void *image = at ? dlopen(at, RTLD_NOW) : 0;
#ifdef __APPLE__
	uint64_t ms = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start) / 1000000;
	// Whether who runs it sees what it prints; bober test sets BOBER_TTY if so.
	int seen = (isatty(1) && isatty(2) || getenv("BOBER_TTY")) && !getenv("CI");
#endif
	int (*entry)(int, char **, int) = 0;
	if (image) entry = (int (*)(int, char **, int))dlsym(image, strndup(argv[2], strcspn(argv[2], "@")));
	const char *run = argc < 3 ? 0 : strrchr(argv[1], '.');
	if (run && !strcmp(run, ".run")) {
		remove(argv[1]);
#ifdef __APPLE__
		// Not over ssh, whose programs no terminal's setting is for, nor of dbg, whose link is no run's.
		if (image && ms > 500 && seen && !getenv("SSH_CONNECTION")) explain(at, ms);
#endif
	}
	if (!entry) {
		fprintf(stderr, "launch: %s\n", argc < 3 ? "usage: launch <image> <entry>[@<version>] args..." : dlerror());
		return 127;
	}
	return entry(argc - 2, argv + 2, fd);
}
