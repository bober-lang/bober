//! What of Mach-O the run time counts on, as elf.h says it of ELF.

#pragma once

/// Declares s and s_end, of type type[], the bounds of section s of segment __DATA.
#define BOBER_SECTION(type, s)                                              \
  extern type s[] __asm("section$start$__DATA$" #s) __attribute__((weak)); \
  extern type s##_end[] __asm("section$end$__DATA$" #s) __attribute__((weak))

#define SYM(s) "_" #s
#define IMAGE 0  // whose stack maps' addresses are pointers
#define PROBES
#define PROBE(name, v)
