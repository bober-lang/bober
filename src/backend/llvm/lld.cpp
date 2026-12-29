#include "lld.h"

#include "lld/Common/Driver.h"
#include "llvm-c/Transforms/PassBuilder.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/EquivalenceClasses.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/CodeGen/AsmPrinter.h"
#include "llvm/CodeGen/AsmPrinterHandler.h"
#include "llvm/CodeGen/GCMetadataPrinter.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/StackMaps.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/DIBuilder.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/GCStrategy.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Statepoint.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCSection.h"
#include "llvm/MC/MCSectionELF.h"
#include "llvm/MC/MCSectionMachO.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
#include "llvm/Support/raw_ostream.h"
#include <memory>
#include <vector>

LLD_HAS_DRIVER(elf)
LLD_HAS_DRIVER(macho)

// The mains of lldb, lldb-server and lldb-dap, renamed in their libraries (lldb.patch).
int lldb_driver_main(int argc, const char *argv[]);
int lldb_server_main(int argc, char *argv[]);
int lldb_dap_main(int argc, char *argv[]);

int bober_lld(int n, const char **args) {
	std::vector<const char *> argv(args, args + n);
	return lld::lldMain(argv, llvm::outs(), llvm::errs(), {{lld::Gnu, &lld::elf::link}, {lld::Darwin, &lld::macho::link}})
		.retCode;
}

int bober_lldb(int n, const char **args) { return lldb_driver_main(n, args); }

int bober_lldb_server(int n, const char **args) {
#ifdef __APPLE__
	return 1;
#else
	return lldb_server_main(n, const_cast<char **>(args));
#endif
}

int bober_lldb_dap(int n, const char **args) { return lldb_dap_main(n, const_cast<char **>(args)); }

LLVMTargetMachineRef bober_target_machine(LLVMTargetRef t, const char *triple, const char *cpu,
	LLVMCodeGenOptLevel level) {
	llvm::TargetOptions o;
	o.UseInitArray = true; // constructors in .init_array, as clang has them: .ctors, the default, no C library reads now
	o.MCOptions.MachORelocatableDwarf = true;
	o.MCOptions.LibraryOptions = &llvm::cl::getCAPILibraryOptions(); // -mllvm's
	auto *target = reinterpret_cast<llvm::Target *>(t); // as TargetMachineC.cpp unwraps one
	return reinterpret_cast<LLVMTargetMachineRef>(target->createTargetMachine(llvm::Triple(triple), cpu, "", o,
		llvm::Reloc::PIC_, std::nullopt, static_cast<llvm::CodeGenOptLevel>(level)));
}

void bober_unbind(LLVMTargetMachineRef tm, LLVMModuleRef m) {
	// A machine remembers the attributes of the last function it was asked about by address, which the next context may
	// give others (LastSubtargetCache.h). Only reset clears that, and with it what the machine is kept for; so it is
	// asked about a function without attributes instead, which leaves no address to mistake.
	auto &mod = *llvm::unwrap(m);
	auto *f = llvm::Function::Create(llvm::FunctionType::get(llvm::Type::getVoidTy(mod.getContext()), false),
		llvm::GlobalValue::ExternalLinkage, "", mod);
	reinterpret_cast<llvm::TargetMachine *>(tm)->getSubtargetImpl(*f);
	f->eraseFromParent();
}

namespace {
using namespace llvm;

/// The name of the strategy of functions whose stack maps are written as src/gc.c reads them.
constexpr char collectedName[] = "bober";

/// LLVM's statepoint-example, but with a printer of its stack maps.
struct Collected : GCStrategy {
	Collected() {
		UseStatepoints = true;
		UseRS4GC = true;
		NeededSafePoints = false;
		UsesMetadata = true;
	}
	std::optional<bool> isGCManagedPointer(const Type *t) const override { return t->getPointerAddressSpace() == 1; }
};

/// Notes in tops how far below its top the frame of each function printed has its frame pointer, which points to where
/// the caller's is saved. The stack maps are written once all functions are printed, with their frames forgotten.
struct Frames : AsmPrinterHandler {
	AsmPrinter &ap;
	DenseMap<const MCSymbol *, int64_t> &tops;

	Frames(AsmPrinter &ap, DenseMap<const MCSymbol *, int64_t> &tops) : ap(ap), tops(tops) {}
	void endModule() override {}
	void beginFunction(const MachineFunction *) override {}
	void endFunction(const MachineFunction *f) override {
		const MCRegister fp = f->getSubtarget().getRegisterInfo()->getFrameRegister(*f).asMCReg();
		const MachineFrameInfo &frame = f->getFrameInfo();
		for (const CalleeSavedInfo &saved : frame.getCalleeSavedInfo()) {
			if (saved.getReg() == fp && !saved.isSpilledToReg()) {
				tops[ap.CurrentFnSym] = -frame.getObjectOffset(saved.getFrameIdx());
			}
		}
	}
};

/// Writes the stack maps of a module's functions in section bober_maps (Map, src/gc.c).
struct Maps : GCMetadataPrinter {
	DenseMap<const MCSymbol *, int64_t> tops; // of Frames

	void beginAssembly(Module &, GCModuleInfo &, AsmPrinter &ap) override {
		ap.addAsmPrinterHandler(std::make_unique<Frames>(ap, tops));
	}

	struct Call {
		const MCSymbol *ret; // where it returns to
		SmallVector<int32_t, 8> refs; // where each ref is, from slot 0's register
	};

	/// How many bytes b is after a at most, as jumps are yet to get their size: labels of one section.
	static uint64_t apart(const MCSymbol &a, const MCSymbol &b) {
		uint64_t n = b.getOffset();
		for (const MCFragment *f = a.getFragment(); f != b.getFragment(); f = f->getNext()) {
			if (f == nullptr) {
				return UINT64_MAX;
			}
			switch (f->getKind()) {
			case MCFragment::FT_Data: n += f->getSize(); break;
			case MCFragment::FT_Relaxable: n += f->getFixedSize() + 16; break; // an instruction at most
			case MCFragment::FT_Align: n += f->getFixedSize() + f->getAlignment().value(); break;
			default: return UINT64_MAX;
			}
		}
		return n - a.getOffset();
	}

	/// Writes a map of calls, whose slots are base from the frame pointer, or if sp, from the stack pointer.
	static void write(MCStreamer &os, ArrayRef<Call> calls, int64_t base, bool sp) {
		int32_t low = INT32_MAX, high = INT32_MIN;
		for (const Call &c : calls) {
			for (int32_t at : c.refs) {
				low = std::min(low, at), high = std::max(high, at);
			}
		}
		const size_t width = (int64_t(high) - low) / 64 + 1;
		if (width > UINT16_MAX) {
			report_fatal_error("a frame with refs over 4 MiB apart");
		}
		// The set of each call, and the distinct ones, with which each call's is.
		std::string all, which, sets;
		StringMap<size_t> index;
		for (const Call &c : calls) {
			std::string set(width, 0);
			for (int32_t at : c.refs) {
				if ((at - low) % 8 != 0) {
					report_fatal_error("a ref not aligned in the frame");
				}
				const uint32_t bit = uint32_t(at - low) / 8;
				set[bit / 8] |= char(1 << bit % 8);
			}
			all += set;
			auto [e, fresh] = index.try_emplace(set, index.size());
			which += char(e->second);
			sets += fresh ? set : "";
		}
		const bool shared = index.size() <= UINT8_MAX && which.size() + sets.size() < all.size();
		MCContext &ctx = os.getContext();
		MCSymbol *here = ctx.createTempSymbol();
		os.emitValueToAlignment(Align(4));
		os.emitLabel(here);
		os.emitValue(MCBinaryExpr::createSub(MCSymbolRefExpr::create(calls[0].ret, ctx),
			MCSymbolRefExpr::create(here, ctx), ctx), 4);
		os.emitInt32(uint32_t(int32_t(base + low)) | sp);
		os.emitInt16(calls.size());
		os.emitInt16(width);
		os.emitInt16(shared ? index.size() : 0);
		for (const Call &c : calls) {
			os.emitAbsoluteSymbolDiff(c.ret, calls[0].ret, 2);
		}
		os.emitBytes(shared ? which + sets : all);
		os.emitValueToAlignment(Align(4));
	}

	bool emitStackMaps(StackMaps &maps, AsmPrinter &ap) override {
		MCStreamer &os = *ap.OutStreamer;
		MCContext &ctx = os.getContext();
		const Triple &t = ap.TM.getTargetTriple();
		const bool arm = t.isAArch64();
		const unsigned fp = arm ? 29 : 6, sp = arm ? 31 : 7; // DWARF's numbers of them
		os.switchSection(t.isOSBinFormatMachO()
			? static_cast<MCSection *>(ctx.getMachOSection("__TEXT", "bober_maps", 0, SectionKind::getReadOnly()))
			: static_cast<MCSection *>(ctx.getELFSection("bober_maps", ELF::SHT_PROGBITS, ELF::SHF_ALLOC)));
		// x86-64 ld64 needs a symbol, not a section ordinal, as the subtrahend
		// of each return address minus its map. One local label anchors all maps.
		if (t.isOSBinFormatMachO() && !arm && !maps.getCSInfos().empty()) {
			os.emitLabel(ctx.createLinkerPrivateTempSymbol());
		}
		auto site = maps.getCSInfos().begin();
		for (const auto &[fn, info] : maps.getFnInfos()) {
			std::vector<Call> calls;
			unsigned from = 0; // the register the function's slots are from
			for (uint64_t n = info.RecordCount; n > 0; n--, ++site) {
				// The calling convention, the flags, how many deopts and they, then of each ref its base's place and its
				// own, the same.
				const auto &at = site->Locations;
				Call c;
				for (size_t i = 3 + size_t(at[2].Offset); i + 1 < at.size(); i += 2) {
					using Loc = StackMaps::Location;
					if (at[i].Type == Loc::Constant || at[i].Type == Loc::ConstantIndex || at[i].Type == Loc::Direct) {
						continue; // does not move
					}
					if (at[i].Type != Loc::Indirect || (at[i].Reg != fp && at[i].Reg != sp) || (from && at[i].Reg != from)) {
						report_fatal_error("a ref in a register across a call");
					}
					if (at[i + 1].Type != Loc::Indirect || at[i + 1].Reg != at[i].Reg || at[i + 1].Offset != at[i].Offset) {
						report_fatal_error("a derived ref across a call");
					}
					from = at[i].Reg;
					for (int32_t k = 0; k < at[i].Size; k += 8) {
						c.refs.push_back(at[i].Offset + k);
					}
				}
				if (!c.refs.empty()) {
					c.ret = &cast<MCSymbolRefExpr>(cast<MCBinaryExpr>(site->CSOffsetExpr)->getLHS())->getSymbol();
					calls.push_back(std::move(c));
				}
			}
			// Where the stack pointer is at a call, the collector knows on x86-64: right above the return address. On arm64
			// only the function does, so slots are from the frame pointer: both are at a fixed distance from its top.
			int64_t base = 0;
			if (arm && from == sp) {
				const auto top = tops.find(fn);
				if (top == tops.end() || info.StackSize == UINT64_MAX) {
					report_fatal_error("a ref in a frame of no fixed size");
				}
				base = top->second - int64_t(info.StackSize);
			}
			for (size_t i = 0, to; i < calls.size(); i = to) {
				for (to = i + 1; to < calls.size() && to - i < UINT16_MAX && apart(*calls[i].ret, *calls[to].ret) <= UINT16_MAX;) {
					to++;
				}
				write(os, ArrayRef(calls).slice(i, to - i), base, !arm && from == sp);
			}
		}
		maps.reset();
		tops.clear();
		return true;
	}
};

GCRegistry::Add<Collected> collected(collectedName, "Bober's collector");
GCMetadataPrinterRegistry::Add<Maps> mapsPrinter(collectedName, "Bober's stack maps");

bool isRef(Type *t) {
	auto *p = dyn_cast<PointerType>(t->getScalarType());
	return p && p->getAddressSpace() == 1;
}

/// The refs of f that may point into an object, past its start: those a getelementptr moves by anything but the bits of
/// the top byte, which the collector keeps, and those made of one.
DenseSet<Value *> interiors(Function &f) {
	const DataLayout &dl = f.getDataLayout();
	DenseSet<Value *> found;
	SmallVector<Value *> todo;
	auto add = [&](Value *v) {
		if (found.insert(v).second) {
			todo.push_back(v);
		}
	};
	for (Instruction &i : instructions(f)) {
		if (auto *g = dyn_cast<GetElementPtrInst>(&i); g && isRef(g->getType())) {
			APInt off(64, 0);
			if (!g->accumulateConstantOffset(dl, off) || off.getLoBits(56) != 0) {
				add(g);
			}
		}
	}
	while (!todo.empty()) {
		Value *v = todo.pop_back_val();
		for (User *u : v->users()) {
			if (auto *point = dyn_cast<GCStatepointInst>(u)) {
				for (const GCRelocateInst *r : point->getGCRelocates()) {
					if (r->getDerivedPtr() == v) {
						add(const_cast<GCRelocateInst *>(r));
					}
				}
			} else if (isRef(u->getType()) && isa<PHINode, SelectInst, FreezeInst, CastInst, GetElementPtrInst,
				InsertElementInst, ExtractElementInst, ShuffleVectorInst>(u)) {
				add(u);
			}
		}
	}
	return found;
}

/// Drops from f what computes nothing used, as relocated refs that only phis and other calls relocating them use.
void sweep(Function &f) {
	SmallPtrSet<Instruction *, 32> live;
	SmallVector<Instruction *> todo;
	auto add = [&](Value *v) {
		if (auto *i = dyn_cast<Instruction>(v); i && live.insert(i).second) {
			todo.push_back(i);
		}
	};
	for (Instruction &i : instructions(f)) {
		if (i.isTerminator() || i.isEHPad() || i.mayHaveSideEffects()) {
			add(&i);
		}
	}
	while (!todo.empty()) {
		Instruction *i = todo.pop_back_val();
		if (auto *r = dyn_cast<GCRelocateInst>(i)) {
			add(r->getOperand(0)), add(r->getBasePtr()), add(r->getDerivedPtr());
			continue;
		}
		auto *point = dyn_cast<GCStatepointInst>(i);
		for (Use &u : i->operands()) {
			if (!point || !point->isBundleOperand(&u)) {
				add(u.get());
			}
		}
	}
	SmallVector<Instruction *> dead;
	for (Instruction &i : instructions(f)) {
		if (!live.contains(&i)) {
			dead.push_back(&i);
		}
	}
	for (Instruction *i : dead) {
		if (!i->use_empty()) {
			i->replaceAllUsesWith(PoisonValue::get(i->getType()));
		}
	}
	for (Instruction *i : dead) {
		i->eraseFromParent();
	}
}

/// Makes the refs each call of f records those its gc.relocates name.
void relist(Function &f) {
	SmallVector<GCStatepointInst *> points;
	for (Instruction &i : instructions(f)) {
		if (auto *point = dyn_cast<GCStatepointInst>(&i)) {
			points.push_back(point);
		}
	}
	for (GCStatepointInst *p : points) {
		const auto relocates = p->getGCRelocates();
		MapVector<Value *, unsigned> refs;
		auto at = [&](Value *v) { return refs.try_emplace(v, refs.size()).first->second; };
		SmallVector<std::pair<unsigned, unsigned>> to;
		for (const GCRelocateInst *r : relocates) {
			const unsigned base = at(r->getBasePtr());
			to.push_back({base, at(r->getDerivedPtr())});
		}
		if (refs.size() == size_t(p->gc_live_end() - p->gc_live_begin())) {
			continue;
		}
		SmallVector<OperandBundleDef, 2> bundles;
		for (unsigned i = 0; i < p->getNumOperandBundles(); i++) {
			if (OperandBundleUse b = p->getOperandBundleAt(i); b.getTagID() != LLVMContext::OB_gc_live) {
				bundles.emplace_back(b);
			}
		}
		if (!refs.empty()) {
			bundles.emplace_back("gc-live", SmallVector<Value *>(make_first_range(refs)));
		}
		CallBase *q = CallBase::Create(p, bundles, p->getIterator());
		q->copyMetadata(*p);
		q->takeName(p);
		Type *i32 = Type::getInt32Ty(f.getContext());
		for (auto [r, k] : zip(relocates, to)) {
			auto *w = const_cast<GCRelocateInst *>(r);
			w->setArgOperand(1, ConstantInt::get(i32, k.first));
			w->setArgOperand(2, ConstantInt::get(i32, k.second));
		}
		p->replaceAllUsesWith(q);
		p->eraseFromParent();
	}
}

/// Has each ref of f that is an object's start, or is no address in the heap, relocated as its own base, where
/// rewrite-statepoints-for-gc made up another of the same objects: it finds not that phis of a loop, or a phi of
/// constants, are of bases alone, nor that a tag does not move a ref.
void rebase(Function &f) {
	const DenseSet<Value *> inside = interiors(f);
	bool changed = false;
	for (Instruction &i : instructions(f)) {
		if (auto *r = dyn_cast<GCRelocateInst>(&i);
			r && r->getBasePtrIndex() != r->getDerivedPtrIndex() && !inside.contains(r->getDerivedPtr())) {
			r->setArgOperand(1, r->getArgOperand(2));
			changed = true;
		}
	}
	if (changed) {
		sweep(f);
		relist(f);
	}
}

/// Has each ref of f still relocated with another, its base, be that one's relocated plus how far it was from it, which
/// no call changes, so that the calls record the starts of objects alone.
void offsets(Function &f) {
	SmallVector<GCRelocateInst *> derived;
	for (BasicBlock *b : ReversePostOrderTraversal<Function *>(&f)) {
		for (Instruction &i : *b) {
			if (auto *r = dyn_cast<GCRelocateInst>(&i); r && r->getBasePtrIndex() != r->getDerivedPtrIndex()) {
				derived.push_back(r);
			}
		}
	}
	const DataLayout &dl = f.getDataLayout();
	DenseMap<std::pair<const Value *, Value *>, Value *> offs; // of a call's derived ref
	for (GCRelocateInst *r : derived) {
		auto *p = cast<GCStatepointInst>(const_cast<Value *>(r->getStatepoint()));
		Value *base = r->getBasePtr(), *ref = r->getDerivedPtr();
		Value *&off = offs[{p, ref}];
		if (!off) {
			auto *g = dyn_cast<GetElementPtrInst>(ref);
			if (g && g->getPointerOperand() == base && g->getNumIndices() == 1 && g->getSourceElementType()->isIntegerTy(8)
				&& g->getOperand(1)->getType() == dl.getIndexType(ref->getType())) {
				off = g->getOperand(1);
			} else {
				IRBuilder<> b(p);
				Type *word = dl.getIntPtrType(ref->getType());
				off = b.CreateSub(b.CreatePtrToInt(ref, word), b.CreatePtrToInt(base, word));
			}
		}
		GCRelocateInst *moved = nullptr; // the base's, where r is
		for (User *u : r->getOperand(0)->users()) {
			if (auto *x = dyn_cast<GCRelocateInst>(u);
				x && x->getBasePtrIndex() == r->getBasePtrIndex() && x->getDerivedPtrIndex() == r->getBasePtrIndex()) {
				moved = x;
			}
		}
		if (moved && r->comesBefore(moved)) {
			moved->moveBefore(r->getIterator());
		} else if (!moved) {
			moved = cast<GCRelocateInst>(r->clone());
			moved->setArgOperand(2, r->getArgOperand(1));
			moved->insertBefore(r->getIterator());
		}
		IRBuilder<> b(r);
		Value *to = b.CreateGEP(b.getInt8Ty(), moved, off);
		to->takeName(r);
		r->replaceAllUsesWith(to);
		r->eraseFromParent();
	}
	if (!derived.empty()) {
		relist(f);
	}
}

/// Follows each variable's refs through rewrite-statepoints-for-gc and ends their debug locations where the collector
/// stops tracing them.
void relocated(Function &f) {
	if (!f.getSubprogram()) {
		return;
	}
	// The values of one object: a gc.relocate's and the value it relocates, a phi's and its incoming values if those
	// but its own are of one.
	EquivalenceClasses<Value *> same;
	for (bool changed = true; changed;) {
		changed = false;
		for (Instruction &i : instructions(f)) {
			Value *of = nullptr;
			if (auto *moved = dyn_cast<GCRelocateInst>(&i)) {
				of = moved->getDerivedPtr();
			} else if (auto *phi = dyn_cast<PHINode>(&i)) {
				for (Value *x : phi->incoming_values()) {
					if (same.isEquivalent(x, phi)) {
						continue;
					} else if (of != nullptr && !same.isEquivalent(of, x)) {
						of = nullptr;
						break;
					}
					of = x;
				}
			}
			if (of != nullptr && !same.isEquivalent(of, &i)) {
				same.unionSets(of, &i);
				changed = true;
			}
		}
	}
	auto object = [&](Value *v) { return same.getOrInsertLeaderValue(v); };
	// Of each variable, the object it holds at the end of each block, as its #dbg_values say and its predecessors
	// agree on, in the order they were set, which the records made follow; and a record of it to copy.
	using Vars = MapVector<DebugVariable, Value *>;
	DenseMap<BasicBlock *, Vars> out;
	DenseMap<DebugVariable, DbgVariableRecord *> records;
	auto copy = [&](Value *v, const DebugVariable &k) {
		DbgVariableRecord *r = records[k];
		return DbgVariableRecord::createDbgVariableRecord(v, r->getVariable(), r->getExpression(),
			r->getDebugLoc().get());
	};
	auto managed = [](Value *v) {
		return v && v->getType()->isPointerTy() && v->getType()->getPointerAddressSpace() == 1
			&& !isa<Constant>(v);
	};
	// The variables at the end of b; if emit, each phi of b and gc.relocate in it made to hold those of its object.
	auto walk = [&](BasicBlock *b, bool emit) {
		Vars vars;
		bool first = true;
		for (BasicBlock *p : predecessors(b)) {
			auto at = out.find(p);
			if (at == out.end()) {
				continue;
			} else if (first) {
				vars = at->second;
				first = false;
			} else {
				vars.remove_if([&](auto &e) { return at->second.lookup(e.first) != e.second; });
			}
		}
		for (PHINode &phi : b->phis()) {
			for (auto [k, v] : vars) {
				if (emit && object(&phi) == v) {
					b->insertDbgRecordBefore(copy(&phi, k), b->getFirstInsertionPt());
				}
			}
		}
		// Different incoming objects can occupy the same machine slot. LLVM would then carry
		// that location through the join even though we no longer track it. End it before
		// the block's own records, which may bind the variable to a new phi.
		if (emit && !b->getSinglePredecessor()) {
			DenseSet<DebugVariable> killed;
			for (BasicBlock *p : predecessors(b)) {
				for (auto [k, v] : out[p]) {
					if (managed(v) && !vars.contains(k) && killed.insert(k).second) {
						b->insertDbgRecordBefore(copy(PoisonValue::get(v->getType()), k), b->getFirstInsertionPt());
					}
				}
			}
		}
		for (Instruction &i : *b) {
			for (DbgVariableRecord &r : filterDbgVars(i.getDbgRecordRange())) {
				if (r.isDbgValue() && !r.hasArgList()) {
					vars[DebugVariable(&r)] = object(r.getVariableLocationOp(0));
					records[DebugVariable(&r)] = &r;
				} else {
					vars.erase(DebugVariable(&r));
				}
			}
			// A ref the collector no longer traces may move without the debugger learning its
			// new address. End its location before this call reuses its spill slot.
			if (auto *point = dyn_cast<GCStatepointInst>(&i); point && !vars.empty()) {
				SmallPtrSet<Value *, 8> live;
				for (Value *v : point->gc_live()) {
					live.insert(object(v));
				}
				vars.remove_if([&](auto &e) {
					auto [k, v] = e;
					if (!managed(v) || live.contains(v)) {
						return false;
					}
					if (emit) {
						b->insertDbgRecordBefore(copy(PoisonValue::get(v->getType()), k), i.getIterator());
					}
					return true;
				});
			}
			if (emit && isa<GCRelocateInst>(i)) {
				for (auto [k, v] : vars) {
					if (object(&i) == v) {
						b->insertDbgRecordAfter(copy(&i, k), &i);
					}
				}
			}
		}
		return vars;
	};
	ReversePostOrderTraversal<Function *> order(&f);
	for (bool changed = true; changed;) {
		changed = false;
		for (BasicBlock *b : order) {
			Vars vars = walk(b, false);
			changed |= !out.contains(b) || !equal(vars, out[b]);
			out[b] = std::move(vars);
		}
	}
	for (BasicBlock *b : order) {
		walk(b, true);
	}
}
} // namespace

void bober_edges(LLVMModuleRef m) {
	std::vector<InvokeInst *> invokes;
	for (Function &f : *unwrap(m)) {
		for (BasicBlock &b : f) {
			if (auto *i = dyn_cast<InvokeInst>(b.getTerminator())) {
				invokes.push_back(i);
			}
		}
	}
	for (InvokeInst *i : invokes) {
		for (unsigned k = 0; k < i->getNumSuccessors(); k++) {
			if (!i->getSuccessor(k)->getUniquePredecessor()) {
				SplitBlockPredecessors(i->getSuccessor(k), {i->getParent()}, "");
			}
			FoldSingleEntryPHINodes(i->getSuccessor(k));
		}
	}
}

LLVMErrorRef bober_statepoints(LLVMModuleRef m, LLVMTargetMachineRef tm) {
	LLVMPassBuilderOptionsRef options = LLVMCreatePassBuilderOptions();
	LLVMErrorRef e = LLVMRunPasses(m, "function(sroa),rewrite-statepoints-for-gc", tm, options);
	LLVMDisposePassBuilderOptions(options);
	if (e) {
		return e;
	}
	bool any = false;
	for (Function &f : *unwrap(m)) {
		any |= f.getIntrinsicID() == Intrinsic::experimental_gc_statepoint;
	}
	for (Function &f : *unwrap(m)) {
		if (any && f.hasGC()) {
			rebase(f);
			relocated(f); // while the calls still name each ref
			offsets(f);
			f.setGC(collectedName);
		}
	}
	return nullptr;
}

namespace {
/// Declares in a part each global of the module it is cut of that what the part defines uses.
struct Declarer : llvm::ValueMaterializer {
	llvm::Module &part;
	explicit Declarer(llvm::Module &part) : part(part) {}
	llvm::Value *materialize(llvm::Value *v) override {
		auto *g = llvm::dyn_cast<llvm::GlobalValue>(v);
		if (g == nullptr) {
			return nullptr;
		}
		if (!g->getValueType()->isFunctionTy()) {
			return new llvm::GlobalVariable(part, g->getValueType(), false, llvm::GlobalValue::ExternalLinkage, nullptr,
				g->getName(), nullptr, g->getThreadLocalMode(), g->getAddressSpace());
		}
		auto *f = llvm::Function::Create(llvm::cast<llvm::FunctionType>(g->getValueType()),
			llvm::GlobalValue::ExternalLinkage, g->getAddressSpace(), g->getName(), &part);
		if (auto *from = llvm::dyn_cast<llvm::Function>(g)) {
			f->setAttributes(from->getAttributes());
			f->setCallingConv(from->getCallingConv());
		}
		return f;
	}
};
} // namespace

LLVMModuleRef bober_part(LLVMModuleRef m, LLVMValueRef *defs, size_t n) {
	using namespace llvm;
	Module &from = *unwrap(m);
	auto part = std::make_unique<Module>(from.getModuleIdentifier(), from.getContext());
	part->setSourceFileName(from.getSourceFileName());
	part->setDataLayout(from.getDataLayout());
	part->setTargetTriple(from.getTargetTriple());
	ValueToValueMapTy map;
	Declarer declare(*part);
	std::vector<GlobalValue *> own;
	for (size_t i = 0; i < n; i++) {
		auto *g = unwrap<GlobalValue>(defs[i]);
		GlobalValue *d;
		if (auto *f = dyn_cast<Function>(g)) {
			auto *to = Function::Create(f->getFunctionType(), f->getLinkage(), f->getAddressSpace(), f->getName(),
				part.get());
			to->copyAttributesFrom(f);
			to->setPersonalityFn(nullptr); // the module's, mapped below
			d = to;
		} else if (auto *v = dyn_cast<GlobalVariable>(g)) {
			auto *to = new GlobalVariable(*part, v->getValueType(), v->isConstant(), v->getLinkage(), nullptr,
				v->getName(), nullptr, v->getThreadLocalMode(), v->getAddressSpace());
			to->copyAttributesFrom(v);
			d = to;
		} else {
			auto *to = GlobalAlias::create(g->getValueType(), g->getAddressSpace(), g->getLinkage(), g->getName(),
				part.get());
			to->copyAttributesFrom(cast<GlobalAlias>(g));
			d = to;
		}
		map[g] = d;
		own.push_back(g);
	}
	auto mapped = [&](const Constant *c) { return MapValue(c, map, RF_None, nullptr, &declare); };
	for (GlobalValue *g : own) {
		if (auto *f = dyn_cast<Function>(g)) {
			auto *to = cast<Function>(map[g]);
			auto arg = to->arg_begin();
			for (const Argument &a : f->args()) {
				arg->setName(a.getName());
				map[&a] = &*arg++;
			}
			SmallVector<ReturnInst *, 8> returns;
			CloneFunctionInto(to, f, map, CloneFunctionChangeType::ClonedModule, returns, "", nullptr, nullptr, &declare);
			if (f->hasPersonalityFn()) {
				to->setPersonalityFn(mapped(f->getPersonalityFn()));
			}
		} else if (auto *v = dyn_cast<GlobalVariable>(g)) {
			cast<GlobalVariable>(map[g])->setInitializer(mapped(v->getInitializer()));
		} else {
			cast<GlobalAlias>(map[g])->setAliasee(mapped(cast<GlobalAlias>(g)->getAliasee()));
		}
	}
	for (const NamedMDNode &md : from.named_metadata()) {
		NamedMDNode *to = part->getOrInsertNamedMetadata(md.getName());
		for (const MDNode *x : md.operands()) {
			to->addOperand(MapMetadata(x, map, RF_None, nullptr, &declare));
		}
	}
	SmallVector<GlobalValue *> used;
	collectUsedGlobalVariables(from, used, true);
	SmallVector<GlobalValue *> kept;
	for (GlobalValue *g : used) {
		if (auto it = map.find(g); it != map.end() && !cast<GlobalValue>(it->second)->isDeclaration()) {
			kept.push_back(cast<GlobalValue>(it->second));
		}
	}
	appendToCompilerUsed(*part, kept);
	return wrap(part.release());
}

LLVMMetadataRef bober_compile_unit(LLVMDIBuilderRef di, LLVMMetadataRef file, const char *producer, size_t n) {
	using namespace llvm;
	auto *b = reinterpret_cast<DIBuilder *>(di); // as DebugInfo.cpp unwraps one
	return wrap(b->createCompileUnit(0xb0b0, unwrap<DIFile>(file), StringRef(producer, n), false, "", 0));
}

LLVMMetadataRef bober_reference(LLVMDIBuilderRef di, LLVMMetadataRef to) {
	using namespace llvm;
	auto *b = reinterpret_cast<DIBuilder *>(di);
	return wrap(b->createReferenceType(dwarf::DW_TAG_reference_type, unwrap<DIType>(to), 64));
}

// LLVM's unique identifier disambiguates records in IR, but isn't present in DWARF. Keep the key used in linkage
// names in a DW_TAG_LLVM_annotation so a debugger can recognize the same type across compile units.
static llvm::DINodeArray typeKey(llvm::DIBuilder &b, llvm::LLVMContext &ctx, llvm::StringRef key) {
	using namespace llvm;
	auto *entry = MDNode::get(ctx, {MDString::get(ctx, "bober.type"), MDString::get(ctx, key)});
	return b.getOrCreateArray({entry});
}

LLVMMetadataRef bober_record(LLVMDIBuilderRef di, LLVMMetadataRef file, const char *name, size_t n, uint64_t bits,
	LLVMMetadataRef *members, size_t count, const char *id, size_t len, const char *key, size_t size) {
	using namespace llvm;
	auto &b = *reinterpret_cast<DIBuilder *>(di);
	auto *f = unwrap<DIFile>(file);
	SmallVector<Metadata *> fields;
	for (size_t i = 0; i < count; ++i) fields.push_back(unwrap(members[i]));
	return wrap(b.createStructType(f, StringRef(name, n), f, 0, bits, 0, DINode::FlagZero, nullptr,
		b.getOrCreateArray(fields), 0, nullptr, StringRef(id, len), nullptr, 0, typeKey(b, f->getContext(), {key, size})));
}

int bober_failed(LLVMContextRef c) { return llvm::unwrap(c)->getDiagHandlerPtr()->HasErrors; }

LLVMMetadataRef bober_alias(LLVMDIBuilderRef di, LLVMMetadataRef file, const char *name, size_t n,
	LLVMMetadataRef type, const char *key, size_t size) {
	using namespace llvm;
	auto &b = *reinterpret_cast<DIBuilder *>(di);
	auto *f = unwrap<DIFile>(file);
	return wrap(b.createTypedef(unwrap<DIType>(type), StringRef(name, n), f, 0, f, 0, DINode::FlagZero,
		typeKey(b, f->getContext(), {key, size})));
}

LLVMMetadataRef bober_variants(LLVMDIBuilderRef di, LLVMMetadataRef file, LLVMMetadataRef tag, unsigned at,
	LLVMMetadataRef *types, int64_t *values, int32_t *offsets, size_t count) {
	using namespace llvm;
	auto &b = *reinterpret_cast<DIBuilder *>(di);
	auto *f = unwrap<DIFile>(file);
	auto *ty = unwrap<DIType>(tag);
	auto *disc = b.createMemberType(f, "tag", f, 0, ty->getSizeInBits(), 0, at * 8, DINode::FlagArtificial, ty);
	SmallVector<Metadata *> cases;
	for (size_t i = 0; i < count; ++i) {
		auto *t = unwrap<DIType>(types[i]);
		auto *base = t;
		while (auto *d = dyn_cast<DIDerivedType>(base)) {
			if (!base->getName().empty() || !d->getBaseType()) break;
			base = d->getBaseType();
		}
		auto *value = ConstantInt::get(f->getContext(), APInt(ty->getSizeInBits(), values[i]));
		cases.push_back(b.createVariantMemberType(f, base->getName(), f, 0, t->getSizeInBits(), 0,
			uint64_t(offsets[i]) * 8, value, DINode::FlagZero, t));
	}
	return wrap(b.createVariantPart(f, "", f, 0, 0, 0, DINode::FlagZero, disc, b.getOrCreateArray(cases)));
}
