// The AArch64 half of compiler.hpp: symbol addresses through ADRP pairs, and the ELF object.
#ifdef __aarch64__
#include "compiler.hpp"
#include "encode_template_arm64.hpp"
#include "tpde/ELF.hpp"
#include "tpde/arm64/CompilerA64.hpp"

namespace bober {

struct ConfigA64 : tpde::a64::PlatformConfig {
	static constexpr bool DEFAULT_VAR_REF_HANDLING = false;
};

struct A64 : tpde::a64::CompilerA64<Adaptor, A64, bober::Base, ConfigA64>,
	tpde_encodegen::EncodeCompiler<Adaptor, A64, bober::Base, ConfigA64> {
	using Arch = tpde::a64::CompilerA64<Adaptor, A64, bober::Base, ConfigA64>;

	explicit A64(Adaptor *a) : Arch(a) {}

	/// As x64.cpp's.
	void prologue_begin(tpde::CCAssigner *cc) {
		Arch::prologue_begin(cc);
		if (this->adaptor->m->collected) {
			this->register_file.allocatable &= ~cc->get_ccinfo().callee_saved_regs;
		}
	}

	/// Stores null at off from the frame pointer.
	void null(u32 off) {
		if (!ASMIF(STRxu, DA_ZR, DA_GP(29), off)) {
			materialize_constant(off, ConfigA64::GP_BANK, 8, permanent_scratch_reg);
			ASM(ADDx, permanent_scratch_reg, permanent_scratch_reg, DA_GP(29));
			ASM(STRxu, DA_ZR, permanent_scratch_reg, 0);
		}
	}

	void finish_func(u32 func_idx) {
		u32 start = func_start_off;
		Arch::finish_func(func_idx);
		this->lineTable(func_idx, start);
		this->stackmap(func_idx, start);
	}

	/// As CompilerA64's; a call that passed arguments on the stack is followed by an add to the stack pointer.
	void generate_call(std::variant<SymRef, ValuePart> &&target, std::span<CallArg> args, ValueRef *result,
		bool = false) {
		tpde::a64::CCAssignerAAPCS a;
		CallBuilder cb{*this, a};
		for (auto &arg : args) {
			cb.add_arg(std::move(arg));
		}
		cb.call(std::move(target));
		this->returned = text_writer.offset() - (a.get_stack_size() ? 4 : 0);
		if (result) {
			cb.add_ret(*result);
		}
	}

	void reset() {
		Arch::reset();
		EncodeCompiler::reset();
	}

	/// A symbol defined here is reached relative to the code, others through the GOT, as in x64.cpp.
	void load_address_of_var_reference(AsmReg dst, tpde::AssignmentPartRef ap) {
		auto [sym, off, local] = address(ap.variable_ref_data());
		text_writer.ensure_space(8);
		if (local) {
			reloc_text(sym, tpde::elf::R_AARCH64_ADR_PREL_PG_HI21, text_writer.offset(), off);
			ASMNC(ADRP, dst, 0, 0);
			reloc_text(sym, tpde::elf::R_AARCH64_ADD_ABS_LO12_NC, text_writer.offset(), off);
			ASMNC(ADDxi, dst, dst, 0);
			return;
		}
		reloc_text(sym, tpde::elf::R_AARCH64_ADR_GOT_PAGE, text_writer.offset());
		ASMNC(ADRP, dst, 0, 0);
		reloc_text(sym, tpde::elf::R_AARCH64_LD64_GOT_LO12_NC, text_writer.offset());
		ASMNC(LDRxu, dst, dst, 0);
		if (off && !ASMIF(ADDxi, dst, dst, off)) {
			materialize_constant(off, ConfigA64::GP_BANK, 8, permanent_scratch_reg);
			ASM(ADDx, dst, dst, permanent_scratch_reg);
		}
	}

	static constexpr AsmReg FP = AsmReg::R29;
	static constexpr bool COMPARES = true;

	void condBr(u32 cond, u32 yes, u32 no) {
		if (deferred(cond)) {
			return generate_cond_branch(compare(cond), yes, no);
		}
		ValueRef c = val_ref(cond);
		generate_cond_branch(Jump(Jump::Tbnz, c.part(0).load_to_reg(), u8(0)), yes, no);
	}

	/// Compares the operands of the deferred compare c into the flags; the condition c is true on.
	Jump compare(u32 c) {
		static constexpr Jump::Kind kinds[] = {Jump::Jeq, Jump::Jne, Jump::Jhi, Jump::Jhs, Jump::Jlo, Jump::Jls,
			Jump::Jgt, Jump::Jge, Jump::Jlt, Jump::Jle};
		const Value &v = m().vals[c];
		std::span<u32> ops = m().ops(c);
		u64 n = bits(ops[0]);
		ValueRef a = val_ref(ops[0]), b = val_ref(ops[1]);
		ValuePartRef pa = widened(a.part(0), n, v.sub >= TpdeIntSGT), pb = widened(b.part(0), n, v.sub >= TpdeIntSGT);
		Jump j = kinds[v.sub];
		if (pa.is_const() && !pb.is_const()) {
			std::swap(pa, pb), j = swap_jump(j);
		}
		AsmReg ra = pa.cur_reg_or_load();
		if (!pb.is_const() || !(n > 32 ? ASMIF(CMPxi, ra, pb.const_data()[0]) : ASMIF(CMPwi, ra, pb.const_data()[0]))) {
			AsmReg rb = pb.cur_reg_or_load();
			n > 32 ? ASM(CMPx, ra, rb) : ASM(CMPw, ra, rb);
		}
		return j;
	}

	/// Stores the zero register at e, if size bytes can be stored there in one instruction.
	bool storeZero(Expr &&e, u32 size) {
		if (e.has_index() || e.disp < 0 || e.disp % size || e.disp / size >= 4096) {
			return false;
		}
		AsmReg b = e.base_reg();
		size == 8 ? ASM(STRxu, DA_ZR, b, e.disp) : size == 4 ? ASM(STRwu, DA_ZR, b, e.disp)
			: size == 2 ? ASM(STRHu, DA_ZR, b, e.disp) : ASM(STRBu, DA_ZR, b, e.disp);
		return true;
	}

	/// Starts the va_list at ap as the AAPCS64 lays it out: the stack arguments, whose address the prologue saved
	/// after the register save area it fills, the ends of that area's general and float registers, and the negative
	/// offsets from those of the next arguments in them.
	void vaStart(u32 ap) {
		ValueRef list = val_ref(ap);
		ValuePartRef part = list.part(0);
		AsmReg p = part.load_to_reg(), r = permanent_scratch_reg;
		ASM(LDRxu, r, DA_GP(29), reg_save_frame_off + 192);
		ASM(STRxu, r, p, 0);
		ASM(ADDxi, r, DA_GP(29), reg_save_frame_off + 64);
		ASM(STRxu, r, p, 8);
		ASM(ADDxi, r, DA_GP(29), reg_save_frame_off + 192);
		ASM(STRxu, r, p, 16);
		u32 gr = -8 * (8 - scalar_arg_count), vr = -16 * (8 - vec_arg_count);
		materialize_constant(u64(vr) << 32 | gr, ConfigA64::GP_BANK, 8, r);
		ASM(STRxu, r, p, 24);
	}

	/// The frame pointer, which needs the function to have a frame.
	void frameAddress(u32 i) {
		this->stack.frame_used = true;
		ValuePartRef fp{this, ConfigA64::GP_BANK};
		ASM(MOVx, fp.alloc_reg(), DA_GP(29));
		this->result_ref(i).part(0).set_value(std::move(fp));
	}
};

bool compile(Module &m, std::vector<std::vector<u8>> &out) {
	Adaptor a(&m);
	A64 c(&a);
	return compileUnits(c, out);
}

} // namespace bober
#endif
