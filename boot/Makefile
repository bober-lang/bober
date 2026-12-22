B = ../build
BISON = bison
FLEX = flex
CFLAGS = -std=gnu11 -O2 -g -Wall -I. -I$(B)
# The system's LLVM, of the version of the native bober's, which Linux's ld drops unless told, as only bober code
# calls it.
LLVM = $(shell llvm-config --libdir)
ifeq ($(shell uname),Linux)
KEEP = -Wl,--no-as-needed
endif

# Mbed TLS's SHA-256, of interp.c's std/crypto/hash.
PSA = ../vendor/mbedtls/tf-psa-crypto
SHA = $(PSA)/drivers/builtin/src/sha256.c $(PSA)/platform/platform_util.c

# With the run time's C, src/io.c, exported so that bober code finds it as C functions, and the host's LLVM, which
# src/backend/llvm.bob calls.
$(B)/boot: interp.c ast.h $(B)/parse.c $(B)/lex.c ../src/io.c ../src/ring.h $(wildcard ../src/os/*) ../src/rt.h \
		../src/net.h $(SHA)
	$(CC) $(CFLAGS) -pthread -rdynamic -o $@ interp.c $(B)/parse.c $(B)/lex.c ../src/io.c $(SHA) -lm -lffi -lgc \
		-I$(PSA)/include -I$(PSA)/core -I$(PSA)/drivers/builtin/include -L$(LLVM) -Wl,-rpath,$(LLVM) $(KEEP) -lLLVM

$(B)/parse.c: parse.y ast.h
	@mkdir -p $(B)
	$(BISON) -Wall -Werror -o $@ --header=$(B)/parse.h parse.y

$(B)/lex.c: lex.l ast.h $(B)/parse.c
	$(FLEX) -o $@ lex.l
