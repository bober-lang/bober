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
  TraceFrame frames[64];
} Trace;

static _Unwind_Reason_Code trace_frame(struct _Unwind_Context *context, void *data) {
  Trace *trace = data;
  uintptr_t pc = _Unwind_GetIP(context);
  if (!pc) return _URC_END_OF_STACK;
  if (trace->count == sizeof trace->frames / sizeof *trace->frames) {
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

static void trace_name(void *to, uintptr_t start, const char *name) {
  Trace *trace = to;
  for (unsigned index = 0; index < trace->count; index++) {
    TraceFrame *frame = &trace->frames[index];
    if (frame->start != start) continue;
    const char *world = name ? strstr(name, ".bob^") : 0;
    const char *colon = world ? strchr(world, ':') : 0;
    if (colon) frame->name = colon + 1;
  }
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

typedef struct { uintptr_t pc; unsigned line, column, file; } TraceRow;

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
    if (!path || !name || strlen(name) < 4 || strcmp(name + strlen(name) - 4, ".bob")) return;
    frame->file = name;
    frame->dir = path;
    frame->line = row.line;
    frame->column = row.column;
  }
}

static void trace_unit(Trace *trace, bober_debug debug, bober_data unit) {
  if (trace_read(&unit, 2) != 5 || trace_read(&unit, 1) != 8 || trace_read(&unit, 1)) return;
  size_t length = trace_read(&unit, 4);
  if (length < 6 || length > unit.size) return;
  bober_data program = bober_slice(unit, length, unit.size - length);
  unsigned step = unit.bytes[0], range = unit.bytes[4], base = unit.bytes[5];
  int bias = (int8_t)unit.bytes[3];
  if (unit.bytes[1] != 1 || !range || base < 13 || length < 5 + base) return;
  bober_data paths = bober_slice(unit, 5 + base, length - 5 - base);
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
        current.pc = debug.slide + address;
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
      for (unsigned index = 0; index < trace->count; index++) {
        TraceFrame *frame = &trace->frames[index];
        if (frame->pc >= previous.pc && frame->pc < current.pc)
          trace_location(frame, previous, paths, debug.strings);
      }
    }
    if (end) current = (TraceRow){.line = 1, .file = 1}, previous = (TraceRow){0}, live = false;
    else previous = current;
  }
}

static void append_trace(Trace *trace, char *message, size_t capacity) {
  if (!trace) return;
  int fd = trace_image;
  if (fd < 0) {
    const char *path = bober_os_exe();
    if (path) fd = open(path, O_RDONLY | O_CLOEXEC);
  }
  if (fd < 0) return;
  struct stat status;
  void *mapped = MAP_FAILED;
  if (!fstat(fd, &status) && status.st_size > 0) mapped = mmap(0, status.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
  if (fd != trace_image) close(fd);
  if (mapped == MAP_FAILED) return;
  bober_debug debug = bober_os_debug((bober_data){mapped, status.st_size}, trace_name, trace);
  bober_data lines = debug.lines;
  while (lines.size >= 4) {
    size_t length = trace_read(&lines, 4);
    if (length > lines.size) break;
    if (length) trace_unit(trace, debug, bober_slice(lines, 0, length));
    lines = bober_slice(lines, length, lines.size - length);
  }
  size_t used = strlen(message), initial = used;
  for (unsigned index = 0; index < trace->count && used < capacity; index++) {
    const TraceFrame *frame = &trace->frames[index];
    if (!frame->file) continue;
    int added = snprintf(message + used, capacity - used, "\n  at %s%s%s%s%s:%u:%u%s",
        frame->name ? frame->name : "", frame->name ? " (" : "", frame->dir, *frame->dir ? "/" : "",
        frame->file, frame->line, frame->column, frame->name ? ")" : "");
    if (added < 0 || (size_t)added >= capacity - used) {
      message[used] = 0;
      trace->truncated = true;
      break;
    }
    used += added;
  }
  if (trace->truncated && used > initial && capacity - used >= 7) memcpy(message + used, "\n  ...", 7);
  munmap(mapped, status.st_size);
}
