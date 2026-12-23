# Builds the sysroot that bober links its programs against, statically, in build/musl: musl with the host's Linux
# headers, then libunwind, libc++abi and libc++ built against it by the system's clang, from the LLVM of bober.pkg,
# position-independent, as images link them too, and that clang's compiler-rt builtins, since bobcc links against the
# sysroot alone; and mimalloc, which executables link for musl's malloc, as fast as musl's is small. And in
# build/musl/src the sources of the builtins and of libunwind, as C (libunwind.patch), that a package has to build
# another target's by bobcc (dist.sh, src/sysroot.bob). Run as make -C src/backend/llvm.
root := $(abspath ../../..)
out := $(root)/build
sysroot := $(out)/musl
src := $(out)/llvm-runtimes
triple := $(shell uname -m)-linux-musl
llvm := https://github.com/llvm/llvm-project/archive/f870f78092be5c5556abd905ee5e5a3d5a1e77af.tar.gz
# __FILE__ in the unwinder and C++ ABI otherwise names the builder's checkout in every linked executable.
prefix := -ffile-prefix-map=$(root)=/bober

all: $(sysroot)/usr/lib/libc++.a $(sysroot)/usr/lib/mimalloc.o $(sysroot)/src
	rm -rf $(src)

# LLVM's sources, fetched only for a target of those below that is stale.
.INTERMEDIATE: $(src)/fetched
$(src)/fetched:
	mkdir -p $(src) && curl -fsSL $(llvm) | tar xz -C $(src) --strip-components=1
	touch $@

# Of the builtins those of arm64's and x86-64's Linux but the ones of 16-bit floats, which bobcc has not, of arm64's SME
# and pointer authentication, which src/rt.c has no use for, and C11's atomics as functions, which clang's leave out too.
$(sysroot)/src: Makefile libunwind.patch | $(src)/fetched
	rm -rf $@ $@.tmp && mkdir -p $@.tmp/builtins $@.tmp/libunwind
	cd $(src)/compiler-rt/lib/builtins && cp -R *.c *.h *.inc aarch64 cpu_model i386 x86_64 $@.tmp/builtins
	cd $@.tmp/builtins && rm -r *[hb]f*2.c atomic*.c crt*.c fp_mode.c aarch64/*sme* aarch64/emupac.cpp cpu_model/riscv* \
		aarch64/chkstk.S x86_64/chkstk.S i386/*.S
	cp -R $(src)/libunwind/include $(src)/libunwind/src $@.tmp/libunwind
	patch -s -p1 -d $@.tmp/libunwind/src < libunwind.patch
	touch $@.tmp && mv $@.tmp $@

# Each function in a section of its own, for ld (src/bober.bob) to drop those a program does not call; made anew as this
# file changes, since CI restores it from an older build. No huge pages, in which the little a small program allocates
# here and there takes 10 MB, and what is freed goes back by the 4 KB: bober itself is as fast so, though C that reads
# 200 MB at random takes a fifth longer.
$(sysroot)/usr/lib/mimalloc.o: $(sysroot)/usr/lib/libc.a Makefile
	clang --target=$(triple) --sysroot=$(sysroot) -O3 -DNDEBUG -DMI_MALLOC_OVERRIDE -DMI_LIBC_MUSL=1 -DMI_NO_THP \
		-DMI_DEFAULT_ALLOW_THP=1 -fno-builtin-malloc -ffunction-sections -I$(root)/vendor/mimalloc/include -c -o $@ \
		$(root)/vendor/mimalloc/src/static.c

$(sysroot)/usr/lib/libc++.a: $(sysroot)/runtimes-flags | $(sysroot)/usr/lib/libc.a $(src)/fetched
	cmake -G Ninja -S $(src)/runtimes -B $(src)/build -DCMAKE_BUILD_TYPE=Release \
		-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_ASM_COMPILER=clang \
		-DCMAKE_C_FLAGS="$(prefix)" -DCMAKE_CXX_FLAGS="$(prefix)" \
		-DCMAKE_C_COMPILER_TARGET=$(triple) -DCMAKE_CXX_COMPILER_TARGET=$(triple) -DCMAKE_ASM_COMPILER_TARGET=$(triple) \
		-DCMAKE_SYSROOT=$(sysroot) -DCMAKE_INSTALL_PREFIX=$(sysroot)/usr -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
		-DLLVM_ENABLE_RUNTIMES="libunwind;libcxxabi;libcxx" \
		-DLIBUNWIND_ENABLE_SHARED=OFF -DLIBUNWIND_USE_COMPILER_RT=ON \
		-DLIBCXXABI_ENABLE_SHARED=OFF -DLIBCXXABI_USE_COMPILER_RT=ON -DLIBCXXABI_USE_LLVM_UNWINDER=ON \
		-DLIBCXXABI_ENABLE_STATIC_UNWINDER=ON -DLIBCXXABI_STATICALLY_LINK_UNWINDER_IN_STATIC_LIBRARY=ON -DLIBCXXABI_HAS_CXA_THREAD_ATEXIT_IMPL=OFF \
		-DLIBCXX_ENABLE_SHARED=OFF -DLIBCXX_USE_COMPILER_RT=ON -DLIBCXX_HAS_MUSL_LIBC=ON \
		-DLIBCXX_ENABLE_STATIC_ABI_LIBRARY=ON -DLLVM_INCLUDE_TESTS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON
	ninja -C $(src)/build install-unwind install-cxxabi install-cxx
	cp $(shell clang -print-libgcc-file-name -rtlib=compiler-rt) $(sysroot)/usr/lib/libclang_rt.builtins.a

# Invalidate previously cached runtimes once, including those restored from an older CI build.
$(sysroot)/runtimes-flags: FORCE
	@mkdir -p $(sysroot) && echo '$(prefix)' | cmp -s - $@ || echo '$(prefix)' > $@

# musl built anew when vendor/musl moves, by a stamp of its commit; libc++ is not.
$(sysroot)/usr/lib/libc.a: $(sysroot)/commit
	rm -rf $(sysroot)/obj
	cd $(sysroot) && $(root)/vendor/musl/configure --prefix=/usr CC=clang > /dev/null
	$(MAKE) -C $(sysroot) -s DESTDIR=$(sysroot) install
	cp -rL /usr/include/linux /usr/include/asm-generic /usr/include/$(shell uname -m)-linux-gnu/asm $(sysroot)/usr/include

$(sysroot)/commit: FORCE
	@mkdir -p $(sysroot) && git -C $(root)/vendor/musl rev-parse HEAD | cmp -s - $@ || git -C $(root)/vendor/musl rev-parse HEAD > $@

FORCE:
