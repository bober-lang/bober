//! The collector of what bober_alloc gives out: precise, finding the refs of frames by LLVM's stack maps, generational,
//! and moving what is young. The heap is pages of 64 KiB, each holding objects of one size (a BiBoP), so that where an
//! object starts follows from any pointer into it. An object starts young, bumped to in a page of its size; a
//! collection traces from the roots, moving each young object it reaches into an old page, and then frees the young
//! pages. An object of over 8 KiB has pages of its own and never moves: it is new until its first collection, which
//! marks it as an old one, and frees it if not reached. An object has no header: a bit for each word of the heap says
//! where refs are, set from its layout when allocated; a bit for each 16 bytes, at an object's start, whether it is
//! marked, or if young moved, its new place then in its first word. Objects without refs are in pages of their own,
//! which no collection scans, and strings' buffers in others of their own.
//!
//! Isolates (spawn) share the heap's address space, so that the write barrier stays a load of a global, but each page
//! is one isolate's, which alone allocates, promotes and collects in it; only taking or freeing a page takes page_mu.
//! Before bober_freeze, the consts are made in the heap of isolate 0, whose roots are the globals in section
//! bober_roots; bober_freeze collects it, makes each of its pages FROZEN, read-only and shared by all, and starts
//! isolate 1, the program's. Each isolate has a copy of its own of the lets, of section bober_lets.
//!
//! A minor collection, once 32 MiB are allocated, or 1/256 of the memory if that is less, but 512 KiB at least, a big
//! object counted as its pages, neither marks nor frees what is
//! old: its roots are the isolate's lets, the refs the stack maps say the frames of its fibers that ran since the last
//! collection hold (src/fiber.c), and the refs of its old objects on dirty cards and in the REACH bytes after each. A
//! card is 512 bytes of the heap, a byte of the 128 MiB before it, which the write barrier sets for each place a ref is
//! stored to, of a value of up to REACH bytes only that of its first (src/backend/backend.bob); so an old object holds
//! a ref to a young or new one only on a dirty card or in the REACH bytes after one, and a fiber that has not run since
//! a collection none. A major collection, once the old objects take over 64 MiB, twice what makes a minor one, and two
//! to four times the bytes live after the last, the more the less of what became old before the last had died by it,
//! traces from every fiber and marks each old object it reaches in place, freeing those left unmarked onto the free
//! lists promotion takes from. Each cleans every card.
//!
//! The pages a collection frees go back to the system if few were taken for the time since the last (WORTH), else are
//! zeroed, which is faster. When pages go back, mimalloc gives its free pages back too, where linked. So that a
//! program that allocates little stays small, one also runs while it waits, once LEAST bytes are allocated and their
//! pages would go back, and the pages zeroed before go back then too, or if there are LEAST of them, on their own.
//! That is once it has waited for as long as this should take, unless a deadline comes sooner than that again
//! (src/io.c's bober_io_wait). A major one then does without the 64 MiB.
//! BOBER_GC_VERIFY=1 checks after each minor's trace that no old object or fiber left still holds a ref to a young
//! object, as one that a missed barrier hides would.

#include "os/os.h"
#include <errno.h>
#include <libunwind.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGE BOBER_PAGE
#define PAGES (1 << 20)  // of address space, 64 GiB at most
#define CARD 9           // the bits of a card's size, as the write barrier has it
#define REACH 64         // the bytes after a card that a value marking only it may end in, as the write barrier has it
#define CARDS ((int64_t)PAGES * PAGE >> CARD)  // the cards of the most heap, which end where it starts
#define SMALL 8192       // the size of the largest object of a size class
#define CLASSES 36       // those of objects with refs; class c + CLASSES is c's size, of objects without, and
                         // c + 2 * CLASSES of strings' buffers

enum { FREE, YOUNG, OLD, BIG, REST, FROZEN };
/// A page: its kind, its size class if young or old, or if big that of class 0 of its family, whether it is of a new
/// big object, the bytes of it used, past which it is zero, or if free those that take memory, the pages of a big
/// object if its first, or else how far back that is, and the isolate.
typedef struct { uint8_t kind, class; bool new; uint32_t used, pages, owner; } Page;

char *bober_heap;  // as the write barrier finds it, and the cards before it
#define heap bober_heap
/// The bytes of address space the heap takes, at most 64 GiB; a program linked with one of its own defines it less,
/// where little is, as on iOS.
__attribute__((weak)) const int64_t bober_heap_size = (int64_t)PAGES * PAGE;
static uint8_t *cards;
static uint64_t *refs;   // a bit for each word of the heap, set if it holds a ref
static uint64_t *marks;  // a bit for each 16 bytes, set at an object's start if marked, or moved
static Page pages[PAGES];
static uint32_t next[PAGES];  // of a first page, the next of its isolate's
static pthread_mutex_t page_mu = PTHREAD_MUTEX_INITIALIZER;  // of taking and freeing pages, and of the totals
static uint32_t top = 1;       // the pages ever used, from 1, so that 0 is no page
static uint32_t hint = 1;      // where the first free page may be
static uint32_t frozen_top;    // top once bober_freeze froze isolate 0's pages, 0 before
static int64_t resident;        // the bytes of the free pages that take memory
static int64_t trimmed;         // when they were last given back
static uint32_t isolates = 1;  // the last isolate's id: 0 the consts', 1 the program's, then those spawned
/// The 16 sizes up to 256 bytes, then 4 for each doubling up to SMALL, each paired with its 24-bit fixed-point
/// reciprocal in 16-byte units so in-page slot rounding is a multiply, never a division; repeated for the 3 families.
#define SZ(s) { (s), ((1u << 24) + (s) / 16 - 1) / ((s) / 16) }
#define SIZE_CLASSES                                                                                     \
  SZ(16), SZ(32), SZ(48), SZ(64), SZ(80), SZ(96), SZ(112), SZ(128), SZ(144), SZ(160), SZ(176), SZ(192), \
  SZ(208), SZ(224), SZ(240), SZ(256), SZ(320), SZ(384), SZ(448), SZ(512), SZ(640), SZ(768), SZ(896),    \
  SZ(1024), SZ(1280), SZ(1536), SZ(1792), SZ(2048), SZ(2560), SZ(3072), SZ(3584), SZ(4096), SZ(5120),   \
  SZ(6144), SZ(7168), SZ(8192)
static const struct { uint32_t size, inv; } classes[3 * CLASSES] = { SIZE_CLASSES, SIZE_CLASSES, SIZE_CLASSES };
#undef SIZE_CLASSES
#undef SZ
static uint8_t classOf[SMALL / 16 + 1];
#define LEAST (512 << 10)  // how many bytes allocated collect at least, and in a wait
#define MOST (32 << 20)    // and at most
static int64_t every = LEAST;  // how many do: LEAST until that many are, then the memory's share; or BOBER_GC_EVERY
static bool told;              // whether BOBER_GC_EVERY says so, and only that collects, not a wait
/// The ns for each byte of the pages taken since the last collection from which they are given back. Giving one back
/// and faulting it in again takes some 0.4 ns a byte more than zeroing it, so that this costs under 1% of an isolate's
/// time.
#define WORTH 64
static bool verify;
static int64_t allocs, allocated, collections, majors;  // in all, for BOBER_GC_STATS, allocs of an isolate once it ends

typedef struct { void *global; const bober_layout *layout; } Root;
BOBER_SECTION(const Root, bober_roots);
/// A let: where its offset in an isolate's lets goes, its size and layout, 32 bytes, as LLVM aligns each to 16.
typedef struct { int64_t *offset; int64_t size; const bober_layout *layout; int64_t pad; } Let;
BOBER_SECTION(const Let, bober_lets);
static int64_t lets_size;
typedef struct { char *young, *old; } Id;

/// An isolate's heap: what it allocates, promotes and collects in, and the roots of it but its frames'.
typedef struct {
  uint32_t id, owned;            // the isolate's, and its first page, which links its others
  uint32_t end;                  // past the last page it took, of which all its are below
  uint32_t bumped[3 * CLASSES];  // the young page of each class being bumped through
  uint32_t filled[3 * CLASSES];  // the old page of each class being filled, 0 if none
  char *spare[3 * CLASSES];      // the old slots of each class free, each linked through its first word
  int64_t reserved;  // what young may reach without a collection, as bober_reserve promised
  int64_t young;     // what has been allocated since the last collection
  int64_t took;      // the bytes of the pages it took since then
  int64_t olds, kept, major;  // the bytes of old objects, the dead since the last major too, those live after it, and
                              // how many make the next collection a major one, if over the least (overdue)
  int64_t last;    // when the last collection ended
  double pace[2], last_pace[2];  // ns per byte allocated for a minor, per old byte for a major, estimated and last
  bool give;       // whether the pages freed go back to the system
  bool minor, verifying;
  void **bottom;  // the frame pointer of the isolate's entry, where a walk of its first fiber's frames stops; 0 between
                 // calls into a library (bober_call_in)
  char **gray;
  int64_t grays, grayCap;
  Id *ids;  // the young objects given an old slot, open addressed and at most half full
  uint64_t idMask, idCount;
  char *lets;                // the isolate's lets, at the offsets bober_gc_start gave them
  bober_union *extra_roots;  // the args a spawned isolate's entry is given, by bober_gc_set_roots
  int64_t nextra_roots, allocs;
} Heap;
static _Thread_local Heap h_;

PROBES

static char *at(uint32_t page) { return heap + (int64_t)page * PAGE; }
/// The index of the word at p in refs, and of the 16 bytes at p in marks.
static uint64_t word(char *p) { return (uint64_t)(p - heap) / 8; }
static uint64_t cell(char *p) { return (uint64_t)(p - heap) / 16; }
static bool bit(const uint64_t *map, uint64_t i) { return map[i / 64] >> i % 64 & 1; }
static void put(uint64_t *map, uint64_t i, bool b) { map[i / 64] = (map[i / 64] & ~(1ull << i % 64)) | (uint64_t)b << i % 64; }
/// Sets the bits of map from i to end to b, a word at a time.
static void fill(uint64_t *map, uint64_t i, uint64_t end, bool b) {
  for (; i < end; i = (i | 63) + 1) {
    uint64_t m = ~0ull << i % 64;
    if (end - i / 64 * 64 < 64) m &= (1ull << end % 64) - 1;
    map[i / 64] = b ? map[i / 64] | m : map[i / 64] & ~m;
  }
}
/// The 64 bits of map from bit i on, and setting those of them set in b.
static uint64_t get64(const uint64_t *map, uint64_t i) {
  return map[i / 64] >> i % 64 | (i % 64 ? map[i / 64 + 1] << (64 - i % 64) : 0);
}
/// The next word only if some of b's bits go there: it may be of the next page, another isolate's.
static void or64(uint64_t *map, uint64_t i, uint64_t b) {
  map[i / 64] |= b << i % 64;
  if (i % 64 && b >> (64 - i % 64)) map[i / 64 + 1] |= b >> (64 - i % 64);
}

/// What BOBER_GC_STATS=1 prints at exit: the objects allocated, their bytes, or if big their pages', the collections,
/// and the heap at its peak.
static void stats(void) {
  fprintf(stderr, "gc: %lld allocs, %lld MiB, %lld collections, %lld major, %lld MiB peak\n",
          (long long)(allocs + h_.allocs), (long long)(allocated + h_.young) >> 20, (long long)collections,
          (long long)majors, (long long)top * PAGE >> 20);
}

/// Starts the running thread's heap, of isolate id, whose entry's frame pointer is at.
static void begin(uint32_t id, void **at) {
  h_ = (Heap){.id = id, .last = bober_mono(), .pace = {1, 1}, .last_pace = {1, 1},
              .bottom = at, .lets = calloc(1, lets_size + 1)};
  if (!h_.lets) fputs("out of memory\n", stderr), bober_end();
}

/// Where a call from outside Bober begins (src/emit.bob's cExport, bober_host_step): with no Bober frames on the
/// running thread's stack, as once a library's bober_init returned, its caller's frame becomes the bottom, which the
/// walk of frames stops at, where the app's own frames start; what the bottom was, which bober_call_out takes. Traps
/// on a thread that runs no Bober, whose heap is none.
void **bober_call_in(void) {
  if (!h_.lets) bober_trap("Bober was called on a thread other than the one that called bober_init");
  void **was = h_.bottom;
  if (!was) h_.bottom = *(void ***)__builtin_frame_address(0);
  return was;
}

/// Only the call that set the bottom clears it: a nested one may return on a fiber long after, when what it saw is no
/// frame of the stack's any more.
void bober_call_out(void **was) {
  if (!was) h_.bottom = 0;
}

bool bober_running(void) { return h_.bottom; }

void bober_gc_isolate(void **at) {
  pthread_mutex_lock(&page_mu);
  uint32_t id = ++isolates;
  pthread_mutex_unlock(&page_mu);
  begin(id, at);
}

/// The bytes s says, a number and maybe kb, mb or gb, of 1024s, in either case and with or without the b; -1 if none.
static int64_t bytes_in(const char *s) {
  char *end;
  errno = 0;
  int64_t n = strtoll(s, &end, 10);
  if (end == s || n < 0 || errno) return -1;
  int c = *end | 32, shift = c == 'k' ? 10 : c == 'm' ? 20 : c == 'g' ? 30 : 0;
  if (shift) end++;
  if ((*end | 32) == 'b') end++;
  return *end || n > INT64_MAX >> shift ? -1 : n << shift;
}

/// The 16 sizes up to 256 bytes, then 4 for each doubling, of up to SMALL; the heap's address space, its cards before,
/// and its bits after: bober_start's first (src/rt.c), with the frame pointer of the program's entry.
void bober_gc_start(void **at) {
  for (int n = 0, c = 0; n <= SMALL / 16; n++) {
    while (16 * n > (int)classes[c].size) c++;
    classOf[n] = c;
  }
  int64_t n = bober_heap_size;
  if (n % PAGE || n > (int64_t)PAGES * PAGE)
    fputs("gc: bober_heap_size is not a multiple of the page size, or over 64 GiB\n", stderr), abort();
  cards = bober_os_reserve(CARDS + n + n / 64 + n / 128);
  if (!cards) fputs("out of memory\n", stderr), bober_end();
  heap = (char *)cards + CARDS;
  // Above 4 GiB, so that a number below 2^32 a packed union holds in its refs' word is no ref ([Unions]).
  if ((uintptr_t)heap >> 32 == 0) fputs("gc: the system placed the heap below 4 GiB\n", stderr), abort();
  refs = (uint64_t *)(heap + n), marks = refs + n / 512;
  for (const Let *l = bober_lets; l < bober_lets_end; l++)
    if (l->offset) *l->offset = lets_size, lets_size += (l->size + 15) & ~15;
  const char *e = getenv("BOBER_GC_EVERY");
  told = e;
  if (e && (every = bytes_in(e)) < 0)
    fprintf(stderr, "invalid BOBER_GC_EVERY \"%s\": use a size like 65536, 64kb or 32mb\n", e), bober_end();
  begin(0, at);
  verify = getenv("BOBER_GC_VERIFY");
  if (getenv("BOBER_GC_STATS")) atexit(stats);
}

/// Leaves what the heap never used of its address space, and of the cards and bits for it, out of a core dump: the
/// kernel writes all 68 GiB, as zeros, to a program that takes dumps, as Ubuntu's apport, which takes minutes. Takes no
/// lock, as the process may have crashed holding it.
void bober_gc_undumped(void) {
  if (!heap) return;
  int64_t n = bober_heap_size, used = (int64_t)__atomic_load_n(&top, __ATOMIC_ACQUIRE) * PAGE;
  bober_os_undumped(cards + (used >> CARD), CARDS - (used >> CARD));
  bober_os_undumped(heap + used, n - used);
  bober_os_undumped((char *)refs + used / 64, (n - used) / 64);
  bober_os_undumped((char *)marks + used / 128, (n - used) / 128);
}

_Noreturn void bober_abort(void) {
  bober_gc_undumped();
  abort();
}

char *bober_lets_base(void) { return h_.lets; }
int bober_lets_started(void) { return h_.id != 0; }

int bober_frozen(void *p) {
  uintptr_t a = (uintptr_t)p - (uintptr_t)heap;
  return a < (uintptr_t)frozen_top * PAGE && pages[a / PAGE].kind == FROZEN;
}

/// As the write barrier: a place outside the heap marks the last card, or one past the heap's, which none scans.
void bober_written(void *p) {
  uint64_t card = (uint64_t)((char *)p - heap) >> CARD;
  cards[card < CARDS ? card : CARDS - 1] = 1;
}

void bober_move(void *to, const void *from, int64_t n) {
  memcpy(to, from, n);
  for (int64_t i = 0; i < n; i += 1 << CARD) bober_written((char *)to + i);
  if (n > 0) bober_written((char *)to + n - 1);
}

/// n free pages in a row, of kind, their memory zero, the running isolate's.
static uint32_t take(int n, int kind) {
  pthread_mutex_lock(&page_mu);
  uint32_t p = top;
  for (uint32_t i = n == 1 ? hint : 1, run = 0; i < top; i++)
    if (pages[i].kind != FREE) run = 0;
    else if (++run == n) {
      p = i + 1 - n;
      break;
    }
  if (n == 1) hint = p + 1;
  if ((int64_t)(p + n) * PAGE > bober_heap_size) fputs("out of memory\n", stderr), bober_end();
  if (p + n > top) __atomic_store_n(&top, p + n, __ATOMIC_RELEASE);
  int64_t held = 0;
  for (int i = 0; i < n; i++) held += pages[p + i].used;
  if (held) __atomic_store_n(&resident, resident - held, __ATOMIC_RELAXED);
  for (int i = 0; i < n; i++) pages[p + i] = (Page){i ? REST : kind, .pages = i ? i : n, .owner = h_.id};
  next[p] = h_.owned;
  pthread_mutex_unlock(&page_mu);
  if (p + n > h_.end) h_.end = p + n;
  h_.took += (int64_t)n * PAGE;
  return h_.owned = p;
}

/// How the heap is paged: of huge pages while 2 MiB or more are reserved, a fault per 2 MiB of them, not per 4 KiB;
/// not once it collects, as of all a long run allocates it pays more than it gains; as the system will before.
static enum { NONE, HUGE, SMALLS } advice;

static void advise(int a) {
  if (a != advice) bober_os_huge(heap, bober_heap_size, (advice = a) == HUGE);
}

/// Whether n bytes of pages are worth giving back, for the time since the last collection.
static bool worth(int64_t n) { return (bober_mono() - h_.last) / WORTH >= n; }

/// Gives back malloc's free pages too, where the program or its launcher links mimalloc.
static void purge(void) {
#ifdef __ELF__
  extern void mi_collect(bool force) __attribute__((weak));
  if (mi_collect) mi_collect(true);
#endif
}

/// Gives n pages from p back by mapping them anew (src/rt.h), advised as the heap is, lest they be a mapping of their
/// own, so that they are zero.
static void renew(uint32_t p, int n) {
  bober_os_renew(at(p), (int64_t)n * PAGE);
  if (advice) bober_os_huge(at(p), (int64_t)n * PAGE, advice == HUGE);
  for (int i = 0; i < n; i++) pages[p + i].used = 0;
}

/// Gives back the free pages that take memory, which collections zeroed, up to 1 MiB in a row at a time, lest it hold
/// up another isolate that takes one.
static void trim(void) {
  for (uint32_t p = 1, end = __atomic_load_n(&top, __ATOMIC_ACQUIRE); p < end;) {
    pthread_mutex_lock(&page_mu);
    while (p < end && (pages[p].kind != FREE || !pages[p].used)) p++;
    int n = 0;
    int64_t held = 0;
    for (; p + n < end && n < 16 && pages[p + n].kind == FREE && pages[p + n].used; n++) held += pages[p + n].used;
    if (n) renew(p, n), __atomic_store_n(&resident, resident - held, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&page_mu);
    p += n;
  }
  __atomic_store_n(&trimmed, bober_mono(), __ATOMIC_RELAXED);
}

/// Frees n pages from p, zeroing them and their bits: several, or any if they are given back, by renewing them. The
/// caller takes them off its isolate's.
static void release(uint32_t p, int n) {
  if (n > 1 || h_.give) renew(p, n);
  else memset(at(p), 0, pages[p].used);  // no more, lest it take memory for what was never written
  memset(&refs[word(at(p)) / 64], 0, (int64_t)n * PAGE / 64);
  memset(&marks[cell(at(p)) / 64], 0, (int64_t)n * PAGE / 128);
  pthread_mutex_lock(&page_mu);
  for (int i = 0; i < n; i++) pages[p + i].kind = FREE;
  if (pages[p].used) __atomic_store_n(&resident, resident + pages[p].used, __ATOMIC_RELAXED);
  if (p < hint) hint = p;
  pthread_mutex_unlock(&page_mu);
}

/// An old slot of class c, its bits 0, counted in olds: a free one, or else the next of the page being filled, whose
/// memory is so only taken as it fills.
static char *promoted(int c) {
  uint32_t sz = classes[c].size;
  char *h = h_.spare[c];
  h_.olds += sz;
  if (h) return h_.spare[c] = *(char **)h, h;
  uint32_t p = h_.filled[c];
  if (!p || pages[p].used + sz > PAGE) p = h_.filled[c] = take(1, OLD), pages[p].class = c;
  h = at(p) + pages[p].used, pages[p].used += sz;
  return h;
}

/// The start of the object in page i (of Page *g) that heap-relative offset a points into.
static inline char *slotAt(uintptr_t a, Page *g, uint32_t i) {
  if (g->kind == BIG) return at(i);
  uint32_t c = g->class;
  return at(i) + (((uint64_t)(a % PAGE / 16) * classes[c].inv >> 24) * classes[c].size);
}

/// The start of the object p points into, and its page, or null if p is not into the running isolate's heap, as into
/// a frame, a constant, a frozen object, isolate 0's, or null. p may be at its object's end, but that is short of its
/// cell's: an array of no room is 24 bytes, and no struct is of none (src/emit.bob).
static char *object(void *p, Page **page) {
  uintptr_t a = (uintptr_t)p - (uintptr_t)heap;
  if (a >= (uintptr_t)h_.end * PAGE) return 0;
  uint32_t i = a / PAGE;
  if (pages[i].kind == REST) i -= pages[i].pages;
  Page *g = *page = &pages[i];
  if (g->owner != h_.id) return 0;
  return slotAt(a, g, i);
}

// Ids. An object's id is where it is once old, which it then never leaves: an old or big one's own address, and a young
// one's the old slot taken for it when first asked, which the next collection moves it into. A slot whose object dies
// young is left unmarked, and so freed by the next major collection, which its bytes count toward as if it had moved.
// The id is that place's offset from the heap, the same wherever the heap is mapped.


/// The entry of young object h, or where it goes.
static Id *entry(char *h) {
  uint64_t i = (uintptr_t)h * 0x9e3779b97f4a7c15 >> 20;
  while (h_.ids[i & h_.idMask].young && h_.ids[i & h_.idMask].young != h) i++;
  return &h_.ids[i & h_.idMask];
}

/// The old slot young object h was given, taking one of class c if none.
static char *slot(char *h, int c) {
  if (2 * (h_.idCount + 1) > h_.idMask + 1) {
    Id *old = h_.ids;
    uint64_t m = h_.idMask;
    h_.idMask = old ? 2 * m + 1 : 63;
    if (!(h_.ids = calloc(h_.idMask + 1, sizeof *h_.ids))) fputs("out of memory\n", stderr), bober_end();
    for (uint64_t i = 0; old && i <= m; i++)
      if (old[i].young) *entry(old[i].young) = old[i];
    free(old);
  }
  Id *e = entry(h);
  if (!e->young) *e = (Id){h, promoted(c)}, h_.idCount++;
  return e->old;
}

/// The old slot young object h was given, or null.
static char *given(char *h) { return h_.idCount ? entry(h)->old : 0; }

uint64_t bober_id(void *p) {
  Page *g;
  char *h = object(p, &g);
  return (uintptr_t)(h && g->kind == YOUNG ? slot(h, g->class) + ((char *)p - h) : p) - (uintptr_t)heap;
}

// Tracing.

/// The place of what heap-relative offset a (in page i, owned by this isolate) points into once traced: a young object
/// moved, an old one marked unless in a minor, where only a new one is, each first reached with refs put on gray.
__attribute__((noinline)) static void *trace(uintptr_t a, Page *g, uint32_t i) {
  if (g->kind == REST) i -= g->pages, g = &pages[i];
  char *p = heap + a, *h = slotAt(a, g, i);
  if (g->kind != YOUNG && (h_.minor && !g->new || bit(marks, cell(h)))) return p;
  if (h_.verifying)
    fputs("internal error: gc: a young ref where a minor collection does not look\n", stderr), bober_abort();
  intptr_t into = p - h;
  if (g->kind == YOUNG) {
    if (bit(marks, cell(h))) return *(char **)h + into;
    int64_t size = classes[g->class].size;
    char *n = given(h);
    if (!n) n = promoted(g->class);
    memcpy(n, h, size);
    for (int64_t w = 0, k = size / 8; g->class < CLASSES && w < k; w += 64)
      or64(refs, word(n) + w, get64(refs, word(h) + w) & (k - w < 64 ? (1ull << (k - w)) - 1 : ~0ull));
    put(marks, cell(h), 1), *(char **)h = n;
    h = n;
  }
  if (!h_.minor || g->kind != YOUNG) put(marks, cell(h), 1);
  if (g->class < CLASSES) {
    if (h_.grays == h_.grayCap && !(h_.gray = realloc(h_.gray, (h_.grayCap = 2 * h_.grayCap + 1024) * sizeof *h_.gray)))
      bober_abort();
    h_.gray[h_.grays++] = h;
  }
  return h + into;
}

/// trace of the ref in p's low 7 bytes, its top byte kept, where a packed union may keep its tag ([Unions]); what is
/// not into the running isolate's pages, or in a minor into an old one, at once, as most refs a minor scans are.
static inline void *traced(void *p) {
  uintptr_t top = (uintptr_t)p >> 56 << 56, a = (uintptr_t)p - top - (uintptr_t)heap;
  if (a >= (uintptr_t)h_.end * PAGE) return p;
  uint32_t i = a / PAGE;
  Page *g = &pages[i];
  if (g->owner != h_.id || h_.minor && (g->kind == OLD || g->kind == BIG && !g->new)) return p;
  return (void *)((uintptr_t)trace(a, g, i) + top);
}

/// Traces the refs in the bytes at p, outside the heap, values laid out as l.
static void root(void **p, int64_t bytes, const bober_layout *l) {
  for (int64_t v = 0; l && v + l->size <= bytes; v += l->size)
    for (int64_t w = 0; w < l->size / 8; w += 64)
      for (uint64_t bits = l->refs[w / 64]; bits; bits &= bits - 1) {
        void **r = &p[v / 8 + w + __builtin_ctzll(bits)];
        *r = traced(*r);
      }
}

/// Traces the refs of the heap from lo to hi.
static void scan(char *lo, char *hi) {
  for (uint64_t i = word(lo), end = word(hi); i < end; i = (i | 63) + 1) {
    uint64_t bits = refs[i / 64] >> i % 64;
    if (end - i < 64) bits &= (1ull << (end - i)) - 1;
    for (; bits; bits &= bits - 1) {
      void **r = (void **)heap + i + __builtin_ctzll(bits), *p = *r, *q = traced(p);
      if (q != p) *r = q;  // what stays, as all in a major, leaves its line clean
    }
  }
}

/// Traces the refs of object h.
static void values(char *h) {
  Page *g = &pages[(h - heap) / PAGE];
  scan(h, h + (g->kind == BIG ? (int64_t)g->pages * PAGE : classes[g->class].size));
}

/// Traces the refs of the running isolate's old objects on a dirty card, or on any card if all. The cards of a page
/// are words of 8, from a multiple of 128 bytes, each word of them clean skipping 4 KiB.
static void dirty(bool all) {
  for (uint32_t p = h_.owned; p; p = next[p]) {
    Page *g = &pages[p];
    // A new big one is traced whole if reached, and one of objects without refs has none.
    if (g->kind == YOUNG || g->new || g->class >= CLASSES) continue;
    char *lo = at(p), *hi = at(p + (g->kind == BIG ? g->pages : 1)), *done = lo;
    const uint64_t *w = (const uint64_t *)(cards + ((lo - heap) >> CARD));
    if (all) scan(lo, hi);
    for (int64_t i = 0; !all && i < (hi - lo) >> CARD >> 3; i++)
      for (uint64_t b = w[i]; b; b &= ~(0xffull << (__builtin_ctzll(b) & 56))) {
        char *c = lo + ((i * 8 + __builtin_ctzll(b) / 8) << CARD), *e = c + (1 << CARD) + REACH;
        if (e > hi) e = hi;
        scan(c > done ? c : done, e), done = e;  // the REACH bytes after the card before not again
      }
  }
}

/// Cleans the cards of n pages from p, writing only the words of them dirty, lest it dirty or fault in clean ones. Those
/// of a page without refs, or freed, stay as written: dirty never scans the first, and of the second, taken again, it
/// scans at most a card more once.
static void clean(uint32_t p, int n) {
  uint64_t *w = (uint64_t *)(cards + ((int64_t)p * PAGE >> CARD));
  for (int64_t i = 0; i < (int64_t)n * PAGE >> CARD >> 3; i++)
    if (w[i]) w[i] = 0;
}

// The stack maps, by which a call's return address tells where the refs live across it are, each the start of an object
// or no address in the heap. Section bober_maps holds them, a Map for each function with such a call, or more for one of
// over 64 KiB, in 4-byte words; the calls without a ref are left out. Between them may be zeros.

/// Calls visit with the frame pointer of where each fiber but the running one parked: those that ran since the last
/// collection, or, if all, every one (src/fiber.c).
void bober_parked(void (*visit)(void **), int all);

/// The refs across a function's calls: where the first call returns to, from this word; the calls; the bytes of a set of
/// slots; how many sets there are, 0 if each call has its own; and where slot 0 is, from the frame pointer, or if odd,
/// less 1, from the stack pointer at the call on x86-64. On arm64 odd ones are from the frame's top: only the bober
/// before this change writes them, which CI builds this one with (.github/workflows/ci.yml). Then where each call
/// returns to, from the first, in order; if there are sets, a byte for each call, its set; and the sets, a bit for each
/// 8 bytes of the frame.
typedef struct { int32_t at, first; uint16_t calls, width, sets, ret[]; } Map;
BOBER_CONSTS(const uint32_t, bober_maps);

/// A Map, the address its calls' are from, 1 before the first's, and how far above its frame pointer its frame's top is,
/// 0 until known; by address.
static struct Fn {
  uintptr_t start;
  const Map *map;
  int32_t above;
} *fns;
static uint64_t nfns;
static pthread_once_t indexed = PTHREAD_ONCE_INIT;

static int earlier(const void *a, const void *b) {
  uintptr_t x = ((const struct Fn *)a)->start, y = ((const struct Fn *)b)->start;
  return (x > y) - (x < y);
}

/// Indexes the stack maps, in two passes, the first counting them.
static void records(void) {
  for (int pass = 0; pass < 2; pass++) {
    nfns = 0;
    for (const uint32_t *w = bober_maps; w < bober_maps_end;) {
      const Map *m = (const Map *)w;
      if (!m->at) {
        w++;
        continue;
      }
      if (pass) fns[nfns] = (struct Fn){(uintptr_t)w + m->at - 1, m};
      nfns++;
      uint64_t sets = m->sets ? m->calls + (uint64_t)m->sets * m->width : (uint64_t)m->calls * m->width;
      w += (offsetof(Map, ret) + 2 * m->calls + sets + 3) / 4;
    }
    if (!pass && !(fns = malloc(nfns * sizeof *fns + 1))) fputs("out of memory\n", stderr), bober_end();
  }
  qsort(fns, nfns, sizeof *fns, earlier);
}

/// The function of the stack maps return address ret is into, the last before it, or null.
static struct Fn *function(uintptr_t ret) {
  uint64_t lo = 0, hi = nfns;
  while (lo < hi) {
    uint64_t mid = (lo + hi) / 2;
    if (fns[mid].start < ret) lo = mid + 1;
    else hi = mid;
  }
  return lo ? &fns[lo - 1] : 0;
}

#if defined(__aarch64__)
/// The top of the frame of f, whose callee's frame pointer is fp, which libunwind finds once for each function, as how
/// far its frame pointer is below it only the function's prologue knows.
static char *frame_top(struct Fn *f, void **fp) {
  if (!f->above) {
    unw_context_t ctx;
    unw_cursor_t u;
    unw_word_t top;
    unw_proc_info_t info;
    unw_getcontext(&ctx), unw_init_local(&u, &ctx);
    // The return address less 1, in the call, which may end f.
    unw_set_reg(&u, UNW_AARCH64_FP, (uintptr_t)*fp), unw_set_reg(&u, UNW_REG_IP, (uintptr_t)fp[1] - 1);
    // The step to a caller libunwind does not know, as main's in the C library, ends the stack (0) but is taken; this
    // frame it must know.
    if (unw_get_proc_info(&u, &info) || unw_step(&u) < 0)
      fputs("internal error: gc: a stack frame libunwind does not know\n", stderr), bober_abort();
    unw_get_reg(&u, UNW_REG_SP, &top);
    f->above = (char *)top - (char *)*fp;
  }
  return (char *)*fp + f->above;
}
#endif

/// Traces the refs a frame of f holds across its call, which returns to at from the first; fp is the callee's frame
/// pointer.
static void mapped(struct Fn *f, void **fp, uintptr_t at) {
  const Map *m = f->map;
  uint32_t lo = 0, hi = m->calls;
  while (lo < hi) {
    uint32_t mid = (lo + hi) / 2;
    if (m->ret[mid] < at) lo = mid + 1;
    else hi = mid;
  }
  if (lo == m->calls || m->ret[lo] != at) return;
  const uint8_t *sets = (const uint8_t *)&m->ret[m->calls];
  const uint8_t *set = m->sets ? sets + m->calls + (uint64_t)sets[lo] * m->width : sets + (uint64_t)lo * m->width;
#if defined(__aarch64__)
  char *from = m->first & 1 ? frame_top(f, fp) : *fp;
#else
  char *from = m->first & 1 ? (char *)(fp + 2) : *fp;
#endif
  void **slots = (void **)(from + (m->first & ~1));
  for (uint32_t i = 0; i < m->width; i++)
    for (uint32_t bits = set[i]; bits; bits &= bits - 1) {
      void **r = &slots[8 * i + __builtin_ctz(bits)];
      *r = traced(*r);
    }
}

/// Traces the refs each frame of a stack holds across its call. From the frame of frame pointer fp, each frame's
/// caller's is where its own points, with the return address into it after, up to the program's entry or a fiber's
/// first frame, whose caller's is 0. The first indexes the stack maps, which a program that collects only to freeze
/// never reads.
static void frames(void **fp) {
  pthread_once(&indexed, records);
  for (; fp && fp != h_.bottom; fp = *fp) {
    struct Fn *f = function((uintptr_t)fp[1]);
    if (f) mapped(f, fp, (uintptr_t)fp[1] - f->start - 1);
  }
}

enum Collection { AUTOMATIC, WAITING, MINOR, MAJOR, FREEZE };

/// Whether the next collection is a major one, where one of each `least` bytes allocated is.
static bool overdue(int64_t least) { return h_.olds > h_.major && h_.olds > 2 * least; }

/// Traces from the running isolate's roots, then frees its young pages, the new objects not reached and, in a major,
/// the old ones; freezing, only from bober_roots. Probes bober:gc_start with the bytes allocated since the last
/// collection, and bober:gc_end with those old.
static void collect(enum Collection kind) {
  PROBE(gc_start, h_.young);
  h_.minor = kind == MINOR || (kind == AUTOMATIC && !overdue(every)) || (kind == WAITING && !overdue(LEAST));
  int64_t from = bober_mono(), bytes = h_.minor ? h_.young : h_.olds;
  h_.give = worth(h_.took);
  memset(h_.bumped, 0, sizeof h_.bumped);
  for (const Root *g = bober_roots; !frozen_top && g < bober_roots_end; g++)
    if (g->global) root(g->global, g->layout->size, g->layout);
  if (kind != FREEZE) {
    frames(__builtin_frame_address(0));
    bober_parked(frames, !h_.minor);
    for (const Let *l = bober_lets; l < bober_lets_end; l++)
      if (l->offset) root((void **)(h_.lets + *l->offset), l->size, l->layout);
    for (int64_t i = 0; i < h_.nextra_roots; i++) h_.extra_roots[i].ref = traced(h_.extra_roots[i].ref);
  }
  if (h_.minor) dirty(false);
  while (h_.grays) values(h_.gray[--h_.grays]);
  if (h_.minor && verify) h_.verifying = true, bober_parked(frames, true), dirty(true), h_.verifying = false;
  free(h_.ids), h_.ids = 0, h_.idMask = h_.idCount = 0;
  if (!h_.minor) memset(h_.spare, 0, sizeof h_.spare);
  int64_t live = 0;
  for (uint32_t *pp = &h_.owned, p; (p = *pp);) {
    Page *g = &pages[p];
    if (g->kind == YOUNG) {
      *pp = next[p], release(p, 1);
      continue;
    } else if (h_.minor && !(g->kind == BIG && g->new)) {
    } else if (g->kind == BIG) {
      int64_t size = (int64_t)g->pages * PAGE;
      if (!bit(marks, cell(at(p)))) {
        *pp = next[p], release(p, g->pages);
        continue;
      }
      put(marks, cell(at(p)), 0), live += size, h_.olds += g->new ? size : 0, g->new = false;
    } else if (g->kind == OLD) {
      int64_t n = 0, size = classes[g->class].size;
      char *end = at(p) + g->used;
      for (char *h = at(p); h < end; h += size) n += bit(marks, cell(h));
      if (!n) {
        if (h_.filled[g->class] == p) h_.filled[g->class] = 0;
        *pp = next[p], release(p, 1);
        continue;
      }
      live += n * size;
      for (char *h = at(p); h < end; h += size)
        if (bit(marks, cell(h))) put(marks, cell(h), 0);
        else {
          if (g->class < CLASSES) fill(refs, word(h), word(h + size), 0);
          *(char **)h = h_.spare[g->class], h_.spare[g->class] = h;
        }
    }
    if (g->class < CLASSES) clean(p, g->kind == BIG ? g->pages : 1);
    pp = &next[p];
  }
  if (!h_.minor) {
    // The next major once what becomes old, dying as what became old since the last did, leaves as many bytes dead as
    // live: twice live if all of it died, at most four times if little did.
    double dead = h_.olds - live, since = h_.olds - h_.kept;
    int64_t more = dead * 3 <= since ? 3 * live : dead >= since ? live : live * since / dead;
    h_.kept = h_.olds = live, h_.major = live + more;
  }
  pthread_mutex_lock(&page_mu);
  allocated += h_.young, collections++, majors += !h_.minor;
  pthread_mutex_unlock(&page_mu);
  if (advice) advise(SMALLS);
  if (h_.give) purge();
  h_.young = h_.took = h_.reserved = 0;
  h_.last = bober_mono();
  // Take the faster of the last two, lest one slow collection leave no wait long enough for the next.
  if (bytes >= LEAST) {
    double pace = (double)(h_.last - from) / bytes, last = h_.last_pace[!h_.minor];
    h_.pace[!h_.minor] = pace < last ? pace : last;
    h_.last_pace[!h_.minor] = pace;
  }
  PROBE(gc_end, h_.olds);
}

/// Frees what the running isolate's heap holds but its pages, counting its allocations in all.
static void drop(void) {
  free(h_.gray), free(h_.lets), free(h_.ids);
  h_.lets = 0;  // no heap: bober_call_in traps
  pthread_mutex_lock(&page_mu);
  allocs += h_.allocs, allocated += h_.young;
  pthread_mutex_unlock(&page_mu);
}

void bober_collect(int full) { collect(full ? MAJOR : MINOR); }

int64_t bober_gc_patience(int64_t most) {
  int64_t held = __atomic_load_n(&resident, __ATOMIC_RELAXED), last = __atomic_load_n(&trimmed, __ATOMIC_RELAXED);
  if (told || !frozen_top || (h_.young < LEAST && held < LEAST)) return 0;
  bool major = overdue(LEAST);
  // To give back what is held takes some 0.5 ns a byte.
  int64_t takes = (h_.young < LEAST ? 0 : h_.pace[major] * (major ? h_.olds : h_.young)) + held / 2 + 1;
  int64_t since = bober_mono() - (h_.last > last ? h_.last : last);
  int64_t left = (h_.took + held) * WORTH - since, n = left > takes ? left : takes;
  return most - n > takes ? n : 0;
}

void bober_gc_wait(void) {
  if (h_.young >= LEAST) collect(WAITING);
  else purge();  // only trimming, so collect did not do it
  if (__atomic_load_n(&resident, __ATOMIC_RELAXED) >= LEAST) trim();
}

void bober_freeze(void) {
  collect(FREEZE);
  for (uint32_t p = h_.owned; p; p = next[p]) {
    int n = pages[p].kind == BIG ? pages[p].pages : 1;
    int64_t size = pages[p].kind == BIG ? n * PAGE : classes[pages[p].class].size;
    char *end = pages[p].kind == BIG ? at(p + n) : at(p) + pages[p].used;
    for (char *h = at(p); pages[p].class >= 2 * CLASSES && h + size <= end; h += size)
      ((int64_t *)h)[1] = -1;  // a string's buffer, used up to past its end, so that none appends to it
    for (int i = 0; i < n; i++) pages[p + i].kind = FROZEN;
    bober_os_protect(at(p), (int64_t)n * PAGE, true);
  }
  frozen_top = top;
  void **bottom = h_.bottom;
  drop(), begin(1, bottom);
}

/// Frees the running isolate's heap, as it ends.
void bober_gc_finish(void) {
  int64_t bytes = 0;
  for (uint32_t p = h_.owned; p; p = next[p]) bytes += PAGE;
  h_.give = worth(bytes);
  for (uint32_t p = h_.owned, n; p; p = n) n = next[p], release(p, pages[p].kind == BIG ? pages[p].pages : 1);
  drop();
  if (h_.give) purge();
}

/// Sets the bits of the refs of the n bytes at p, values laid out as l, of which n is a multiple; if l's low bit is set,
/// an array's cell: its length, capacity and data, a ref, then its elements, which push zeroes once it moves them
/// (builtin/array.bob).
__attribute__((noinline)) static void lay(char *p, int64_t n, const bober_layout *l) {
  if ((uintptr_t)l & 1) put(refs, word(p) + 2, 1), p += 24, n -= 24, l = (const bober_layout *)((uintptr_t)l - 1);
  if (!l) return;
  uint64_t k = l->size / 8, i = word(p), end = word(p + n);  // the words of a value, and where they are
  if (k == 1) {  // each a ref, as the elements of an array of refs, or none
    if (l->refs[0] & 1) fill(refs, i, end, 1);
    return;
  }
  if (k > 64) {
    for (; i < end; i += k)
      for (uint64_t w = 0; w < k; w += 64) or64(refs, i + w, l->refs[w / 64]);
    return;
  }
  // Each word of bits made in a register of the values that overlap it, which start every k bits from i.
  for (uint64_t w = i / 64 * 64; w < end; w += 64) {
    uint64_t bits = 0;
    for (uint64_t s = w > i ? w - (w - i) % k : i; s < w + 64 && s < end; s += k)
      bits |= s >= w ? l->refs[0] << (s - w) : l->refs[0] >> (w - s);
    refs[w / 64] |= bits;
  }
}

/// Sets every to the memory's share.
static void share(void) {
  int64_t n = bober_os_memory() / 256;
  every = !n || n > MOST ? MOST : n < LEAST ? LEAST : n;
}

/// Whether so much is allocated that it collects. Only a program that allocates LEAST asks for the memory there is,
/// which takes a small one a good part of its time.
static bool full(void) {
  static pthread_once_t shared = PTHREAD_ONCE_INIT;
  if (h_.young > every && !told) pthread_once(&shared, share);
  return h_.young > every;
}

/// What bober_alloc does but bump: collects, and takes a page or a big object's pages, new. A size over the heap's, as
/// one that overflowed, is out of memory here, before take counts its pages in an int.
__attribute__((noinline, cold)) static void *slow(int64_t n, int64_t size, int c, const bober_layout *l) {
  if ((uint64_t)size > (uint64_t)bober_heap_size) fputs("out of memory\n", stderr), bober_end();
  if ((h_.young += size) > h_.reserved && full()) collect(AUTOMATIC);
  char *h;
  if (size > SMALL) {
    uint32_t p = take((size + PAGE - 1) / PAGE, BIG);
    int64_t rest = (int64_t)pages[p].pages * PAGE - size;
    pages[p].new = true, pages[p].class = c, pages[p].used = size < PAGE ? size : PAGE, h = at(p);
    h_.young += rest, h_.reserved += rest;  // it takes whole pages, which bober_reserve's callers do not count
  } else {
    Page *g = &pages[h_.bumped[c]];
    if (!h_.bumped[c] || g->used + classes[c].size > PAGE) {
      h_.bumped[c] = take(1, YOUNG);
      g = &pages[h_.bumped[c]];
      g->class = c;
    }
    h = at(h_.bumped[c]) + g->used;
    g->used += classes[c].size;
  }
  if (l) lay(h, n, l);
  return h;
}

/// Collects now if what was allocated would, so that slow does not while n more bytes are allocated.
void bober_reserve(int64_t n) {
  if (h_.young + n <= h_.reserved) return;  // within what was reserved before, as bober's first 512 MiB
  if (full()) collect(AUTOMATIC);
  h_.reserved = h_.young + n;
  if (n >= 2 << 20 && !advice) advise(HUGE);
}

/// Counts n bytes less as allocated (src/rt.h), lest mapping a large file collect.
void bober_unallocated(int64_t n) { h_.young -= n; }

/// Bumps through the young page of class c of the size, which no page yet is before the first allocation.
static inline void *bump(int64_t n, int c, const bober_layout *l) {
  int64_t size = (n + 15) & ~15;
  h_.allocs++;
  PROBE(alloc, n);
  int big = (uint64_t)size > SMALL;  // a negative size, as one that overflowed, too
  c += big ? 0 : classOf[size / 16];
  Page *g = &pages[h_.bumped[c]];
  if (__builtin_expect(big || h_.young + size > every && h_.young + size > h_.reserved || !h_.bumped[c] ||
                       g->used + classes[c].size > PAGE, 0))
    return slow(n, size, c, l);
  h_.young += size;
  char *h = at(h_.bumped[c]) + g->used;
  g->used += classes[c].size;
  if (l && !((uintptr_t)l & 1) && n == l->size && n <= 512) or64(refs, word(h), l->refs[0]);
  else if (l == (const bober_layout *)1) put(refs, word(h) + 2, 1);  // an array of no refs, as i32[] or u8[]
  else if (l) lay(h, n, l);
  return h;
}

void *bober_alloc(int64_t n, const bober_layout *l) { return bump(n, l ? 0 : CLASSES, l); }

void *bober_strbuf(int64_t n) { return bump(n, 2 * CLASSES, 0); }

void bober_gc_set_roots(bober_union *roots, int64_t n) { h_.extra_roots = roots, h_.nextra_roots = n; }

// Isolates' values (spawn, [Deferred computation]): a value crosses as a copy of its object's bytes, of which a ref may
// be only to what no isolate writes, as a frozen object or a constant, to the object itself, a string's to its buffer,
// whose bytes go with it, or an array's to the block of its elements, copied with it but no further.

/// A ref of a copy to fix once imported: at at, to off into the object if bytes and sub are null, else to a new buffer
/// of the len bytes, or to the copy sub of another object; the tag its top byte.
typedef struct { int64_t at, off, len; uint8_t tag; char *bytes; struct bober_transfer *sub; } Fix;
typedef struct bober_transfer {
  const bober_layout *layout;
  bober_layout *made;  // the layout made of the object's bits, if no hint gave one
  int64_t size, total;  // total: what it allocates once imported, those it holds too
  char *data;
  Fix *fixes;
  int64_t nfixes;
} bober_transfer;

void bober_transfer_free(bober_transfer *t) {
  if (!t) return;
  for (int64_t i = 0; i < t->nfixes; i++) free(t->fixes[i].bytes), bober_transfer_free(t->fixes[i].sub);
  free(t->fixes), free(t->data), free(t->made), free(t);
}

static bober_transfer *whole(char *h, Page *g, int nested);

/// A copy of the size bytes at p, values laid out as l, or null if a ref of them may not cross; nested if the copy
/// of an object another holds, whose refs may not be to others.
static bober_transfer *copy(char *p, int64_t size, const bober_layout *l, bober_layout *made, int nested) {
  bober_transfer *t = bober_malloc(sizeof *t);
  *t = (bober_transfer){l, made, size, (size + 15) & ~15, bober_malloc(size + 1)};
  uint64_t *w = memcpy(t->data, p, size);
  for (int64_t k = 0; l && k < size / 8; k += 64)
    for (uint64_t bits = l->refs[k / 64]; bits; bits &= bits - 1) {
      int64_t i = k + __builtin_ctzll(bits);
      uint8_t tag = w[i] >> 56;
      char *r = (char *)(w[i] << 8 >> 8);
      Page *g;
      char *h = object(r, &g);
      Fix f = {i * 8, r - p, 0, tag};
      if (!h) continue;
      if (r >= p && r < p + size) {
      } else if (g->class >= 2 * CLASSES && i >= 2 && (w[i - 2] & 0xff) == 0xff) {
        f.len = w[i - 2] >> 8, f.bytes = bober_malloc(f.len + 1), memcpy(f.bytes, r + w[i - 1], f.len);
        t->total += (16 + f.len + 15) & ~15;
      } else if (!nested && h == r && g->class < 2 * CLASSES && (f.sub = whole(h, g, 1))) {
        t->total += f.sub->total;
      } else {
        bober_transfer_free(t);
        return 0;
      }
      t->fixes = bober_realloc(t->fixes, (t->nfixes + 1) * sizeof *t->fixes);
      t->fixes[t->nfixes++] = f, w[i] = 0;
    }
  return t;
}

/// A copy of object h of page g, laid out as the collector's bits of it say.
static bober_transfer *whole(char *h, Page *g, int nested) {
  int64_t size = g->kind == BIG ? (int64_t)g->pages * PAGE : classes[g->class].size;
  bober_layout *made = 0;
  if (g->class < CLASSES) {
    made = calloc(1, sizeof *made + (size / 512 + 1) * 8);
    made->size = size;
    for (int64_t k = 0; k < size / 8; k += 64)
      made->refs[k / 64] = get64(refs, word(h) + k) & (size / 8 - k < 64 ? (1ull << (size / 8 - k)) - 1 : ~0ull);
  }
  return copy(h, size, made, made, nested);
}

/// Whether u may cross, a copy of it made in out: hint_size bytes of it laid out as hint_layout, else its object, -2 if an
/// array's (src/emit.bob).
int bober_export(bober_union u, const bober_layout *hint_layout, int64_t hint_size, bober_transfer **out) {
  Page *g;
  char *h = object(u.ref, &g);
  *out = 0;
  if (!h) return 1;
  if (hint_size >= 0) return !!(*out = copy(u.ref, hint_size, hint_layout, 0, 1));
  if (h != u.ref || g->class >= 2 * CLASSES) return 0;
  return !!(*out = whole(h, g, hint_size != -2));
}

/// The object t is a copy of, and those it holds, allocated new, as bober_import reserved.
static char *placed(const bober_transfer *t) {
  char *o = bober_alloc(t->size, t->layout);
  memcpy(o, t->data, t->size);
  for (int64_t i = 0; i < t->nfixes; i++) {
    const Fix *f = &t->fixes[i];
    char *r = o + f->off;
    if (f->sub) r = placed(f->sub);
    if (f->bytes) {
      r = bober_strbuf(16 + f->len);
      ((int64_t *)r)[0] = ((int64_t *)r)[1] = f->len;
      memcpy(r + 16, f->bytes, f->len);
      *(int64_t *)(o + f->at - 8) = 16;
    }
    *(uintptr_t *)(o + f->at) = (uintptr_t)r | (uintptr_t)f->tag << 56;
    bober_written(o + f->at);
  }
  return o;
}

bober_union bober_import(bober_union u, const bober_transfer *t) {
  if (t) bober_reserve(t->total), u.ref = placed(t);
  return u;
}
