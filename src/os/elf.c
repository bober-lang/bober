//! bober_os_debug of ELF, a part of the file of each kernel whose programs are.

#include "os.h"
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <stdio.h>
#include <unistd.h>

/// What the loader loaded this from: the name, the program's own being "", or what it was started as; where, less what
/// the file says; its first byte, its code and the build ID the linker gave it, if one did.
typedef struct Loaded { uintptr_t bias; const char *name; const uint8_t *start; bober_data text, id; } Loaded;

/// Sets id to the build ID, if among the notes.
static void build_id(bober_data notes, bober_data *id) {
  while (notes.size >= sizeof(ElfW(Nhdr))) {
    const ElfW(Nhdr) *n = (const ElfW(Nhdr) *)notes.bytes;
    size_t name = sizeof *n, desc = name + (((size_t)n->n_namesz + 3) & ~3), next = desc + (((size_t)n->n_descsz + 3) & ~3);
    if (desc + n->n_descsz > notes.size) return;
    if (n->n_type == NT_GNU_BUILD_ID && n->n_namesz == 4 && !memcmp(notes.bytes + name, "GNU", 4))
      *id = (bober_data){notes.bytes + desc, n->n_descsz};
    notes = bober_slice(notes, next, notes.size - next);
  }
}

static int loaded_here(struct dl_phdr_info *info, size_t size, void *to) {
  Loaded at = {info->dlpi_addr, info->dlpi_name};
  for (int i = 0; i < info->dlpi_phnum; i++) {
    const ElfW(Phdr) *p = &info->dlpi_phdr[i];
    bober_data data = {(const uint8_t *)info->dlpi_addr + p->p_vaddr, p->p_memsz};
    if (p->p_type != PT_LOAD) continue;
    if (!at.start) at.start = data.bytes;
    if ((uintptr_t)loaded_here - (uintptr_t)data.bytes < data.size) at.text = data;
  }
  if (!at.text.size) return 0;
  for (int i = 0; i < info->dlpi_phnum; i++) {  // of this one alone, as another's may not be loaded where it says
    const ElfW(Phdr) *p = &info->dlpi_phdr[i];
    if (p->p_type == PT_NOTE) build_id((bober_data){(const uint8_t *)info->dlpi_addr + p->p_vaddr, p->p_memsz}, &at.id);
  }
  *(Loaded *)to = at;
  return 1;
}

static const char *path_of(const Loaded *at) {
  return bober_library && at->name && *at->name ? at->name : bober_os_exe();
}

int bober_os_debug_open(size_t *at) {
  Loaded here = {0};
  dl_iterate_phdr(loaded_here, &here);
  const char *path = path_of(&here);
#ifdef __ANDROID__
  // An app's libraries stay in its package, as "base.apk!/lib/arm64-v8a/libapp.so" says, unless it asks for them to be
  // unpacked: aligned and not compressed, so mapped from there, and what is mapped says where that is.
  const char *in = strstr(path, "!/");
  if (in) {
    static char line[4096];  // as an app's stack for signals may be small, and this runs once
    snprintf(line, sizeof line, "%.*s", (int)(in - path), path);
    int fd = open(line, O_RDONLY | O_CLOEXEC);
    FILE *maps = fopen("/proc/self/maps", "re");
    while (maps && fgets(line, sizeof line, maps)) {
      unsigned long from, to, offset;
      if (sscanf(line, "%lx-%lx %*s %lx", &from, &to, &offset) != 3 || (uintptr_t)here.start - from >= to - from) continue;
      *at = offset + ((uintptr_t)here.start - from);
      break;
    }
    if (maps) fclose(maps);
    return fd;
  }
#endif
  return path ? open(path, O_RDONLY | O_CLOEXEC) : -1;
}

void bober_os_stay(void) {}  // it is linked so (src/target.bob)

bober_debug bober_os_debug(bober_data image, bober_symbol *found, void *to) {
  Loaded at = {0};
  dl_iterate_phdr(loaded_here, &at);
  bober_debug debug = {.slide = at.bias, .text = at.text, .base = at.bias};
  const char *path = path_of(&at);
  static char link[4096];
  ssize_t length = path ? readlink(path, link, sizeof link - 1) : -1;  // as /proc/self/exe is one
  if (length > 0) link[length] = 0, path = link;
  const char *name = path ? strrchr(path, '/') : 0;
  int n = snprintf(debug.image, sizeof debug.image, "%.48s%s", name ? name + 1 : path ? path : "", at.id.size ? " BuildId " : "");
  for (size_t i = 0; i < at.id.size && n + 2 < (int)sizeof debug.image; i++)
    n += snprintf(debug.image + n, sizeof debug.image - n, "%02x", at.id.bytes[i]);
  const Elf64_Ehdr *header = (const Elf64_Ehdr *)image.bytes;
  if (image.size < sizeof *header || memcmp(header->e_ident, ELFMAG, SELFMAG) ||
      header->e_shentsize != sizeof(Elf64_Shdr) || header->e_shstrndx >= header->e_shnum) return debug;
  const Elf64_Shdr *sections = (const Elf64_Shdr *)bober_slice(image, header->e_shoff,
      header->e_shnum * sizeof *sections).bytes;
  if (!sections) return debug;
  const Elf64_Shdr *names = &sections[header->e_shstrndx];
  bober_data titles = bober_slice(image, names->sh_offset, names->sh_size);
  for (unsigned index = 0; index < header->e_shnum; index++) {
    const Elf64_Shdr *section = &sections[index];
    bober_data data = bober_slice(image, section->sh_offset, section->sh_size);
    const char *name = bober_text(titles, section->sh_name);
    if (!name) continue;
    if (!strcmp(name, ".debug_line")) debug.lines = data;
    else if (!strcmp(name, ".debug_line_str")) debug.strings = data;
    else if (section->sh_type == SHT_SYMTAB && section->sh_link < header->e_shnum) {
      const Elf64_Shdr *table = &sections[section->sh_link];
      bober_data strings = bober_slice(image, table->sh_offset, table->sh_size);
      const Elf64_Sym *symbols = (const Elf64_Sym *)data.bytes;
      for (size_t sym = 0; sym < data.size / sizeof *symbols; sym++)
        if (ELF64_ST_TYPE(symbols[sym].st_info) == STT_FUNC && symbols[sym].st_shndx != SHN_UNDEF)
          found(to, symbols[sym].st_value + debug.slide, bober_text(strings, symbols[sym].st_name));
    }
  }
  if (debug.lines.size) debug.text = (bober_data){0};
  return debug;
}
