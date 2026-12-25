// TPDE over the module of ir.hpp: the adaptor through which TPDE walks it, and the instruction selection common to
// the architectures, which leans on the snippet encoders TPDE generates from tpde-llvm's encode_template.c. An
// architecture adds the few things only it can say: addresses of symbols, the conditional branch, the calling
// convention and the frame.
#pragma once
#include <algorithm>
#include <bit>
#include <optional>
#include <ranges>
#include <span>
#include <unordered_map>
#include <unordered_set>

#include "ir.hpp"
#include "tpde.h"
#include "tpde/AssemblerElf.hpp"
#include "tpde/CompilerBase.hpp"

namespace tpde::elf {

/// What was assembled as the linker reads it (src/link/keep.bob, objectOf), in the kinds of src/link/object.bob: its
/// loaded sections, each its name, kind, alignment, size and but a Zero one's bytes; their fixups, each where, of what
/// kind, of which symbol and its addend; its symbols, each its name, binding, section, -1 for none, value and size.
/// Numbers are LEB128, strings their length and bytes.
struct Record {
	std::vector<u8> out;

	void uleb(u64 v) {
		do {
			out.push_back(u8(v & 0x7f) | (v >> 7 ? 0x80 : 0));
			v >>= 7;
		} while (v);
	}

	void sleb(i64 v) {
		for (bool more = true; more;) {
			u8 b = v & 0x7f;
			v >>= 7;
			more = !(v == 0 && !(b & 0x40) || v == -1 && (b & 0x40));
			out.push_back(b | (more ? 0x80 : 0));
		}
	}

	void str(std::string_view s) {
		uleb(s.size());
		out.insert(out.end(), s.begin(), s.end());
	}

	/// The kind of fixup of a relocation of arm64 or x86-64, whose types differ; 255 for none, -1 if the linker knows
	/// none.
	static int kind(u32 type) {
		switch (type) {
		case R_AARCH64_NONE: return 255;
		case R_AARCH64_ABS64: case R_X86_64_64: return 0;
		case R_AARCH64_ABS32: case R_X86_64_32: return 9;
		case R_AARCH64_PREL32: case R_X86_64_PC32: return 1;
		case R_AARCH64_PREL64: case R_X86_64_PC64: return 2;
		case R_AARCH64_CALL26: case R_AARCH64_JUMP26: case R_X86_64_PLT32: return 3;
		case R_AARCH64_ADR_PREL_PG_HI21: return 4;
		case R_AARCH64_ADD_ABS_LO12_NC: case R_AARCH64_LDST8_ABS_LO12_NC: case R_AARCH64_LDST16_ABS_LO12_NC:
		case R_AARCH64_LDST32_ABS_LO12_NC: case R_AARCH64_LDST64_ABS_LO12_NC: case R_AARCH64_LDST128_ABS_LO12_NC:
			return 5;
		case R_AARCH64_ADR_GOT_PAGE: return 6;
		case R_AARCH64_LD64_GOT_LO12_NC: return 7;
		case R_X86_64_GOTPCREL: case R_X86_64_GOTPCRELX: case R_X86_64_REX_GOTPCRELX: return 8;
		default: return -1;
		}
	}

	/// The record of what as holds, empty if a relocation is of no kind.
	static std::vector<u8> of(AssemblerElf &as) {
		Record r;
		std::vector<i32> index(as.sections.size(), -1);
		i32 n = 0;
		for (size_t i = 0; i < as.sections.size(); i++) {
			index[i] = as.sections[i] && ((as.sections[i]->flags & SHF_ALLOC) ||
				std::string_view(as.sec_name(SecRef(i))).starts_with(".debug_")) ? n++ : -1;
		}
		r.uleb(n);
		for (size_t i = 0; i < as.sections.size(); i++) {
			if (index[i] >= 0) {
				const DataSection &s = *as.sections[i];
				std::string_view name = as.sec_name(SecRef(i));
				bool zero = s.type == SHT_NOBITS;
				r.str(name);
				r.out.push_back(!(s.flags & SHF_ALLOC) ? 9 : s.flags & SHF_TLS ? 6 : zero ? 3 : s.type == SHT_INIT_ARRAY ? 5 : name == ".eh_frame" ? 4
					: s.flags & SHF_EXECINSTR ? 0 : s.flags & SHF_WRITE ? 2 : 1);
				r.uleb(std::max<u32>(s.align, 1));
				r.uleb(s.size());
				r.out.insert(r.out.end(), s.data.begin(), zero ? s.data.begin() : s.data.end());
			}
		}
		u32 globals = as.global_symbols.size(), all = globals + as.local_symbols.size();
		for (size_t i = 0; i < as.sections.size(); i++) {
			if (index[i] >= 0) {
				auto relocs = as.get_relocs(SecRef(i));
				r.uleb(std::ranges::count_if(relocs, [](const Relocation &x) { return kind(x.type) != 255; }));
				for (const Relocation &x : relocs) {
					int k = kind(x.type);
					if (k < 0) {
						return {};
					} else if (k != 255) {
						r.uleb(x.offset);
						r.out.push_back(k == 0 && !(as.sections[i]->flags & SHF_ALLOC) ? 12 : k);
						r.uleb(AssemblerElf::sym_idx(x.symbol) + (AssemblerElf::sym_is_local(x.symbol) ? globals : 0));
						r.sleb(x.addend);
					}
				}
			}
		}
		r.uleb(all);
		for (u32 i = 0; i < all; i++) {
			const Elf64_Sym &s = i < globals ? as.global_symbols[i] : as.local_symbols[i - globals];
			u32 bind = s.st_info >> 4;
			i32 sec = s.st_shndx == SHN_UNDEF || s.st_shndx >= SHN_LORESERVE ? -1 : index[s.st_shndx];
			r.str((s.st_info & 15) == STT_SECTION ? "" : as.strtab.data() + s.st_name);
			r.out.push_back(bind == STB_LOCAL || sec < 0 && s.st_shndx != SHN_UNDEF ? 0 : bind == STB_WEAK ? 2 : 1);
			r.sleb(sec);
			r.uleb(s.st_value);
			r.uleb(s.st_size);
		}
		return std::move(r.out);
	}
};

} // namespace tpde::elf


namespace bober {

using tpde::SymRef;

struct Adaptor {
	Module *m;
	u32 cur = 0;
	/// The functions and globals each unit's object holds, in the order made, and the unit being compiled.
	std::vector<std::vector<u32>> held;
	u32 unit = 0;
	std::vector<u32> fns, allocas;
	/// If collected, the current function's parameters, instructions and allocas that hold refs, each with the block it
	/// is defined in, the entry for the parameters and allocas.
	std::vector<std::pair<u32, u32>> refs;
	/// Whether the current function calls, so that refs may need to be found in its frame.
	bool calls = false;
	/// Whether the current function has invokes or stack allocations, which need the frame pointer.
	bool dynamic = false;

	using IRValueRef = u32;
	using IRInstRef = u32;
	using IRBlockRef = u32;
	using IRFuncRef = u32;
	static constexpr u32 INVALID_VALUE_REF = 0, INVALID_BLOCK_REF = 0, INVALID_FUNC_REF = 0;
	static constexpr bool TPDE_PROVIDES_HIGHEST_VAL_IDX = true;
	static constexpr bool TPDE_LIVENESS_VISIT_ARGS = true;

	/// Fails if two units define a global of one name, as each unit checks only its own.
	explicit Adaptor(Module *m) : m(m), held(m->names.size()) {
		std::unordered_set<std::string_view> globals;
		for (const Sym &s : m->syms) {
			if (m->held(s.val)) {
				held[s.unit].push_back(s.val);
				if (!s.local && !s.weak && m->defined(s.val) && !globals.insert(s.name).second) {
					m->fail("the symbol " + s.name + " is defined twice");
				}
			}
		}
	}
	/// Has TPDE compile unit u next.
	void select(u32 u) {
		unit = u;
		fns.clear();
		for (u32 v : held[u]) {
			if (m->vals[v].op == Op::Function) {
				fns.push_back(v);
			}
		}
	}
	Sym &sym() const { return m->sym(cur); }

	u32 func_count() const { return fns.size(); }
	const std::vector<u32> &funcs() const { return fns; }
	const std::vector<u32> &funcs_to_compile() const { return fns; }
	std::string_view func_link_name(u32 f) const { return m->sym(f).name; }
	bool func_extern(u32 f) const { return !m->defined(f); }
	bool func_only_local(u32 f) const { return m->sym(f).local; }
	bool func_has_weak_linkage(u32 f) const { return m->sym(f).weak; }

	bool cur_needs_unwind_info() const { return true; }
	bool cur_is_vararg() const { return m->types[sym().type].n == 1; }
	/// Addresses come after the function's own values.
	u32 cur_highest_val_idx() const { return sym().nlocal + m->addrs.size(); }
	/// The parameters follow their function's value.
	auto cur_args() const { return std::views::iota(cur + 1, cur + m->types[sym().type].elems.n); }
	bool cur_arg_is_byval(u32 i) const { return m->attr(cur, i + 1, AttrKind::ByVal); }
	u32 cur_arg_byval_size(u32 i) const { return m->types[m->attr(cur, i + 1, AttrKind::ByVal)->type].size; }
	u32 cur_arg_byval_align(u32 i) const { return m->types[m->attr(cur, i + 1, AttrKind::ByVal)->type].align; }
	bool cur_arg_is_sret(u32 i) const { return m->attr(cur, i + 1, AttrKind::SRet); }
	/// Every alloca, wherever it stands, is a slot of the frame.
	const std::vector<u32> &cur_static_allocas() const { return allocas; }
	/// Also TPDE's way of keeping the stack pointer right in landing pads, as tpde-llvm does.
	bool cur_has_dynamic_alloca() const { return dynamic; }
	u32 cur_entry_block() const { return m->blocksOf(sym())[0]; }
	std::span<const u32> cur_blocks() const { return m->blocksOf(sym()); }

	/// A view, as TPDE copies it and keeps iterators into the copy.
	std::span<const u32> block_succs(u32 b) const { return m->succs(b); }
	std::span<const u32> block_insts(u32 b) const { return m->insts(b); }
	std::ranges::empty_view<u32> block_phis(u32) const { return {}; }
	u32 block_info(u32 b) const { return m->blocks[b].info; }
	void block_set_info(u32 b, u32 info) { m->blocks[b].info = info; }
	u32 block_info2(u32 b) const { return m->blocks[b].info2; }
	void block_set_info2(u32 b, u32 info) { m->blocks[b].info2 = info; }
	u32 block_fmt_ref(u32 b) const { return b; }

	tpde::ValLocalIdx val_local_idx(u32 v) const { return tpde::ValLocalIdx(m->vals[v].local); }
	bool val_ignore_in_liveness_analysis(u32 v) const { return m->isConst(v); }
	bool val_is_phi(u32) const { return false; }
	struct NoPhi {
		u32 incoming_count() const { return 0; }
		u32 incoming_val_for_slot(u32) const { return 0; }
		u32 incoming_block_for_slot(u32) const { return 0; }
		u32 incoming_val_for_block(u32) const { return 0; }
	};
	NoPhi val_as_phi(u32) const { return {}; }
	u32 val_alloca_size(u32 v) const { return m->types[m->vals[v].imm].size; }
	u32 val_alloca_align(u32 v) const { return 1u << m->vals[v].sub; }
	u32 value_fmt_ref(u32 v) const { return v; }

	std::span<u32> inst_operands(u32 i) const { return m->ops(i); }
	auto inst_results(u32 i) const {
		return std::views::single(i) | std::views::drop(m->types[m->vals[i].type].count == 0);
	}
	bool inst_fused(u32) const { return false; }
	u32 inst_fmt_ref(u32 i) const { return i; }

	void start_compile() {}
	void end_compile() {}
	bool switch_func(u32 f) {
		cur = f;
		allocas.clear();
		refs.clear();
		dynamic = calls = false;
		auto holdsRef = [&](u32 t) { return m->types[t].ref; };
		for (u32 a : cur_args()) {
			if (m->collected && holdsRef(m->vals[a].type)) {
				refs.push_back({a, cur_entry_block()});
			}
		}
		for (u32 b : m->blocksOf(sym())) {
			for (u32 i : m->insts(b)) {
				const Value &v = m->vals[i];
				if (v.op == Op::Alloca) {
					allocas.push_back(i);
				}
				if (m->collected && holdsRef(v.op == Op::Alloca ? v.imm : v.type)) {
					refs.push_back({i, v.op == Op::Alloca ? cur_entry_block() : b});
				}
				dynamic |= v.op == Op::Invoke || v.op == Op::StackAlloc;
				calls |= v.op == Op::Call || v.op == Op::Invoke;
			}
		}
		return true;
	}
	void reset() {}
};

template <typename A, typename Derived, typename Config>
struct Base : tpde::CompilerBase<Adaptor, Derived, Config> {
	using B = tpde::CompilerBase<Adaptor, Derived, Config>;
	using typename B::AsmReg;
	using typename B::CallArg;
	using typename B::GenericValuePart;
	using typename B::InstRange;
	using typename B::ValuePart;
	using typename B::ValuePartRef;
	using typename B::ValueRef;
	using Expr = typename GenericValuePart::Expr;
	using Encode1 = bool (Derived::*)(GenericValuePart &&, ValuePart &&);
	using Encode2 = bool (Derived::*)(GenericValuePart &&, GenericValuePart &&, ValuePart &&);

	struct ValRefSpecial {
		uint8_t mode = 4;
		u32 val;
	};

	/// Symbols of Module::syms, and of the library functions and typeinfo addresses used.
	std::vector<SymRef> syms;
	/// The indices of those of syms the unit set, which reset forgets.
	std::vector<u32> touched;
	std::unordered_map<std::string, SymRef> libs;
	std::unordered_map<u32, SymRef> typeinfos;
	std::unordered_map<std::string, tpde::SecRef> sections;
	/// The calls of the function being compiled that refs live across: where each returns to, and the offsets from
	/// the frame pointer where those refs are.
	struct Site {
		tpde::Label ret;
		u32 start, count;
	};
	std::vector<Site> sites;
	std::vector<i32> siteOffs;
	/// Where the last call made returns to, which the code restoring the stack pointer after it may follow.
	u32 returned = 0;
	std::vector<std::pair<tpde::Label, Location>> lines;
	/// By index in TPDE's layout, each block's immediate dominator, and the blocks dominating the last call's, marked
	/// with mark.
	std::vector<u32> idom, marks;
	/// By index in TPDE's layout, each block's predecessors.
	std::vector<std::vector<u32>> preds;
	u32 mark = 0;
	/// Those of the adaptor's refs defined so far, the parameters and allocas from the start, that live has not found
	/// freed: what it looks through, not all the function's at each of its calls.
	std::vector<std::pair<u32, u32>> open;
	/// By local index, each slot's bit, else ~0u, and each call's offset into alive of the bits of the slots live across
	/// it, as liveSlots finds them.
	std::vector<u32> slots, aliveAt;
	std::vector<u64> alive;
	/// The allocas holding refs that a stack map may report before they are stored: those whose address is taken, which
	/// each call's reports, and those live into the entry block.
	std::vector<u32> nulls;

	explicit Base(Adaptor *a) : B(a), syms(a->m->syms.size()) {}

	/// Forgets the symbols of the unit compiled, for the next.
	void reset() {
		B::reset();
		for (u32 i : touched) {
			syms[i] = SymRef();
		}
		touched.clear();
		libs.clear();
		typeinfos.clear();
		sections.clear();
	}

	Derived *derived() { return static_cast<Derived *>(this); }
	Module &m() { return *this->adaptor->m; }
	const Type &type(u32 v) { return m().types[m().vals[v].type]; }
	u64 bits(u32 v) { return type(v).kind == Type::Int ? type(v).n : 64; }
	bool fails(const std::string &what) { return m().fail(what + " is not supported by TPDE"), false; }

	bool cur_func_may_emit_calls() const { return true; }
	SymRef cur_personality_func() {
		u32 p = this->adaptor->sym().personality;
		return p ? sym(p) : SymRef();
	}
	bool try_force_fixed_assignment(u32) const { return false; }
	/// Nulls the refs in the slots a stack map may report before they are stored, as liveSlots finds them.
	void setup_var_ref_assignments() {
		for (u32 a : nulls) {
			tpde::ValueAssignment *va = this->val_assignment(this->val_idx(a));
			for (const Part &p : m().parts(m().types[m().vals[a].imm])) {
				if (p.ref && va && va->stack_variable) {
					derived()->null(va->frame_off + p.off);
				}
			}
		}
	}
	void define_func_idx(u32 f, u32 idx) { slot(f) = this->func_syms[idx]; }
	/// The entry of v in syms, noted as touched if not yet set, as the caller sets it.
	SymRef &slot(u32 v) {
		u32 i = m().vals[v].imm;
		if (!syms[i].valid()) {
			touched.push_back(i);
		}
		return syms[i];
	}

	struct Parts {
		std::span<const Part> parts;
		u32 count() const { return parts.size(); }
		u32 size_bytes(u32 i) const { return parts[i].size; }
		tpde::RegBank reg_bank(u32 i) const { return parts[i].fp ? Config::FP_BANK : Config::GP_BANK; }
	};
	std::span<const Part> parts(u32 v) { return m().parts(type(v)); }
	Parts val_parts(u32 v) { return {parts(v)}; }

	std::optional<ValRefSpecial> val_ref_special(u32 v) {
		return m().isConst(v) ? std::optional(ValRefSpecial{.val = v}) : std::nullopt;
	}
	/// The constant scalar at part of a constant; an address is a variable TPDE recomputes where it is used.
	ValuePart val_part_ref_special(ValRefSpecial &s, u32 part) {
		u32 v = s.val;
		while (m().vals[v].op == Op::Agg) {
			for (u32 e : m().ops(v)) {
				if (part < type(e).count) {
					v = e;
					break;
				}
				part -= type(e).count;
			}
		}
		const Value &c = m().vals[v];
		Part p = parts(v)[part];
		tpde::RegBank bank = p.fp ? Config::FP_BANK : Config::GP_BANK;
		if (c.op == Op::Const || c.op == Op::Zero || c.op == Op::Bytes) {
			u64 n = c.op == Op::Const ? c.imm : c.op == Op::Bytes ? u8(m().bytes[c.imm + part]) : 0;
			return ValuePart(n, p.size, bank);
		}
		auto idx = tpde::ValLocalIdx(this->adaptor->sym().nlocal + c.local);
		if (!this->val_assignment(idx)) {
			this->init_variable_ref(idx, v);
		}
		return ValuePart(idx, this->val_assignment(idx), 0, false);
	}

	/// The symbol and addend of an address constant, and whether it is defined here.
	std::tuple<SymRef, i64, bool> address(u32 v) {
		const Value &c = m().vals[v];
		u32 base = c.op == Op::Addr ? m().ops(v)[0] : v;
		bool here = m().defined(base) && m().sym(base).unit == this->adaptor->unit;
		return {sym(base), c.op == Op::Addr ? i64(c.imm) : 0, here};
	}

	/// The symbol of the function or global v: one its unit holds, made before any code, else one of its name, which
	/// another unit defines, so it must not be local.
	SymRef sym(u32 v) {
		SymRef &s = slot(v);
		if (s.valid()) {
			return s;
		}
		const Sym &d = m().sym(v);
		auto &names = m().names[this->adaptor->unit];
		if (auto it = names.find(d.name); it != names.end() && syms[m().vals[it->second].imm].valid()) {
			return s = syms[m().vals[it->second].imm];
		}
		if (d.local) {
			m().fail("the local symbol " + d.name + " is used by another unit");
		}
		s = lib(d.name, d.weak);
		if (d.hidden) {
			this->assembler.sym_set_visibility(s, std::remove_reference_t<decltype(this->assembler)>::SymVisibility::HIDDEN);
		}
		return s;
	}

	SymRef lib(const std::string &name, bool weak = false) {
		using enum tpde::Assembler::SymBinding;
		SymRef &s = libs[name];
		return s.valid() ? s : s = this->assembler.sym_add_undef(name, weak ? WEAK : GLOBAL);
	}

	/// Defines the globals, now that every symbol exists to be relocated against.
	bool hook_post_func_sym_init() {
		using enum tpde::SectionKind;
		using enum tpde::Assembler::SymBinding;
		auto &as = this->assembler;
		const std::vector<u32> &held = this->adaptor->held[this->adaptor->unit];
		for (u32 v : held) {
			if (const Sym &s = m().sym(v); m().vals[v].op == Op::Global) {
				auto binding = s.local ? LOCAL : s.weak ? WEAK : GLOBAL;
				slot(v) = s.init ? as.sym_predef_data(s.name, binding) : as.sym_add_undef(s.name, binding);
			}
		}
		for (u32 v : held) {
			if (m().sym(v).hidden) {
				as.sym_set_visibility(syms[m().vals[v].imm], std::remove_reference_t<decltype(as)>::SymVisibility::HIDDEN);
			}
		}
		for (u32 v : held) {
			const Sym &s = m().sym(v);
			if (m().vals[v].op != Op::Global || s.init == 0) {
				continue;
			}
			std::vector<u8> data(type(s.init).size);
			std::vector<std::pair<u64, u32>> relocs;
			flatten(s.init, 0, data, relocs);
			SymRef sym = syms[m().vals[v].imm];
			u32 align = s.align ? s.align : type(s.init).align;
			if (m().vals[s.init].op == Op::Zero && !s.constant) {
				as.sym_def_predef_zero(as.get_default_section(BSS), sym, data.size(), align);
				continue;
			}
			auto kind = !s.constant ? Data : relocs.empty() ? ReadOnly : DataRelRO;
			tpde::SecRef sec = s.section.empty() ? as.get_default_section(kind) : section(s.section, kind);
			u32 off;
			as.sym_def_predef_data(sec, sym, data, align, &off);
			for (auto [at, v] : relocs) {
				auto [target, addend, _] = address(v);
				as.reloc_abs(sec, target, off + at, addend);
			}
		}
		return true;
	}

	/// The section of that name, made of kind.
	tpde::SecRef section(const std::string &name, tpde::SectionKind kind) {
		auto [it, fresh] = sections.try_emplace(name);
		if (fresh) {
			it->second = this->assembler.create_section(kind);
			this->assembler.rename_section(it->second, name);
		}
		return it->second;
	}

	/// Finds the immediate dominators, by Cooper, Harvey and Kennedy's "A Simple, Fast Dominance Algorithm", in TPDE's
	/// layout, which puts a block of a reducible graph after those dominating it, if refs may live across a call.
	void analysis_end() {
		open.clear();
		nulls.clear();
		if (this->adaptor->refs.empty() || !this->adaptor->calls) {
			return;
		}
		std::ranges::copy_if(this->adaptor->refs, std::back_inserter(open), [&](auto &r) {
			return m().vals[r.first].op == Op::Param || m().vals[r.first].op == Op::Alloca;
		});
		const auto &layout = this->analyzer.block_layout;
		preds.resize(layout.size());
		for (auto &p : preds) {
			p.clear();
		}
		for (u32 b = 0; b < layout.size(); b++) {
			for (u32 s : m().succs(layout[b])) {
				preds[u32(this->analyzer.block_idx(s))].push_back(b);
			}
		}
		idom.assign(layout.size(), ~0u), marks.assign(layout.size(), 0), idom[0] = 0;
		for (bool changed = true; changed;) {
			changed = false;
			for (u32 b = 1; b < layout.size(); b++) {
				u32 d = ~0u;
				for (u32 p : preds[b]) {
					if (idom[p] == ~0u) {
						continue;
					}
					if (d == ~0u) {
						d = p;
					}
					while (p != d) {
						while (p > d) p = idom[p];
						while (d > p) d = idom[d];
					}
				}
				changed |= idom[b] != d, idom[b] = d;
			}
		}
		for (u32 b = 1; b < layout.size(); b++) {
			assert(idom[b] < b);
		}
		liveSlots();
	}

	/// Finds which slots, allocas holding refs whose address is only loaded and stored through, are live across each
	/// call: those a path from it loads before storing them whole, by a backward liveness over the blocks, as LLVM's
	/// sroa leaves its statepoints only the refs live. One not live goes unreported, as nothing reads what it holds; one
	/// live but not yet stored holds null, as do those whose address is taken (nulls).
	void liveSlots() {
		const auto &layout = this->analyzer.block_layout;
		auto &vals = m().vals;
		slots.assign(this->adaptor->sym().nlocal, ~0u), aliveAt.assign(slots.size(), ~0u), alive.clear();
		bool anyAlloca = false;
		for (auto [v, def] : this->adaptor->refs) {
			if (vals[v].op == Op::Alloca) {
				slots[vals[v].local] = 0;
				anyAlloca = true;
			}
		}
		if (!anyAlloca) {
			return;
		}
		// The slot an address is into, or 0.
		auto into = [&](u32 p) {
			while (vals[p].op == Op::Offset) {
				p = m().ops(p)[0];
			}
			return vals[p].op == Op::Alloca && slots[vals[p].local] != ~0u ? p : 0;
		};
		for (u32 b : layout) {
			for (u32 i : m().insts(b)) {
				Op o = vals[i].op;
				auto ops = m().ops(i);
				for (u32 k = 0; k < ops.size(); k++) {
					if (u32 a = into(ops[k]); a && !(o == Op::Load || o == Op::Offset ? k == 0 : o == Op::Store && k == 1)) {
						slots[vals[a].local] = ~0u; // its address taken
					}
				}
			}
		}
		u32 n = 0;
		for (auto [v, def] : this->adaptor->refs) {
			if (vals[v].op == Op::Alloca && slots[vals[v].local] != ~0u) {
				slots[vals[v].local] = n++;
			}
		}
		u32 w = (n + 63) / 64;
		std::vector<u64> in(layout.size() * w), cur(w);
		for (bool changed = n > 0; changed;) {
			changed = false;
			for (u32 b = layout.size(); b-- > 0;) {
				std::ranges::fill(cur, 0);
				for (u32 s : m().succs(layout[b])) {
					for (u32 j = 0; j < w; j++) {
						cur[j] |= in[u32(this->analyzer.block_idx(s)) * w + j];
					}
				}
				auto insts = m().insts(layout[b]);
				for (auto i = insts.rbegin(); i != insts.rend(); i++) {
					const Value &v = vals[*i];
					auto ops = m().ops(*i);
					if (v.op == Op::Call || v.op == Op::Invoke) {
						u32 &at = aliveAt[v.local];
						if (at == ~0u) {
							at = alive.size(), alive.resize(at + w);
						}
						std::ranges::copy(cur, alive.begin() + at);
					} else if (u32 a = v.op == Op::Load ? into(ops[0]) : 0) {
						u32 s = slots[vals[a].local];
						cur[s / 64] |= u64{1} << s % 64;
					} else if (v.op == Op::Store && into(ops[1]) == ops[1] && vals[ops[0]].type == vals[ops[1]].imm) {
						u32 s = slots[vals[ops[1]].local];
						cur[s / 64] &= ~(u64{1} << s % 64);
					}
				}
				changed |= !std::ranges::equal(cur, std::span(in).subspan(b * w, w));
				std::ranges::copy(cur, in.begin() + b * w);
			}
		}
		for (auto [v, def] : this->adaptor->refs) {
			u32 s = vals[v].op == Op::Alloca ? slots[vals[v].local] : 0;
			if (vals[v].op == Op::Alloca && (s == ~0u || in[s / 64] >> s % 64 & 1)) {
				nulls.push_back(v);
			}
		}
	}

	/// Notes where the refs live across call are, which was just made: in the slots of the allocas live across it, and
	/// those the values were spilled to, as no register is callee-saved in a collected module. A ref is live only where
	/// its definition dominates, though TPDE keeps its slot over the blocks between it and its last use: a path to the
	/// call past them may have left another value's in it.
	void live(u32 call) {
		mark++;
		for (u32 b = u32(this->cur_block_idx); marks[b] != mark; b = idom[b]) {
			marks[b] = mark;
		}
		// One without an assignment was freed, and gets none again; one past its last use but not yet freed is still
		// reported, as its block may loop back to a use.
		std::erase_if(open, [&](auto &r) { return !this->val_assignment(this->val_idx(r.first)); });
		u32 start = u32(siteOffs.size());
		for (auto [v, def] : open) {
			tpde::ValueAssignment *va = this->val_assignment(this->val_idx(v));
			if (v == call || marks[u32(this->analyzer.block_idx(def))] != mark) {
				continue;
			}
			if (va->variable_ref) {
				u32 s = slots[m().vals[v].local];
				if (s != ~0u && !(alive[aliveAt[m().vals[call].local] + s / 64] >> s % 64 & 1)) {
					continue;
				}
				for (const Part &p : m().parts(m().types[m().vals[v].imm])) {
					if (p.ref && va->stack_variable) {
						siteOffs.push_back(va->frame_off + p.off);
					}
				}
				continue;
			}
			for (u32 k = 0; k < va->part_count; k++) {
				tpde::AssignmentPartRef ap{va, k};
				if (!parts(v)[k].ref) {
					continue;
				}
				if (!ap.stack_valid()) {
					m().fail("a ref in a register across a call");
				}
				siteOffs.push_back(ap.frame_off());
			}
		}
		u32 count = u32(siteOffs.size()) - start;
		if (count > 0) {
			tpde::Label ret = this->text_writer.label_create();
			this->text_writer.label_place(ret, returned);
			sites.push_back({ret, start, count});
		}
	}

	/// A DWARF 5 line program per function. Use the same labels as stack maps so branch relaxation
	/// moves the rows with the calls. Only the return PC minus one is queried by the unwinder.
	void lineTable(u32 func_idx, u32 start) {
		if (lines.empty()) return;
		auto source = m().sources.find(this->adaptor->cur);
		if (source == m().sources.end()) {
			lines.clear();
			return;
		}
		auto &as = this->assembler;
		auto str = section(".debug_line_str", tpde::SectionKind::ReadOnly);
		auto sec = section(".debug_line", tpde::SectionKind::LSDA);
		as.get_section(str).flags = as.get_section(sec).flags = 0;
		as.get_section(sec).align = 1; // line programs are concatenated without padding
		const auto &path = source->second;
		auto strings = as.sym_def_data(str, {}, {(const u8 *)path.c_str(), path.size() + 1}, 1,
			tpde::Assembler::SymBinding::LOCAL);
		tpde::elf::Record program;
		auto &d = program.out;
		auto field = [&](u32 size) {
			u32 at = d.size();
			d.resize(at + size);
			return at;
		};
		d = {0,0,0,0, 5,0, 8,0, 0,0,0,0, // length, version, address size, segment size, header length
			1,1,1, 251,14,13, 0,1,1,1,1,0,0,0,1,0,0,1, // standard opcodes
			1,1,0x1f, 1}; // one directory, the empty string
		u32 dir = field(4);
		d.insert(d.end(), {2,1,0x1f,2,0x0f, 1}); // one file (line_strp, directory index)
		u32 file = field(4);
		d.push_back(0);
		d[8] = d.size() - 12;
		d.insert(d.end(), {0,9,2}); // set_address
		u32 address = field(8);
		d.insert(d.end(), {4,0}); // set_file 0
		u32 pc = 0, line = 1;
		for (auto [ret, loc] : lines) {
			u32 at = this->text_writer.label_offset(ret) - start - 1;
			d.push_back(2), program.uleb(at - pc); // advance_pc
			d.push_back(3), program.sleb(i64(loc.line) - line); // advance_line
			d.push_back(5), program.uleb(loc.column); // set_column
			d.push_back(1); // copy
			pc = at, line = loc.line;
		}
		lines.clear();
		d.insert(d.end(), {2,1, 0,1,1}); // advance_pc, end_sequence
		u32 size = d.size() - 4, off;
		std::memcpy(d.data(), &size, 4);
		(void)as.sym_def_data(sec, {}, d, 1, tpde::Assembler::SymBinding::LOCAL, &off);
#ifdef __aarch64__
		constexpr u32 abs32 = tpde::elf::R_AARCH64_ABS32;
#else
		constexpr u32 abs32 = tpde::elf::R_X86_64_32;
#endif
		as.reloc_sec(sec, strings, abs32, off + dir, path.size());
		as.reloc_sec(sec, strings, abs32, off + file, 0);
		as.reloc_abs(sec, this->func_syms[func_idx], off + address, 0);
	}

	/// Writes the stack maps of the function just compiled into section bober_maps (Map, src/gc.c), one for each 64 KiB
	/// of its code a call in sites may be in. func_idx is its symbol, start where it starts.
	void stackmap(u32 func_idx, u32 start) {
		for (size_t from = 0, to; from < sites.size(); from = to) {
			const u32 first = this->text_writer.label_offset(sites[from].ret);
			i32 low = INT32_MAX, high = INT32_MIN;
			std::vector<u16> rets;
			for (to = from; to < sites.size() && rets.size() < UINT16_MAX; to++) {
				const u32 ret = this->text_writer.label_offset(sites[to].ret) - first;
				if (ret > UINT16_MAX) {
					break;
				}
				rets.push_back(u16(ret));
				for (i32 off : std::span(siteOffs).subspan(sites[to].start, sites[to].count)) {
					low = std::min(low, off), high = std::max(high, off);
				}
			}
			const u32 width = u32(high - low) / 64 + 1;
			if (width > UINT16_MAX) {
				m().fail("a frame with refs over 4 MiB apart");
				break;
			}
			// The distinct sets, and which is each call's.
			std::vector<std::vector<u8>> sets;
			std::vector<u8> all, which;
			for (size_t k = from; k < to; k++) {
				std::vector<u8> set(width);
				for (i32 off : std::span(siteOffs).subspan(sites[k].start, sites[k].count)) {
					if ((off - low) % 8 != 0) {
						m().fail("a ref not aligned in the frame");
					}
					const u32 bit = u32(off - low) / 8;
					set[bit / 8] |= u8(1 << bit % 8);
				}
				all.insert(all.end(), set.begin(), set.end());
				if (sets.size() <= UINT8_MAX) {
					const size_t s = size_t(std::ranges::find(sets, set) - sets.begin());
					which.push_back(u8(s));
					if (s == sets.size()) {
						sets.push_back(std::move(set));
					}
				}
			}
			const bool shared = sets.size() <= UINT8_MAX && rets.size() + sets.size() * width < all.size();
			std::vector<u8> d;
			auto put = [&](u32 v, u32 bytes) {
				for (u32 i = 0; i < bytes; i++) {
					d.push_back(u8(v >> 8 * i));
				}
			};
			put(0, 4), put(u32(low), 4), put(u32(rets.size()), 2), put(width, 2);
			put(shared ? u32(sets.size()) : 0, 2);
			for (u16 ret : rets) {
				put(ret, 2);
			}
			if (shared) {
				d.insert(d.end(), which.begin(), which.end());
				for (const auto &set : sets) {
					d.insert(d.end(), set.begin(), set.end());
				}
			} else {
				d.insert(d.end(), all.begin(), all.end());
			}
			d.resize(tpde::util::align_up(d.size(), 4));
			u32 off;
			auto sec = section("bober_maps", tpde::SectionKind::LSDA); // TPDE's kind of constants with relocations
			(void)this->assembler.sym_def_data(sec, {}, d, 4, tpde::Assembler::SymBinding::LOCAL, &off);
			this->assembler.reloc_pc32(sec, this->func_syms[func_idx], off, i32(first - start));
		}
		sites.clear();
		siteOffs.clear();
	}

	/// Writes the bytes of the constant v at off, and notes where addresses go.
	void flatten(u32 v, u64 off, std::vector<u8> &data, std::vector<std::pair<u64, u32>> &relocs) {
		const Value &c = m().vals[v];
		const Type &t = type(v);
		switch (c.op) {
		case Op::Zero: break;
		case Op::Const: std::memcpy(&data[off], &c.imm, t.size); break;
		case Op::Bytes: std::memcpy(&data[off], m().bytes.data() + c.imm, t.n); break;
		case Op::Agg:
			for (u32 i = 0; i < c.ops.n; i++) {
				u64 at = t.kind == Type::Struct ? m().nums[t.offs + i] : i * m().types[m().elems(t)[0]].size;
				flatten(m().ops(v)[i], off + at, data, relocs);
			}
			break;
		default: relocs.push_back({off, v});
		}
	}

	/// Whether i is left for its one use, later in its block, to compute into its own instruction: a compare by the
	/// branch or select on it, an Offset by the load or store through it, of an index if that moves one part. i then
	/// has no value.
	bool defer(u32 i, InstRange r) {
		Op o = m().vals[i].op;
		if ((o == Op::ICmp ? !Derived::COMPARES : m().vals[i].ops.n > 2)
			|| this->analyzer.liveness_info(this->val_idx(i)).ref_count != 2) {
			return false;
		}
		for (auto it = r.from; it != r.to; ++it) {
			const Value &u = m().vals[*it];
			std::span<u32> ops = m().ops(*it);
			if (std::ranges::find(ops, i) != ops.end()) {
				if (o == Op::ICmp) {
					return u.op == Op::CondBr || u.op == Op::Select && ops[0] == i && !parts(*it)[0].fp;
				}
				size_t n = u.op == Op::Load ? parts(*it).size()
					: u.op == Op::Store && ops[1] == i ? parts(ops[0]).size() : 0;
				return !u.sub && (n == 1 || n > 1 && m().vals[i].ops.n == 1); // an index is added once, into one access
			}
		}
		return false;
	}
	/// Whether v is a compare or address defer left to this use.
	bool deferred(u32 v) { return !m().isConst(v) && !this->val_assignment(this->val_idx(v)); }

	bool compile_inst(u32 i, InstRange r) {
		const Value &v = m().vals[i];
		if (m().collected && this->adaptor->calls && v.op != Op::Alloca && type(i).ref) {
			open.push_back({i, v.block});
		}
		if ((v.op == Op::ICmp || v.op == Op::Offset) && defer(i, r)) {
			return true;
		}
		switch (v.op) {
		case Op::Alloca: return true;
		case Op::StackAlloc: return stackAlloc(i);
		case Op::Ret: return ret(i);
		case Op::Br: return this->generate_uncond_branch(succ(0)), true;
		case Op::CondBr: return derived()->condBr(m().ops(i)[0], succ(0), succ(1)), true;
		case Op::Switch: return table(i, v);
		case Op::Unreachable: return derived()->encode_trap(), this->release_regs_after_return(), true;
		case Op::Binary: return v.sub >= TpdeFAdd ? floatBinary(i, v) : intBinary(i, v);
		case Op::ICmp: return icmp(i, v);
		case Op::FCmp: return fcmp(i, v);
		case Op::Cast: return cast(i, v);
		case Op::Select: return select(i, v);
		case Op::Load: return load(i, v);
		case Op::Store: return store(i, v);
		case Op::Offset: return offset(i, v);
		case Op::Extract:
		case Op::Insert: return element(i, v);
		case Op::Unary: return unary(i, v);
		case Op::AtomicRMW: return atomicRMW(i, v);
		case Op::CmpXchg: return cmpxchg(i);
		case Op::Fence: return derived()->encode_fence_seqcst();
		case Op::Trap: return derived()->encode_trap();
		case Op::VaStart: return derived()->vaStart(m().ops(i)[0]), true;
		case Op::FrameAddress: return derived()->frameAddress(i), true;
		case Op::Call: return call(i, v);
		case Op::Invoke: return invoke(i, v);
		case Op::LandingPad: return true;
		default: return fails("this instruction");
		}
	}

	bool stackAlloc(u32 i) {
		ValueRef bytes = this->val_ref(m().ops(i)[0]);
		ValueRef res = this->result_ref(i);
		ValuePartRef p = res.part(0);
		derived()->alloca_dynamic(1, bytes.part(0), 16, p);
		return true;
	}

	/// Successor k of the block being compiled.
	u32 succ(u32 k) { return m().succs(this->analyzer.block_ref(this->cur_block_idx))[k]; }

	bool ret(u32 i) {
		typename B::RetBuilder rb{*derived(), *derived()->cur_cc_assigner()};
		u32 f = this->adaptor->cur;
		bool sign = m().attr(f, 0, AttrKind::SignExt);
		std::span<u32> ops = m().ops(i);
		if (!ops.empty() && (sign || m().attr(f, 0, AttrKind::ZeroExt)) && bits(ops[0]) < 32) {
			auto [vr, vp] = this->val_ref_single(ops[0]);
			rb.add(std::move(vp).into_extended(sign, bits(ops[0]), 32), {});
		} else if (!ops.empty() && type(ops[0]).count != 0) {
			rb.add(ops[0]);
		}
		rb.ret();
		return true;
	}

	bool table(u32 i, const Value &v) {
		std::span<const u32> succs = m().succs(this->analyzer.block_ref(this->cur_block_idx));
		u32 key = m().ops(i)[0];
		u64 n = bits(key);
		std::vector<std::pair<u64, u32>> cases;
		for (u32 k = 1; k < succs.size(); k++) {
			u64 c = m().nums[v.imm + k - 1];
			cases.push_back({n < 64 ? c & ((u64{1} << n) - 1) : c, succs[k]});
		}
		std::sort(cases.begin(), cases.end());
		ValueRef x = this->val_ref(key);
		this->generate_switch(widened(x.part(0), n, false).into_scratch(), n <= 32 ? 32 : 64, succs[0], cases);
		return true;
	}

	/// a extended for op to the width its encoder takes, 32 or 64 bits.
	ValuePartRef widened(ValuePartRef &&a, u64 n, bool sign) {
		return n % 32 ? std::move(a).into_extended(sign, n, n < 32 ? 32 : 64) : std::move(a);
	}

	bool intBinary(u32 i, const Value &v) {
		std::span<u32> ops = m().ops(i);
		static constexpr Encode2 fns[][2] = {
			{&Derived::encode_addi32, &Derived::encode_addi64}, {&Derived::encode_subi32, &Derived::encode_subi64},
			{&Derived::encode_muli32, &Derived::encode_muli64}, {&Derived::encode_udivi32, &Derived::encode_udivi64},
			{&Derived::encode_sdivi32, &Derived::encode_sdivi64}, {&Derived::encode_uremi32, &Derived::encode_uremi64},
			{&Derived::encode_sremi32, &Derived::encode_sremi64}, {&Derived::encode_shli32, &Derived::encode_shli64},
			{&Derived::encode_shri32, &Derived::encode_shri64}, {&Derived::encode_ashri32, &Derived::encode_ashri64},
			{&Derived::encode_landi32, &Derived::encode_landi64}, {&Derived::encode_lori32, &Derived::encode_lori64},
			{&Derived::encode_lxori32, &Derived::encode_lxori64},
		};
		u64 n = bits(i);
		bool sign = v.sub == TpdeSDiv || v.sub == TpdeSRem || v.sub == TpdeAShr;
		bool extLhs = v.sub >= TpdeUDiv && v.sub <= TpdeSRem || v.sub == TpdeLShr || v.sub == TpdeAShr;
		bool extRhs = v.sub >= TpdeUDiv && v.sub <= TpdeSRem;
		ValueRef a = this->val_ref(ops[0]), b = this->val_ref(ops[1]);
		ValuePartRef pa = a.part(0), pb = b.part(0);
		if (pa.is_const() && !pb.is_const() && (v.sub <= TpdeMul && v.sub != TpdeSub || v.sub >= TpdeAnd)) {
			std::swap(pa, pb); // the encoders take an immediate only on the right
		}
		pa = extLhs ? widened(std::move(pa), n, sign) : std::move(pa);
		pb = extRhs ? widened(std::move(pb), n, sign) : std::move(pb);
		return (derived()->*fns[v.sub][n > 32])(std::move(pa), std::move(pb), this->result_ref(i).part(0));
	}

	bool floatBinary(u32 i, const Value &v) {
		std::span<u32> ops = m().ops(i);
		static constexpr Encode2 fns[][2] = {
			{&Derived::encode_addf32, &Derived::encode_addf64}, {&Derived::encode_subf32, &Derived::encode_subf64},
			{&Derived::encode_mulf32, &Derived::encode_mulf64}, {&Derived::encode_divf32, &Derived::encode_divf64},
		};
		bool f64 = type(i).kind == Type::F64;
		if (v.sub == TpdeFRem) {
			ValueRef res = this->result_ref(i);
			CallArg args[] = {CallArg(ops[0]), CallArg(ops[1])};
			derived()->generate_call(lib(f64 ? "fmod" : "fmodf"), args, &res);
			return true;
		}
		ValueRef a = this->val_ref(ops[0]), b = this->val_ref(ops[1]);
		return (derived()->*fns[v.sub - TpdeFAdd][f64])(a.part(0), b.part(0), this->result_ref(i).part(0));
	}

	bool icmp(u32 i, const Value &v) {
		std::span<u32> ops = m().ops(i);
		static constexpr Encode2 fns[][2] = {
			{&Derived::encode_icmp_eqi32, &Derived::encode_icmp_eqi64},
			{&Derived::encode_icmp_nei32, &Derived::encode_icmp_nei64},
			{&Derived::encode_icmp_ugti32, &Derived::encode_icmp_ugti64},
			{&Derived::encode_icmp_ugei32, &Derived::encode_icmp_ugei64},
			{&Derived::encode_icmp_ulti32, &Derived::encode_icmp_ulti64},
			{&Derived::encode_icmp_ulei32, &Derived::encode_icmp_ulei64},
			{&Derived::encode_icmp_sgti32, &Derived::encode_icmp_sgti64},
			{&Derived::encode_icmp_sgei32, &Derived::encode_icmp_sgei64},
			{&Derived::encode_icmp_slti32, &Derived::encode_icmp_slti64},
			{&Derived::encode_icmp_slei32, &Derived::encode_icmp_slei64},
		};
		u64 n = bits(ops[0]);
		bool sign = v.sub >= TpdeIntSGT;
		ValueRef a = this->val_ref(ops[0]), b = this->val_ref(ops[1]);
		return (derived()->*fns[v.sub][n > 32])(widened(a.part(0), n, sign), widened(b.part(0), n, sign),
			this->result_ref(i).part(0));
	}

	bool fcmp(u32 i, const Value &v) {
		std::span<u32> ops = m().ops(i);
#define FCMP(p) {&Derived::encode_fcmp_##p##_float, &Derived::encode_fcmp_##p##_double}
		static constexpr Encode2 fns[][2] = {FCMP(oeq), FCMP(ogt), FCMP(oge), FCMP(olt), FCMP(ole), FCMP(one),
			FCMP(ord), FCMP(ueq), FCMP(ugt), FCMP(uge), FCMP(ult), FCMP(ule), FCMP(une), FCMP(uno)};
#undef FCMP
		ValueRef a = this->val_ref(ops[0]), b = this->val_ref(ops[1]);
		return (derived()->*fns[v.sub][type(ops[0]).kind == Type::F64])(a.part(0), b.part(0),
			this->result_ref(i).part(0));
	}

	bool cast(u32 i, const Value &v) {
		std::span<u32> ops = m().ops(i);
		static constexpr Encode1 toInt[][2][2] = {
			{{&Derived::encode_f32tou32, &Derived::encode_f32tou64},
				{&Derived::encode_f32toi32, &Derived::encode_f32toi64}},
			{{&Derived::encode_f64tou32, &Derived::encode_f64tou64},
				{&Derived::encode_f64toi32, &Derived::encode_f64toi64}},
		};
		static constexpr Encode1 toFloat[][2][2] = {
			{{&Derived::encode_u32tof32, &Derived::encode_u64tof32},
				{&Derived::encode_i32tof32, &Derived::encode_i64tof32}},
			{{&Derived::encode_u32tof64, &Derived::encode_u64tof64},
				{&Derived::encode_i32tof64, &Derived::encode_i64tof64}},
		};
		ValueRef a = this->val_ref(ops[0]);
		ValueRef res = this->result_ref(i);
		ValuePartRef src = a.part(0), dst = res.part(0);
		u64 from = bits(ops[0]), to = bits(i);
		switch (v.sub) {
		case TpdeZExt:
		case TpdeSExt:
		case TpdeIntToPtr:
			dst.set_value(from < to ? std::move(src).into_extended(v.sub == TpdeSExt, from, to) : std::move(src));
			return true;
		case TpdeFPToUI:
		case TpdeFPToSI:
			return (derived()->*toInt[type(ops[0]).kind == Type::F64][v.sub == TpdeFPToSI][to > 32])(std::move(src),
				std::move(dst));
		case TpdeUIToFP:
		case TpdeSIToFP:
			return (derived()->*toFloat[type(i).kind == Type::F64][v.sub == TpdeSIToFP][from > 32])(
				widened(std::move(src), from, v.sub == TpdeSIToFP), std::move(dst));
		case TpdeFPTrunc: return derived()->encode_f64tof32(std::move(src), std::move(dst));
		case TpdeFPExt: return derived()->encode_f32tof64(std::move(src), std::move(dst));
		default: // trunc, ptrtoint and bitcast keep the bits; a bitcast may move them to the other bank
			if (src.bank() == dst.bank()) {
				dst.set_value(std::move(src));
			} else {
				derived()->mov(dst.alloc_reg(), src.load_to_reg(), dst.part_size());
			}
			return true;
		}
	}

	bool select(u32 i, const Value &v) {
		std::span<u32> ops = m().ops(i);
		if (parts(i).size() != 1) {
			return fails("select of an aggregate");
		}
		using Encode3 = bool (Derived::*)(GenericValuePart &&, GenericValuePart &&, GenericValuePart &&, ValuePart &&);
		static constexpr Encode3 fns[] = {&Derived::encode_select_i32, &Derived::encode_select_i64,
			&Derived::encode_select_f32, &Derived::encode_select_f64};
		Part p = parts(i)[0];
		if constexpr (Derived::COMPARES) {
			if (deferred(ops[0])) {
				auto jump = derived()->compare(ops[0]);
				ValueRef a = this->val_ref(ops[1]), b = this->val_ref(ops[2]);
				ValuePartRef pa = a.part(0), pb = b.part(0), res(this, Config::GP_BANK);
				AsmReg ra = pa.load_to_reg(), rb = pb.load_to_reg();
				derived()->generate_raw_select(jump, res.alloc_reg(), ra, rb, p.size == 8);
				this->result_ref(i).part(0).set_value(std::move(res));
				return true;
			}
		}
		ValueRef c = this->val_ref(ops[0]), a = this->val_ref(ops[1]), b = this->val_ref(ops[2]);
		Encode3 fn = fns[p.fp * 2 + (p.size == 8)];
		return (derived()->*fn)(c.part(0), a.part(0), b.part(0), this->result_ref(i).part(0));
	}

	/// Where part's encoder stands in the tables of load and store: i8, i16, i32, i64, f32, f64.
	static u32 kind(Part p) { return p.fp ? 4 + (p.size == 8) : std::countr_zero(p.size); }

	/// Loads each part of i from p, plus its offset.
	bool load(u32 i, const Value &v) {
		std::span<u32> ops = m().ops(i);
		static constexpr Encode1 fns[] = {&Derived::encode_loadi8_zext, &Derived::encode_loadi16_zext,
			&Derived::encode_loadi32_zext, &Derived::encode_loadi64, &Derived::encode_loadf32,
			&Derived::encode_loadf64};
		static constexpr Encode1 atomics[] = {&Derived::encode_atomic_load_u8_seqcst,
			&Derived::encode_atomic_load_u16_seqcst, &Derived::encode_atomic_load_u32_seqcst,
			&Derived::encode_atomic_load_u64_seqcst};
		std::span<const Part> ps = parts(i);
		if (ps.empty()) {
			this->val_ref(ops[0]); // an empty struct moves nothing, but uses its pointer
			return true;
		}
		if (v.sub && (ps.size() != 1 || ps[0].fp)) {
			return fails("an atomic load of this type");
		}
		if (v.sub) {
			ValueRef p = this->val_ref(ops[0]);
			return (derived()->*atomics[kind(ps[0])])(p.part(0), this->result_ref(i).part(0));
		}
		return access(ops[0], [&](auto at) {
			ValueRef res = this->result_ref(i);
			for (u32 k = 0; k < ps.size(); k++) {
				(derived()->*fns[kind(ps[k])])(at(ps[k].off), res.part(k));
			}
		});
	}

	/// Calls f with where the pointer p points plus an offset, as an expression: off the frame pointer for a slot of
	/// the frame, and for an Offset deferred to this access, the Offset's base plus its index scaled plus its offset.
	template <typename F> bool access(u32 p, F &&f) {
		bool deferred = this->deferred(p);
		std::span<u32> ops = deferred ? m().ops(p) : std::span<u32>(&p, 1);
		const u64 *nums = deferred ? &m().nums[m().vals[p].imm] : nullptr;
		ValueRef b = this->val_ref(ops[0]), x{this};
		ValuePartRef base = b.part(0), index{this};
		bool slot = base.has_assignment() && base.assignment().is_stack_variable();
		AsmReg reg = slot ? Derived::FP : base.load_to_reg(), ix;
		i64 disp = (slot ? base.assignment().variable_stack_off() : 0) + (deferred ? i64(nums[0]) : 0), scale = 0;
		if (ops.size() == 2) {
			x = this->val_ref(ops[1]);
			u64 n = bits(ops[1]);
			index = n < 64 ? x.part(0).into_extended(true, n, 64) : x.part(0);
			ix = index.cur_reg_or_load(), scale = i64(nums[1]);
		}
		f([&](u32 off) {
			Expr e(reg, disp + off);
			e.index = ix, e.scale = scale;
			return e;
		});
		return true;
	}

	/// Changes the integer ops[0] points to by v.sub with ops[1], atomically; the result is the integer before.
	bool atomicRMW(u32 i, const Value &v) {
		std::span<u32> ops = m().ops(i);
#define RMW(op) {&Derived::encode_atomic_##op##_u8_seqcst, &Derived::encode_atomic_##op##_u16_seqcst, \
	&Derived::encode_atomic_##op##_u32_seqcst, &Derived::encode_atomic_##op##_u64_seqcst}
		static constexpr Encode2 fns[][4] = {RMW(xchg), RMW(add), RMW(sub), RMW(and), RMW(or), RMW(xor)};
#undef RMW
		std::span<const Part> ps = parts(i);
		if (ps.size() != 1 || ps[0].fp) {
			return fails("an atomic change of this type");
		}
		ValueRef p = this->val_ref(ops[0]), x = this->val_ref(ops[1]);
		return (derived()->*fns[v.sub][kind(ps[0])])(p.part(0), x.part(0), this->result_ref(i).part(0));
	}

	/// Stores ops[2] where ops[0] points if ops[1] is there, atomically; the result is the integer before.
	bool cmpxchg(u32 i) {
		std::span<u32> ops = m().ops(i);
		using Encode = bool (Derived::*)(GenericValuePart &&, GenericValuePart &&, GenericValuePart &&, ValuePart &&,
			ValuePart &&);
		static constexpr Encode fns[] = {&Derived::encode_cmpxchg_u8_seqcst, &Derived::encode_cmpxchg_u16_seqcst,
			&Derived::encode_cmpxchg_u32_seqcst, &Derived::encode_cmpxchg_u64_seqcst};
		std::span<const Part> ps = parts(i);
		if (ps.size() != 1 || ps[0].fp) {
			return fails("an atomic compare and exchange of this type");
		}
		ValueRef p = this->val_ref(ops[0]), cmp = this->val_ref(ops[1]), x = this->val_ref(ops[2]);
		ValuePartRef stored(this, Config::GP_BANK); // whether it stored, which the caller compares for itself
		return (derived()->*fns[kind(ps[0])])(p.part(0), cmp.part(0), x.part(0), this->result_ref(i).part(0),
			std::move(stored));
	}

	bool store(u32 i, const Value &v) {
		std::span<u32> ops = m().ops(i);
		using Store = bool (Derived::*)(GenericValuePart &&, GenericValuePart &&);
		static constexpr Store fns[] = {&Derived::encode_storei8, &Derived::encode_storei16,
			&Derived::encode_storei32, &Derived::encode_storei64, &Derived::encode_storef32, &Derived::encode_storef64};
		static constexpr Store atomics[] = {&Derived::encode_atomic_store_u8_seqcst,
			&Derived::encode_atomic_store_u16_seqcst, &Derived::encode_atomic_store_u32_seqcst,
			&Derived::encode_atomic_store_u64_seqcst};
		std::span<const Part> ps = parts(ops[0]);
		if (ps.empty()) {
			this->val_ref(ops[1]); // an empty struct moves nothing, but uses its pointer
			return true;
		}
		if (v.sub && (ps.size() != 1 || ps[0].fp)) {
			return fails("an atomic store of this type");
		}
		ValueRef val = this->val_ref(ops[0]);
		auto part = [&](u32 k) { // an i1 is stored as 0 or 1
			u8 n = ps[k].bits;
			return n % 8 ? val.part(k).into_extended(false, n, 32) : val.part(k);
		};
		if (v.sub) {
			ValueRef p = this->val_ref(ops[1]);
			return (derived()->*atomics[kind(ps[0])])(p.part(0), part(0));
		}
		return access(ops[1], [&](auto at) {
			for (u32 k = 0; k < ps.size(); k++) {
				ValuePartRef x = part(k);
				if (!x.is_const() || x.const_data()[0] != 0 || !derived()->storeZero(at(ps[k].off), ps[k].size)) {
					(derived()->*fns[kind(ps[k])])(at(ps[k].off), std::move(x));
				}
			}
		});
	}

	/// The base plus each index times its scale plus the constant offset.
	bool offset(u32 i, const Value &v) {
		std::span<u32> ops = m().ops(i);
		const u64 *nums = &m().nums[v.imm]; // the constant offset, then the scale of each index
		ValueRef p = this->val_ref(ops[0]);
		ValuePartRef acc = p.part(0);
		if (ops.size() == 1 && acc.has_assignment() && acc.assignment().is_stack_variable()) {
			this->result_ref_stack_slot(i, acc.assignment(), i32(nums[0]));
			return true;
		}
		auto imm = [&](u64 n) { return ValuePartRef(this, n, 8, Config::GP_BANK); };
		for (size_t k = 1; k < ops.size(); k++) {
			ValueRef x = this->val_ref(ops[k]);
			u64 n = bits(ops[k]);
			ValuePartRef ix = n < 64 ? x.part(0).into_extended(true, n, 64) : x.part(0);
			if (nums[k] != 1) {
				ValuePartRef scaled(this, Config::GP_BANK);
				derived()->encode_muli64(std::move(ix), imm(nums[k]), scaled);
				ix = std::move(scaled);
			}
			ValuePartRef sum(this, Config::GP_BANK);
			derived()->encode_addi64(std::move(acc), std::move(ix), sum);
			acc = std::move(sum);
		}
		if (nums[0] != 0) {
			ValuePartRef sum(this, Config::GP_BANK);
			derived()->encode_addi64(std::move(acc), imm(nums[0]), sum);
			acc = std::move(sum);
		}
		this->result_ref(i).part(0).set_value(std::move(acc));
		return true;
	}

	/// Extract's element of an aggregate, or the aggregate with Insert's element in its place.
	bool element(u32 i, const Value &v) {
		std::span<u32> ops = m().ops(i);
		const Type &t = type(ops[0]);
		std::span<const u32> elems = m().elems(t);
		u64 first = 0, n = m().types[elems[t.kind == Type::Struct ? v.imm : 0]].count;
		for (u64 k = 0; k < v.imm; k++) {
			first += m().types[elems[t.kind == Type::Struct ? k : 0]].count;
		}
		ValueRef a = this->val_ref(ops[0]);
		ValueRef res = this->result_ref(i);
		if (v.op == Op::Extract) {
			for (u32 k = 0; k < n; k++) {
				res.part(k).set_value(a.part(first + k));
			}
			return true;
		}
		ValueRef e = this->val_ref(ops[1]);
		for (u64 k = 0; k < t.count; k++) {
			res.part(k).set_value(k >= first && k < first + n ? e.part(k - first) : a.part(k));
		}
		return true;
	}

	bool unary(u32 i, const Value &v) {
		std::span<u32> ops = m().ops(i);
		static constexpr Encode1 floats[][2] = {{&Derived::encode_fnegf32, &Derived::encode_fnegf64},
			{&Derived::encode_fabsf32, &Derived::encode_fabsf64}};
		static constexpr Encode1 ints[][4] = {
			{nullptr, &Derived::encode_bswapi16, &Derived::encode_bswapi32, &Derived::encode_bswapi64},
			{&Derived::encode_ctlzi8, &Derived::encode_ctlzi16, &Derived::encode_ctlzi32, &Derived::encode_ctlzi64},
			{&Derived::encode_cttzi8, &Derived::encode_cttzi16, &Derived::encode_cttzi32, &Derived::encode_cttzi64},
			{&Derived::encode_ctpopi32, &Derived::encode_ctpopi32, &Derived::encode_ctpopi32,
				&Derived::encode_ctpopi64},
		};
		ValueRef a = this->val_ref(ops[0]);
		Part p = parts(i)[0];
		if (v.sub <= TpdeFAbs) {
			return (derived()->*floats[v.sub][p.size == 8])(a.part(0), this->result_ref(i).part(0));
		}
		u64 n = bits(i);
		Encode1 fn = ints[v.sub - TpdeBSwap][kind(p)];
		if (v.sub == TpdeCtpop) {
			return (derived()->*fn)(widened(a.part(0), n, false), this->result_ref(i).part(0));
		}
		return n == p.size * 8u && fn ? (derived()->*fn)(a.part(0), this->result_ref(i).part(0))
			: fails("this bit operation on an i" + std::to_string(n));
	}

	/// A parameter's registers or stack slot; an empty struct has none. A struct's fields go each where a scalar would,
	/// some in the last registers and the rest on the stack, as LLVM passes it; an array's all in registers or all on
	/// the stack, as C's on arm64 (src/backend/abi.bob, which passes a C struct that does not fit through memory).
	void prologue_assign_arg(tpde::CCAssigner *cc, u32 k, u32 arg, u32 align = 1, bool split = false) {
		if (type(arg).count > 0) {
			B::prologue_assign_arg(cc, k, arg, align, split || type(arg).kind == Type::Struct);
		}
	}

	bool call(u32 i, const Value &v) {
		std::span<u32> ops = m().ops(i);
		u32 callee = ops[0];
		tpde::util::SmallVector<CallArg, 8> args;
		for (u32 k = 1; k < ops.size(); k++) {
			if (type(ops[k]).count == 0) {
				continue; // An empty struct, which takes no register.
			}
			CallArg &a = args.emplace_back(ops[k]);
			auto attr = [&](AttrKind kind) {
				const Attr *at = m().attr(i, k, kind);
				return at ? at : m().attr(callee, k, kind);
			};
			if (const Attr *at = attr(AttrKind::ByVal)) {
				a.flag = CallArg::Flag::byval;
				a.byval_size = m().types[at->type].size;
				a.byval_align = m().types[at->type].align;
			} else if (attr(AttrKind::SRet)) {
				a.flag = CallArg::Flag::sret;
			} else if (bool zext = attr(AttrKind::ZeroExt); zext || attr(AttrKind::SignExt)) {
				a.flag = zext ? CallArg::Flag::zext : CallArg::Flag::sext;
				a.ext_bits = bits(ops[k]);
			} else if (type(ops[k]).kind == Type::Struct) {
				a.flag = CallArg::Flag::allow_split; // as prologue_assign_arg takes it
			}
		}
		std::optional<ValueRef> res;
		if (type(i).count != 0) {
			res.emplace(this->result_ref(i));
		}
		bool variadic = m().types[v.imm].n;
		if (m().vals[callee].op == Op::Function) {
			derived()->generate_call(sym(callee), args, res ? &*res : nullptr, variadic);
		} else {
			ValueRef target = this->val_ref(callee);
			derived()->generate_call(target.part(0), args, res ? &*res : nullptr, variadic);
		}
		if (auto loc = m().locations.find(i); loc != m().locations.end()) {
			auto ret = this->text_writer.label_create();
			this->text_writer.label_place(ret, returned);
			lines.emplace_back(ret, loc->second);
		}
		if (!this->adaptor->refs.empty()) {
			live(i);
		}
		return true;
	}

	/// A call whose call site the unwinder maps to the landing pad, as tpde-llvm's compile_invoke does.
	bool invoke(u32 i, const Value &v) {
		auto spilled = this->spill_before_branch();
		u32 start = this->text_writer.offset();
		call(i, v);
		u32 end = this->text_writer.offset();
		u32 then = succ(0), unwind = succ(1);
		auto pad = this->block_labels[u32(this->analyzer.block_idx(unwind))];
		spilled |= this->spill_before_branch(true);
		derived()->generate_branch_to_block(Derived::Jump::jmp, then, false, true);
		this->release_spilled_regs(spilled);
		this->text_writer.except_add_call_site(start, end - start, pad, false);
		u32 typeinfo = m().ops(m().insts(unwind)[0])[0];
		this->text_writer.except_add_action(true, m().isAddr(typeinfo) ? typeinfoSym(typeinfo) : SymRef());
		return true;
	}

	/// A local word holding the address of typeinfo, which the exception table points at.
	SymRef typeinfoSym(u32 typeinfo) {
		SymRef &s = typeinfos[typeinfo];
		if (!s.valid()) {
			u32 off;
			u8 word[8] = {};
			auto sec = this->assembler.get_default_section(tpde::SectionKind::DataRelRO);
			s = this->assembler.sym_def_data(sec, {}, word, 8, tpde::Assembler::SymBinding::LOCAL, &off);
			auto [target, addend, _] = address(typeinfo);
			this->assembler.reloc_abs(sec, target, off, addend);
		}
		return s;
	}
};

/// Compiles each unit of the adaptor's module with c, one compiler for all, into an object of its own, or if the module
/// says records, the linker's record of it.
template <typename C> bool compileUnits(C &c, std::vector<std::vector<u8>> &out) {
	for (u32 u = 0; u < c.adaptor->held.size(); u++) {
		if (u > 0) {
			c.reset();
		}
		c.adaptor->select(u);
		if (!c.compile()) {
			return false;
		}
		out.push_back(c.adaptor->m->records ? tpde::elf::Record::of(c.assembler) : c.assembler.build_object_file());
		if (out.back().empty()) {
			return c.adaptor->m->fail("a relocation the linker does not know"), false;
		}
	}
	return true;
}

} // namespace bober

