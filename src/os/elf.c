//! bober_os_debug of ELF, a part of the file of each kernel whose programs are.

#include "os.h"
#include <elf.h>
#include <link.h>

/// What the loader loaded this from.
typedef struct Loaded { uintptr_t bias; const char *name; } Loaded;

static int loaded_here(struct dl_phdr_info *info, size_t size, void *to) {
  for (int i = 0; i < info->dlpi_phnum; i++) {
    const ElfW(Phdr) *p = &info->dlpi_phdr[i];
    if (p->p_type != PT_LOAD || (uintptr_t)loaded_here - info->dlpi_addr - p->p_vaddr >= p->p_memsz) continue;
    *(Loaded *)to = (Loaded){info->dlpi_addr, info->dlpi_name};
    return 1;
  }
  return 0;
}

/// The program's own name is "", or what it was started as.
const char *bober_os_debug_path(void) {
  Loaded at = {0};
  dl_iterate_phdr(loaded_here, &at);
  return bober_library && at.name && *at.name ? at.name : bober_os_exe();
}

void bober_os_stay(void) {}  // it is linked so (src/target.bob)

bober_debug bober_os_debug(bober_data image, bober_symbol *found, void *to) {
  bober_debug debug = {0};
  const Elf64_Ehdr *header = (const Elf64_Ehdr *)image.bytes;
  if (image.size < sizeof *header || memcmp(header->e_ident, ELFMAG, SELFMAG) ||
      header->e_shentsize != sizeof(Elf64_Shdr) || header->e_shstrndx >= header->e_shnum) return debug;
  const Elf64_Shdr *sections = (const Elf64_Shdr *)bober_slice(image, header->e_shoff,
      header->e_shnum * sizeof *sections).bytes;
  if (!sections) return debug;
  Loaded at = {0};
  dl_iterate_phdr(loaded_here, &at);
  debug.slide = at.bias;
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
  return debug;
}
