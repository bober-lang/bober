// LLD's ELF and Mach-O linkers as a C function, for bober code to link in its own process, lldb's command line and its
// server, and LLVM's C++ API that its C API lacks.
#pragma once

#include "llvm-c/Error.h"
#include "llvm-c/TargetMachine.h"

#ifdef __cplusplus
extern "C" {
#endif

/// Links as the linker args[0] names, ld.lld or ld64.lld, does with the n arguments args; its errors go to stderr.
/// Returns the exit status that linker would.
int bober_lld(int n, const char **args);

/// Runs lldb's command line, as its main does with the n arguments args, args[0] its name; returns its exit status.
int bober_lldb(int n, const char **args);

/// Runs lldb-server, as its main does with the n arguments args, args[1] its mode, as gdbserver, which lldb runs on Linux;
/// returns its exit status. On macOS lldb runs Apple's debugserver instead, and this returns 1.
int bober_lldb_server(int n, const char **args);

/// Runs lldb-dap, as its main does with the n arguments args, args[0] its name: the Debug Adapter Protocol served on
/// stdin and stdout, by default; returns its exit status.
int bober_lldb_dap(int n, const char **args);

/// The target machine of t for triple and cpu as LLVMCreateTargetMachine makes it, of position-independent code at
/// level, but whose DWARF in Mach-O has relocations between its sections, as in ELF, that bober's linker links:
/// without, each object's is a unit of its own, as dsymutil takes it.
LLVMTargetMachineRef bober_target_machine(LLVMTargetRef t, const char *triple, const char *cpu,
	LLVMCodeGenOptLevel level);

/// Has tm, which compiled m, name nothing of m's context any more, so that both may go and tm compile another module.
void bober_unbind(LLVMTargetMachineRef tm, LLVMModuleRef m);

/// Gives each invoke of m a normal and an unwind block of its own, without phis, as rewrite-statepoints-for-gc does, but
/// before anything is put at the end of the blocks a phi's values come from: that is then after the call, not before.
void bober_edges(LLVMModuleRef m);

/// Has each call of the functions of m of LLVM's statepoint-example GC record where the refs live across it are, and
/// reload them after it (rewrite-statepoints-for-gc, on m as sroa leaves it): only starts of objects, a ref into one
/// made anew past the call of the object's and its offset. Each variable's debug location follows its ref past the
/// calls, up to where the collector no longer traces it; and the stack maps are written in section bober_maps, as
/// src/gc.c reads them.
LLVMErrorRef bober_statepoints(LLVMModuleRef m, LLVMTargetMachineRef tm);

/// Whether LLVM has reported an error in c, as of inline assembly that no register fits: it goes on to emit code
/// without what is wrong, and the C API tells only of an error of the file's.
int bober_failed(LLVMContextRef c);

/// A module, in m's context, of the n globals defs of m, each defined as there, of each other global of m they use a
/// declaration, and of llvm.compiler.used those of defs it lists.
LLVMModuleRef bober_part(LLVMModuleRef m, LLVMValueRef *defs, size_t n);

/// The compile unit of di's module, of the file and the n bytes of producer, in Bober, DW_LANG 0xb0b0 of the vendors'
/// range, which LLVM's C API takes no value outside its list of.
LLVMMetadataRef bober_compile_unit(LLVMDIBuilderRef di, LLVMMetadataRef file, const char *producer, size_t n);

/// A reference to to, of a pointer's 64 bits, which the C API leaves 0: LLVM then sizes a variable of it by to, and as no
/// store of a ref covers that, SROA leaves the variable no location.
LLVMMetadataRef bober_reference(LLVMDIBuilderRef di, LLVMMetadataRef to);

/// A record and a typedef with the type key used in Bober symbols, independent of the displayed name.
LLVMMetadataRef bober_record(LLVMDIBuilderRef di, LLVMMetadataRef file, const char *name, size_t n, uint64_t bits,
	LLVMMetadataRef *members, size_t count, const char *id, size_t len, const char *key, size_t size);
LLVMMetadataRef bober_alias(LLVMDIBuilderRef di, LLVMMetadataRef file, const char *name, size_t n,
	LLVMMetadataRef type, const char *key, size_t size);

/// DW_TAG_variant_part of a Bober union, with discriminant and payload offsets in bytes.
LLVMMetadataRef bober_variants(LLVMDIBuilderRef di, LLVMMetadataRef file, LLVMMetadataRef tag, unsigned at,
	LLVMMetadataRef *types, int64_t *values, int32_t *offsets, size_t count);

#ifdef __cplusplus
}
#endif
