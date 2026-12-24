//! What of ELF the run time counts on, as Linux's and Android's programs are; macho.h says the same of Mach-O.

#pragma once
#include <stdint.h>

/// Declares s and s_end, of type type[], the bounds of section s, which the linker defines; weak, 0 for a program
/// without s. Between them may be entries of zeros, where a kept image has a hole, which who reads them skips.
#define BOBER_SECTION(type, s)                                 \
  extern type s[] __asm("__start_" #s) __attribute__((weak)); \
  extern type s##_end[] __asm("__stop_" #s) __attribute__((weak))

/// As BOBER_SECTION, of a section of constants.
#define BOBER_CONSTS BOBER_SECTION

/// What a C name starts with in its symbol.
#define SYM(s) #s

/// The image's first byte (Format.image, src/link), or 0 where lld links.
extern const char bober_image[] __attribute__((weak));

/// A USDT probe bober:name of an int64_t, which perf and bpftrace can attach to: a nop until they do. Its ELF note says
/// where the nop is and in which register the value. perf finds the nop's file offset by that of .stapsdt.base, so
/// this is kept in the code's segment: PROBES is it, once in a file that has probes. Each note is a section linked to
/// its nop's ("o"), so that a linker that drops the function drops the note; \+ counts the macro's uses.
#define PROBES                                                     \
  __asm__(".pushsection .stapsdt.base, \"axR\", \"progbits\"\n"    \
          "_.stapsdt.base: .space 1\n"                             \
          ".popsection\n"                                          \
          ".macro bober_probe name, value\n"                       \
          ".Lprobe\\+: nop\n"                                      \
          ".pushsection .note.stapsdt, \"o\", \"note\", .Lprobe\\+\n" \
          ".balign 4\n"                                            \
          ".4byte 992f - 991f, 994f - 993f, 3\n"                   \
          "991: .asciz \"stapsdt\"\n"                              \
          "992: .balign 4\n"                                       \
          "993: .8byte .Lprobe\\+, _.stapsdt.base, 0\n"            \
          ".asciz \"bober\", \"\\name\", \"-8@\\value\"\n"         \
          "994: .balign 4\n"                                       \
          ".popsection\n"                                          \
          ".endm");
#define PROBE(name, v) __asm__ volatile("bober_probe " #name ", %0" ::"r"((int64_t)(v)))
