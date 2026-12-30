//! The system's own log, for std/log: Android's and iOS's, as nothing an app writes to its stderr is kept there. It has the
//! time and the program of each message itself.

#ifdef __ANDROID__
#include <android/log.h>
#include <dlfcn.h>
#include <pthread.h>

static int (*bober_log_write)(int, const char *, const char *);

/// Loaded, not linked, so that no program is to be linked with -llog but one that calls it itself.
static void bober_log_load(void) {
  void *log = dlopen("liblog.so", RTLD_NOW);
  if (log) bober_log_write = dlsym(log, "__android_log_write");
}
#elif defined(__ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__)
#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// What os/log.h's macros call: they need a builtin of clang's, which lays out the arguments as bober_log does.
extern char __dso_handle;
void *os_log_create(const char *subsystem, const char *category);
bool os_log_type_enabled(void *log, uint8_t type);
void _os_log_impl(void *image, void *log, uint8_t type, const char *format, uint8_t *arguments, uint32_t size);

static char bober_log_app[256];

/// The app's bundle identifier, which its messages are told apart by, or a program's name if it is in no bundle.
/// CoreFoundation is loaded, as in std/tls/tls.h.
static void bober_log_load(void) {
  void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_LAZY);
  void *(*bundle)(void) = cf ? dlsym(cf, "CFBundleGetMainBundle") : 0;
  void *(*identifier)(void *) = cf ? dlsym(cf, "CFBundleGetIdentifier") : 0;
  unsigned char (*string)(void *, char *, long, unsigned) = cf ? dlsym(cf, "CFStringGetCString") : 0;
  void *app = bundle && identifier && string ? bundle() : 0, *id = app ? identifier(app) : 0;
  if (!id || !string(id, bober_log_app, sizeof bober_log_app, 0x08000100))  // kCFStringEncodingUTF8
    strlcpy(bober_log_app, getprogname(), sizeof bober_log_app);
}
#endif

/// Logs text at level, 0 for debug to 3 for error, under scope, "" for none. Nothing where a program's log is its
/// stderr.
static void bober_log(int level, const char *scope, const char *text) {
#ifdef __ANDROID__
  static pthread_once_t loaded = PTHREAD_ONCE_INIT;
  pthread_once(&loaded, bober_log_load);
  // Without a tag, it is the program's name.
  if (bober_log_write) bober_log_write(ANDROID_LOG_DEBUG + level, *scope ? scope : 0, text);
#elif defined(__ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__)
  static pthread_once_t loaded = PTHREAD_ONCE_INIT;
  pthread_once(&loaded, bober_log_load);
  static const uint8_t types[] = {2, 1, 0, 16};  // OS_LOG_TYPE_DEBUG, _INFO, _DEFAULT and _ERROR
  void *log = os_log_create(bober_log_app, scope);  // the same for the same names, never freed
  if (!os_log_type_enabled(log, types[level])) return;
  // One argument, public, as others are left out of what is read: a string, of a pointer's 8 bytes.
  uint8_t arguments[12] = {2, 1, 0x22, 8};
  memcpy(arguments + 4, &text, 8);
  _os_log_impl(&__dso_handle, log, types[level], "%{public}s", arguments, sizeof arguments);
#endif
}
