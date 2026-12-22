//! What of Mach-O the run time counts on, as elf.h says it of ELF.

#pragma once

/// Declares s and s_end, of type type[], the bounds of section s of segment __DATA.
#define BOBER_SECTION(type, s) BOBER_BOUNDS(type, s, "__DATA$" #s)
/// And of segment __TEXT, of constants.
#define BOBER_CONSTS(type, s) BOBER_BOUNDS(type, s, "__TEXT$" #s)
#define BOBER_BOUNDS(type, s, name)                                    \
  extern type s[] __asm("section$start$" name) __attribute__((weak)); \
  extern type s##_end[] __asm("section$end$" name) __attribute__((weak))

#define SYM(s) "_" #s
#define IMAGE 0  // whose stack maps' addresses are pointers
#define PROBES
#define PROBE(name, v)
