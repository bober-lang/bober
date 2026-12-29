#include <libunwind.h>
#include <sys/mman.h>
#include "os/os.h"

static int trace_image = -1;

typedef struct {
  uintptr_t pc, start;
  const char *name, *dir, *file;
  unsigned line, column;
} TraceFrame;

typedef struct {
  uintptr_t boundary;
  unsigned count;
  bool truncated;
  TraceFrame frames[65];  // reserve the last slot for the original throw PC
} Trace;

static _Unwind_Reason_Code trace_frame(struct _Unwind_Context *context, void *data) {
  Trace *trace = data;
  uintptr_t pc = _Unwind_GetIP(context);
  if (!pc) return _URC_END_OF_STACK;
  if (trace->count == sizeof trace->frames / sizeof *trace->frames - 1) {
    trace->truncated = true;
    return _URC_END_OF_STACK;
  }
  TraceFrame *frame = &trace->frames[trace->count++];
  frame->pc = pc - 1;
  frame->start = _Unwind_GetRegionStart(context);
  return frame->pc == trace->boundary ? _URC_END_OF_STACK : _URC_NO_REASON;
}

static Trace *capture_trace(uintptr_t boundary) {
  Trace *trace = calloc(1, sizeof *trace);
  if (trace) {
    trace->boundary = boundary;
    _Unwind_Backtrace(trace_frame, trace);
  }
  return trace;
}

/// The frames from at on, the first of the instruction there, the others of calls.
static void trace_walk(Trace *trace, bober_at at) {
  unw_context_t context;
  unw_cursor_t cursor;
  trace->count = 0;
  if (unw_getcontext(&context) || unw_init_local(&cursor, &context)) return;
  unw_set_reg(&cursor, UNW_REG_IP, at.pc);  // first, as it may move the stack pointer
  unw_set_reg(&cursor, UNW_REG_SP, at.sp);
#if defined(__aarch64__)
  unw_set_reg(&cursor, UNW_AARCH64_FP, at.fp);
  unw_set_reg(&cursor, UNW_AARCH64_LR, at.lr);
#else
  unw_set_reg(&cursor, UNW_X86_64_RBP, at.fp);
#endif
  do {
    unw_word_t pc;
    unw_proc_info_t info;
    if (unw_get_reg(&cursor, UNW_REG_IP, &pc) || !pc) return;
    if (trace->count == sizeof trace->frames / sizeof *trace->frames - 1) {
      trace->truncated = true;
      return;
    }
    trace->frames[trace->count] = (TraceFrame){.pc = trace->count ? pc - 1 : pc,
                                               .start = unw_get_proc_info(&cursor, &info) ? 0 : info.start_ip};
    trace->count++;
  } while (unw_step(&cursor) > 0);
}

/// Of what a signal interrupted at at. No unwind table is of the C library's assembly, nor of no code, once called:
/// then from where that returns to, the call being before it, by the frame pointer if on arm64 it shows that it made a
/// frame, else as if it made none, else by the frame pointer. Only one such function is passed: of a crash in one that
/// another called, the trace ends there, and is empty if at once.
static Trace *trace_interrupted(bober_at at) {
  Trace *trace = calloc(1, sizeof *trace);
  if (!trace) return 0;
  trace_walk(trace, at);
  if (trace->count >= 2) return trace;
  uintptr_t *top = (uintptr_t *)at.sp, *frame = (uintptr_t *)at.fp;
  bool framed = at.fp - at.sp < 1 << 20 && at.fp % sizeof *frame == 0;  // else the register may hold anything
  if (!at.lr) trace_walk(trace, (bober_at){*top - 1, at.sp + sizeof *top, at.fp, 0});
  else if (!framed || frame[1] != at.lr) trace_walk(trace, (bober_at){at.lr - 1, at.sp, at.fp, 0});
  if (trace->count < 2 && framed) trace_walk(trace, (bober_at){frame[1] - 1, at.fp + 2 * sizeof *frame, frame[0], 0});
  return trace;
}

// Built on the first trap, then shared read-only by all isolates. Names and paths refer
// to the mapped image, which stays live with the index.
typedef struct { uintptr_t start; const char *name; } TraceSymbol;
typedef struct { uintptr_t pc; unsigned line, column, file, unit; } TraceRow;
typedef struct { TraceRow row; uintptr_t end; } TraceRange;
typedef struct { bober_data paths, strings; } TraceFiles;
static struct {
  bober_debug debug;
  TraceSymbol *symbols;
  TraceRange *ranges;
  TraceFiles *files;
  size_t names, rows, units;
} trace_index;
static pthread_once_t trace_once = PTHREAD_ONCE_INIT;

// Grow each array at powers of two. A trap can still report its message if memory is short.
static void *trace_append(void *array, size_t count, size_t size) {
  if (count & (count - 1)) return array;
  if (count > SIZE_MAX / 2 / size) return 0;
  return realloc(array, (count ? 2 * count : 1) * size);
}

static const char *trace_qualified(const char *world) {
  const char *p = world + 1;
  while (*p >= '0' && *p <= '9') p++;
  return *p == ':' && p > world + 1 ? p + 1 : 0;
}

static void trace_name(void *unused, uintptr_t start, const char *name) {
  if (!name) return;
  for (const char *world = name; (world = strchr(world, '^')); world++) {
    const char *local = trace_qualified(world);
    if (!local) continue;
    TraceSymbol *symbols = trace_append(trace_index.symbols, trace_index.names, sizeof *symbols);
    if (!symbols) return;
    trace_index.symbols = symbols;
    symbols[trace_index.names++] = (TraceSymbol){start, local};
    return;
  }
}

/// The name of a symbol trace_name found, as written. Generic arguments can themselves be qualified symbols: their module
/// paths and world IDs are omitted. Those of world 0, a standalone program's, have %40 for @ and %25 for % (linkable in
/// src/emit.bob).
static const char *trace_written(const char *name, char *out, size_t capacity) {
  if (!name || !strpbrk(name, "^%") || strlen(name) >= capacity) return name;
  bool escaped = name[-3] == '^' && name[-2] == '0';
  char *result = out, *arg = out;
  while (*name) {
    if (*name == '^') {
      const char *end = trace_qualified(name);
      if (end) {
        name = end;
        out = arg;
        continue;
      }
    }
    if (escaped && (!strncmp(name, "%40", 3) || !strncmp(name, "%25", 3))) {
      *out++ = name[1] == '4' ? '@' : '%';
      name += 3;
      continue;
    }
    *out++ = *name;
    if (*name == '[' || *name == ',' || *name == '(' || *name == ':') arg = out;
    name++;
  }
  *out = 0;
  return result;
}

static uint64_t trace_read(bober_data *data, size_t width) {
  uint64_t value = 0;
  if (width > data->size) {
    data->size = 0;
    return 0;
  }
  memcpy(&value, data->bytes, width);
  data->bytes += width;
  data->size -= width;
  return value;
}

static uint64_t trace_leb(bober_data *data, bool sign) {
  uint64_t value = 0;
  for (unsigned shift = 0; shift < 64 && data->size; shift += 7) {
    uint64_t part = trace_read(data, 1);
    value |= (part & 127) << shift;
    if (!(part & 128)) {
      if (sign && (part & 64) && shift < 57) value |= UINT64_MAX << (shift + 7);
      return value;
    }
  }
  data->size = 0;
  return 0;
}

enum { DW_LNCT_path = 1, DW_LNCT_directory_index = 2, DW_FORM_udata = 0x0f, DW_FORM_line_strp = 0x1f };
enum { DW_LNS_copy = 1, DW_LNS_advance_pc, DW_LNS_advance_line, DW_LNS_set_file, DW_LNS_set_column,
       DW_LNS_const_add_pc = 8, DW_LNS_fixed_advance_pc };
enum { DW_LNE_end_sequence = 1, DW_LNE_set_address };

static bool trace_path_format(bober_data *paths, unsigned fields) {
  return trace_read(paths, 1) == fields && trace_leb(paths, false) == DW_LNCT_path &&
         trace_leb(paths, false) == DW_FORM_line_strp;
}

static void trace_location(TraceFrame *frame, TraceRow row, bober_data paths, bober_data strings) {
  if (!trace_path_format(&paths, 1)) return;
  size_t count = trace_leb(&paths, false);
  if (count > paths.size / 4) return;
  bober_data dirs = bober_slice(paths, 0, 4 * count);
  paths = bober_slice(paths, dirs.size, paths.size - dirs.size);
  if (!trace_path_format(&paths, 2) || trace_leb(&paths, false) != DW_LNCT_directory_index ||
      trace_leb(&paths, false) != DW_FORM_udata || row.file >= trace_leb(&paths, false)) return;
  for (unsigned index = 0; index <= row.file && paths.size >= 5; index++) {
    unsigned file = trace_read(&paths, 4);
    size_t dir = trace_leb(&paths, false);
    if (index != row.file || dir >= count) continue;
    bober_data entry = bober_slice(dirs, 4 * dir, 4);
    const char *name = bober_text(strings, file);
    const char *path = bober_text(strings, trace_read(&entry, 4));
    if (!path || !name || !*name) return;
    frame->file = name;
    frame->dir = strcmp(path, ".") ? path : "";  // as src/backend/llvm.bob says of one relative
    frame->line = row.line;
    frame->column = row.column;
  }
}

static void trace_unit(bober_data unit) {
  if (trace_read(&unit, 2) != 5 || trace_read(&unit, 1) != 8 || trace_read(&unit, 1)) return;
  size_t length = trace_read(&unit, 4);
  if (length < 6 || length > unit.size) return;
  bober_data program = bober_slice(unit, length, unit.size - length);
  unsigned step = unit.bytes[0], range = unit.bytes[4], base = unit.bytes[5];
  int bias = (int8_t)unit.bytes[3];
  if (unit.bytes[1] != 1 || !range || base < 13 || length < 5 + base) return;
  bober_data paths = bober_slice(unit, 5 + base, length - 5 - base);
  bober_data format = paths;
  if (!trace_path_format(&format, 1)) return;
  unsigned index = trace_index.units;
  TraceFiles *files = trace_append(trace_index.files, index, sizeof *files);
  if (!files) return;
  trace_index.files = files;
  files[trace_index.units++] = (TraceFiles){paths, trace_index.debug.strings};
  TraceRow current = {.line = 1, .file = 1}, previous = {0};
  bool live = false;
  while (program.size) {
    unsigned op = trace_read(&program, 1);
    bool end = false;
    if (op >= base) {
      current.pc += step * ((op - base) / range);
      current.line += bias + (int)((op - base) % range);
    } else if (!op) {
      size_t size = trace_leb(&program, false);
      if (!size || size > program.size) return;
      bober_data extra = bober_slice(program, 0, size);
      program = bober_slice(program, size, program.size - size);
      unsigned extension = trace_read(&extra, 1);
      if (extension == DW_LNE_set_address && size == 9) {
        uintptr_t address = trace_read(&extra, 8);
        live = address != UINT64_MAX && address != 0;
        current.pc = trace_index.debug.slide + address;
      }
      if (extension != DW_LNE_end_sequence) continue;
      end = true;
    } else if (op != DW_LNS_copy) {
      switch (op) {
        case DW_LNS_advance_pc: current.pc += step * trace_leb(&program, false); break;
        case DW_LNS_advance_line: current.line += trace_leb(&program, true); break;
        case DW_LNS_set_file: current.file = trace_leb(&program, false); break;
        case DW_LNS_set_column: current.column = trace_leb(&program, false); break;
        case DW_LNS_const_add_pc: current.pc += step * ((255 - base) / range); break;
        case DW_LNS_fixed_advance_pc: current.pc += trace_read(&program, 2); break;
        default:
          for (unsigned arg = 0; arg < unit.bytes[5 + op]; arg++) trace_leb(&program, false);
      }
      continue;
    }
    if (live && previous.line && previous.pc < current.pc) {
      TraceRange *ranges = trace_append(trace_index.ranges, trace_index.rows, sizeof *ranges);
      if (!ranges) return;
      trace_index.ranges = ranges;
      previous.unit = index;
      ranges[trace_index.rows++] = (TraceRange){previous, current.pc};
    }
    if (end) current = (TraceRow){.line = 1, .file = 1}, previous = (TraceRow){0}, live = false;
    else previous = current;
  }
}

static int trace_by_pc(const void *a, const void *b) {
  uintptr_t x = ((const TraceRange *)a)->row.pc, y = ((const TraceRange *)b)->row.pc;
  return (x > y) - (x < y);
}

static int trace_by_start(const void *a, const void *b) {
  uintptr_t x = ((const TraceSymbol *)a)->start, y = ((const TraceSymbol *)b)->start;
  return (x > y) - (x < y);
}

static bober_data trace_file(void) {
  int fd = trace_image;
  size_t at = 0;
  if (fd < 0) fd = bober_os_debug_open(&at);
  if (fd < 0) return (bober_data){0};
  struct stat status;
  void *mapped = MAP_FAILED;
  if (!fstat(fd, &status) && status.st_size > (off_t)at)
    mapped = mmap(0, status.st_size - at, PROT_READ, MAP_PRIVATE, fd, at);
  if (fd != trace_image) close(fd);
  if (mapped == MAP_FAILED) return (bober_data){0};
  return (bober_data){mapped, status.st_size - at};
}

static void trace_load(void) {
  trace_index.debug = bober_os_debug(trace_file(), trace_name, NULL);
  bober_data lines = trace_index.debug.lines;
  while (lines.size >= 4) {
    size_t length = trace_read(&lines, 4);
    if (length > lines.size) break;
    if (length) trace_unit(bober_slice(lines, 0, length));
    lines = bober_slice(lines, length, lines.size - length);
  }
  if (trace_index.rows) qsort(trace_index.ranges, trace_index.rows, sizeof(TraceRange), trace_by_pc);
  if (trace_index.names) qsort(trace_index.symbols, trace_index.names, sizeof(TraceSymbol), trace_by_start);
}

static void trace_resolve(TraceFrame *frame) {
  size_t lo = 0, hi = trace_index.rows;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (trace_index.ranges[mid].row.pc <= frame->pc) lo = mid + 1;
    else hi = mid;
  }
  if (!lo) return;
  TraceRange range = trace_index.ranges[lo - 1];
  if (frame->pc >= range.end) return;
  TraceFiles files = trace_index.files[range.row.unit];
  trace_location(frame, range.row, files.paths, files.strings);
  if (trace_index.names && frame->start) {
    TraceSymbol key = {frame->start, 0};
    const TraceSymbol *symbol = bsearch(&key, trace_index.symbols, trace_index.names, sizeof key, trace_by_start);
    if (symbol) frame->name = symbol->name;
  }
}

// Only list PCs in this image, which debug->image identifies.
static void trace_addresses(Trace *trace, void *origin, char *message, size_t capacity) {
  const bober_debug *debug = &trace_index.debug;
  size_t used = strlen(message);
  int added = snprintf(message + used, capacity - used, "\n  image %s", debug->image);
  if (added < 0 || (size_t)added >= capacity - used) {
    message[used] = 0;
    return;
  }
  used += added;
  // A rethrow's original site may be gone from the physical stack.
  uintptr_t site = origin ? (uintptr_t)origin - 1 : 0;
  for (int i = origin ? -1 : 0; i < (int)trace->count; i++) {
    uintptr_t pc = i < 0 ? site : trace->frames[i].pc;
    if ((i >= 0 && pc == site) || pc - (uintptr_t)debug->text.bytes >= debug->text.size) continue;
    added = snprintf(message + used, capacity - used, "\n  at 0x%lx", (long)(pc - debug->base));
    if (added < 0 || (size_t)added >= capacity - used) {
      message[used] = 0;
      trace->truncated = true;
      break;
    }
    used += added;
  }
  if (trace->truncated && capacity - used >= 7) memcpy(message + used, "\n  ...", 7);
}

/// Resolve the original throw PC as well as the physical frames. A rethrow across an await or
/// isolate boundary may no longer have that PC on this stack.
static void format_trace(Trace *trace, void *origin, const char *what, char *message, size_t capacity) {
  snprintf(message, capacity, "trap: %s", what);
  if (!trace) return;
  pthread_once(&trace_once, trace_load);
  if (trace_index.debug.text.size) {
    trace_addresses(trace, origin, message, capacity);
    return;
  }
  if (origin) trace->frames[trace->count++].pc = (uintptr_t)origin - 1;
  for (unsigned i = 0; i < trace->count; i++) trace_resolve(&trace->frames[i]);
  const TraceFrame *site = origin ? &trace->frames[--trace->count] : 0;
  for (unsigned i = 0; (!site || !site->file) && i < trace->count; i++)
    if (trace->frames[i].file) site = &trace->frames[i];
  if (site && site->file)
    snprintf(message, capacity, "%s%s%s:%u:%u: trap: %s", site->dir, *site->dir ? "/" : "",
             site->file, site->line, site->column, what);
  size_t used = strlen(message), initial = used;
  for (unsigned index = 0; index < trace->count && used < capacity; index++) {
    const TraceFrame *frame = &trace->frames[index];
    if (!frame->file || (!frame->name && used == initial && site && frame->pc == site->pc)) continue;
    char buffer[1024];
    const char *name = trace_written(frame->name, buffer, sizeof buffer);
    int added = snprintf(message + used, capacity - used, "\n  at %s%s%s%s%s:%u:%u%s",
        name ? name : "", name ? " (" : "", frame->dir, *frame->dir ? "/" : "",
        frame->file, frame->line, frame->column, name ? ")" : "");
    if (added < 0 || (size_t)added >= capacity - used) {
      message[used] = 0;
      trace->truncated = true;
      break;
    }
    used += added;
  }
  if (trace->truncated && used > initial && capacity - used >= 7) memcpy(message + used, "\n  ...", 7);
}
