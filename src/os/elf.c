//! bober_os_debug of ELF, a part of the file of each kernel whose programs are.

#include "os.h"
#include <elf.h>

const char *bober_os_debug_path(void) { return bober_os_exe(); }

bober_debug bober_os_debug(bober_data image, bober_symbol *found, void *to) {
  bober_debug debug = {0};
  const Elf64_Ehdr *header = (const Elf64_Ehdr *)image.bytes;
  if (image.size < sizeof *header || memcmp(header->e_ident, ELFMAG, SELFMAG) ||
      header->e_shentsize != sizeof(Elf64_Shdr) || header->e_shstrndx >= header->e_shnum) return debug;
  const Elf64_Shdr *sections = (const Elf64_Shdr *)bober_slice(image, header->e_shoff,
      header->e_shnum * sizeof *sections).bytes;
  if (!sections) return debug;
  debug.slide = (uintptr_t)bober_image;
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
