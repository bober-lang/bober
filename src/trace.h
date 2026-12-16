#include <sys/mman.h>
#if defined(__APPLE__)
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#elif defined(__ELF__)
#include <elf.h>
extern const char bober_image[] __attribute__((weak));
#endif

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

typedef struct { const uint8_t *bytes; size_t size; } TraceData;
typedef struct { TraceData lines, strings; uintptr_t slide; } TraceDebug;

static TraceData trace_slice(TraceData data, size_t offset, size_t size) {
  if (offset > data.size || size > data.size - offset) return (TraceData){0};
  return (TraceData){data.bytes + offset, size};
}

static const char *trace_string(TraceData data, size_t offset) {
  if (offset >= data.size || !memchr(data.bytes + offset, 0, data.size - offset)) return 0;
  return (const char *)data.bytes + offset;
}

static void trace_name(Trace *trace, uintptr_t start, TraceData strings, size_t offset) {
  for (unsigned index = 0; index < trace->count; index++) {
    TraceFrame *frame = &trace->frames[index];
    if (frame->start != start) continue;
    const char *name = trace_string(strings, offset);
    const char *world = name ? strstr(name, ".bob^") : 0;
    const char *colon = world ? strchr(world, ':') : 0;
    if (colon) frame->name = colon + 1;
  }
}

#if defined(__ELF__)
static TraceDebug trace_debug(Trace *trace, TraceData image) {
  TraceDebug debug = {0};
  const Elf64_Ehdr *header = (const Elf64_Ehdr *)image.bytes;
  if (image.size < sizeof *header || memcmp(header->e_ident, ELFMAG, SELFMAG) ||
      header->e_shentsize != sizeof(Elf64_Shdr) || header->e_shstrndx >= header->e_shnum) return debug;
  const Elf64_Shdr *sections = (const Elf64_Shdr *)trace_slice(image, header->e_shoff,
      header->e_shnum * sizeof *sections).bytes;
  if (!sections) return debug;
  debug.slide = (uintptr_t)bober_image;
  const Elf64_Shdr *names = &sections[header->e_shstrndx];
  TraceData titles = trace_slice(image, names->sh_offset, names->sh_size);
  for (unsigned index = 0; index < header->e_shnum; index++) {
    const Elf64_Shdr *section = &sections[index];
    TraceData data = trace_slice(image, section->sh_offset, section->sh_size);
    const char *name = trace_string(titles, section->sh_name);
    if (!name) continue;
    if (!strcmp(name, ".debug_line")) debug.lines = data;
    else if (!strcmp(name, ".debug_line_str")) debug.strings = data;
    else if (section->sh_type == SHT_SYMTAB && section->sh_link < header->e_shnum) {
      const Elf64_Shdr *table = &sections[section->sh_link];
      TraceData strings = trace_slice(image, table->sh_offset, table->sh_size);
      const Elf64_Sym *symbols = (const Elf64_Sym *)data.bytes;
      for (size_t sym = 0; sym < data.size / sizeof *symbols; sym++)
        if (ELF64_ST_TYPE(symbols[sym].st_info) == STT_FUNC && symbols[sym].st_shndx != SHN_UNDEF)
          trace_name(trace, symbols[sym].st_value + debug.slide, strings, symbols[sym].st_name);
    }
  }
  return debug;
}
#elif defined(__APPLE__)
static TraceDebug trace_debug(Trace *trace, TraceData image) {
  TraceDebug debug = {0};
  const struct mach_header_64 *header = (const struct mach_header_64 *)image.bytes;
  Dl_info info;
  if (image.size < sizeof *header || header->magic != MH_MAGIC_64 || !dladdr((void *)trace_frame, &info)) return debug;
  debug.slide = (uintptr_t)info.dli_fbase;
  size_t offset = sizeof *header;
  for (unsigned index = 0; index < header->ncmds; index++) {
    const struct load_command *command = (const struct load_command *)trace_slice(image, offset, sizeof *command).bytes;
    if (!command || command->cmdsize < sizeof *command) break;
    TraceData data = trace_slice(image, offset, command->cmdsize);
    offset += command->cmdsize;
    if (command->cmd == LC_SEGMENT_64 && data.size >= sizeof(struct segment_command_64)) {
      const struct segment_command_64 *segment = (const struct segment_command_64 *)data.bytes;
      if (!strncmp(segment->segname, "__TEXT", 16)) debug.slide -= segment->vmaddr;
      const struct section_64 *sections = (const struct section_64 *)(segment + 1);
      if (segment->nsects > (data.size - sizeof *segment) / sizeof *sections) break;
      for (unsigned part = 0; part < segment->nsects; part++) {
        const struct section_64 *section = &sections[part];
        TraceData bytes = trace_slice(image, section->offset, section->size);
        if (!strncmp(section->sectname, "__debug_line", 16)) debug.lines = bytes;
        if (!strncmp(section->sectname, "__debug_line_str", 16)) debug.strings = bytes;
      }
    } else if (command->cmd == LC_SYMTAB && data.size >= sizeof(struct symtab_command)) {
      const struct symtab_command *table = (const struct symtab_command *)data.bytes;
      TraceData strings = trace_slice(image, table->stroff, table->strsize);
      const struct nlist_64 *symbols = (const struct nlist_64 *)trace_slice(image, table->symoff,
          table->nsyms * sizeof *symbols).bytes;
      if (symbols) for (unsigned sym = 0; sym < table->nsyms; sym++)
        trace_name(trace, symbols[sym].n_value + debug.slide, strings, symbols[sym].n_un.n_strx);
    }
  }
  return debug;
}
#else
static TraceDebug trace_debug(Trace *trace, TraceData image) { return (TraceDebug){0}; }
#endif

static uint64_t trace_read(TraceData *data, size_t width) {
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

static uint64_t trace_leb(TraceData *data, bool sign) {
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

static bool trace_path_format(TraceData *paths, unsigned fields) {
  return trace_read(paths, 1) == fields && trace_leb(paths, false) == DW_LNCT_path &&
         trace_leb(paths, false) == DW_FORM_line_strp;
}

static void trace_location(TraceFrame *frame, TraceRow row, TraceData paths, TraceData strings) {
  if (!trace_path_format(&paths, 1)) return;
  size_t count = trace_leb(&paths, false);
  if (count > paths.size / 4) return;
  TraceData dirs = trace_slice(paths, 0, 4 * count);
  paths = trace_slice(paths, dirs.size, paths.size - dirs.size);
  if (!trace_path_format(&paths, 2) || trace_leb(&paths, false) != DW_LNCT_directory_index ||
      trace_leb(&paths, false) != DW_FORM_udata || row.file >= trace_leb(&paths, false)) return;
  for (unsigned index = 0; index <= row.file && paths.size >= 5; index++) {
    unsigned file = trace_read(&paths, 4);
    size_t dir = trace_leb(&paths, false);
    if (index != row.file || dir >= count) continue;
    TraceData entry = trace_slice(dirs, 4 * dir, 4);
    const char *name = trace_string(strings, file);
    const char *path = trace_string(strings, trace_read(&entry, 4));
    if (!path || !name || strlen(name) < 4 || strcmp(name + strlen(name) - 4, ".bob")) return;
    frame->file = name;
    frame->dir = path;
    frame->line = row.line;
    frame->column = row.column;
  }
}

static void trace_unit(Trace *trace, TraceDebug debug, TraceData unit) {
  if (trace_read(&unit, 2) != 5 || trace_read(&unit, 1) != 8 || trace_read(&unit, 1)) return;
  size_t length = trace_read(&unit, 4);
  if (length < 6 || length > unit.size) return;
  TraceData program = trace_slice(unit, length, unit.size - length);
  unsigned step = unit.bytes[0], range = unit.bytes[4], base = unit.bytes[5];
  int bias = (int8_t)unit.bytes[3];
  if (unit.bytes[1] != 1 || !range || base < 13 || length < 5 + base) return;
  TraceData paths = trace_slice(unit, 5 + base, length - 5 - base);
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
      TraceData extra = trace_slice(program, 0, size);
      program = trace_slice(program, size, program.size - size);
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
#ifdef __APPLE__
    const char *path = _dyld_get_image_name(0);  // the program's, rooted by dyld as it started
    if (path) fd = open(path, O_RDONLY | O_CLOEXEC);
#else
    fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
#endif
  }
  if (fd < 0) return;
  struct stat status;
  void *mapped = MAP_FAILED;
  if (!fstat(fd, &status) && status.st_size > 0) mapped = mmap(0, status.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
  if (fd != trace_image) close(fd);
  if (mapped == MAP_FAILED) return;
  TraceDebug debug = trace_debug(trace, (TraceData){mapped, status.st_size});
  TraceData lines = debug.lines;
  while (lines.size >= 4) {
    size_t length = trace_read(&lines, 4);
    if (length > lines.size) break;
    if (length) trace_unit(trace, debug, trace_slice(lines, 0, length));
    lines = trace_slice(lines, length, lines.size - length);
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
