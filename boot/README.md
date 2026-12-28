# bober v0 bootstrap interpreter

A tree-walking interpreter for the Bober subset needed to self-host the compiler.
`lex.l` (flex) tokenizes the whole file, then a filter turns significant newlines into `;` ([Terminators]) and marks arrow `(` and `=> {`.
`parse.y` (bison, LALR, no conflicts) builds the AST and resolves locals to frame slots while parsing, a frame per call and per loop iteration. `interp.c` evaluates it.

Build: `make` (needs bison 3.8, flex 2.6, Boehm's libgc and the system's LLVM, which it links) produces `../build/boot`, which bootstraps the native bober from the repo's
root, after `make -C src/backend/llvm` builds its sysroot, with `build/boot run src/bober.bob run -release -I "$(llvm-config --includedir)" src/bober.bob help`, into
`build/bin/bober`, building the C libraries of `bober.pkg` with CMake (`-release`: boot has LLVM but not TPDE; `-I`: boot binds the
system's LLVM, as those are not built yet).

    bober run <file> [args...]   initialize top-level vars, call main(); exit status = main's result
    bober test <file> [args...]  run each top-level test: `ok <name>` or `FAIL <name>: <trap>`
                                a failing subtest prints `FAIL <test> / <sub>: <trap>` and its siblings still run;
                                a failed `assert a == b` shows both sides

Supported: the full surface grammar except async/await/spawn. That covers modules (named and `* as` imports),
lazily initialized top-level vars with a cycle trap, numbers with a runtime kind (wrapping, unsigned ops, `as`),
strings, fixed-length arrays and tuples, objects, classes (fields, methods, constructor, statics, `...C` mixins),
interfaces and type aliases as runtime type values, unions with dynamic tags, closures, default and rest parameters,
spread, destructuring, `for` over a range, array, string or class with `next` and `current` or `iter`, switch and if expressions, `?.`, `??`, `!`, try/catch/finally, test and assert.
Types are ordinary expressions; they are evaluated where they change behavior: conversions on store, zero values,
`as`, `instanceof`, case labels, catch. Reflection covers `kind`, `name`, `fields`, `declaredFields` (each a `name`, `type`, `readonly` and `tags`), `elem`, `length`, `members`,
`value`, `tags` of classes and class fields, `statics` and `methods` as `[]`, `base` and `args` on a tag (a class not generic is its own `base`), and `v[name]` reads a field. A class's type parameter is its argument or default, one class per instantiation; a function's not given is that of the value of the first param of its type, else erased to `Type`, so `T.kind` is `"type"`; `typeof x` is the
type of x's value, not its static type. A class's statics shadow its reflection members.

An import `std/…` is of the checkout's `std/`, and one of `@bober-lang/registry-client/…`, the one package `bober.pkg` lists, of its
`vendor/registry-client/`. The modules of the client that need the network are not loaded, as `std/http` is async: what is
imported from them is null, so `bober pkg add`, `keygen` and `publish` trap.

An import from a `.h` or `.c` runs `src/c/bind.bob` on the file when a name is first used, which declares the names as a
module whose functions and objects have no body; functions call C through libffi and objects read their value, looked up in the process (load other libraries
with `DYLD_INSERT_LIBRARIES`). Headers are found from the importing file, then in the directories of the
program's `-I` flags, as a C compiler takes them, then in those of the C libraries of the importer's `bober.pkg`.
Classes of numbers, fixed arrays and embedded classes cross as C structs: by value as `...T`, else through a
pointer to a copy, which is copied back after the call; an array's elements and a string's bytes cross the same way to
a pointer param. A header's static functions are compiled with `cc` into a library that is loaded first; this needs
ELF's aliases.
Boot is macOS-only here; building on a target that is not little-endian LP64 fails.

Builtins: `print(v)`, `readFile(path): string | null`, `writeFile(path, data): bool`, `args(): string[]`,
std/fs's `readFile`, as `src/c/bind.bob` reads headers by it before C can be called, `chr(c): string`, `String.fromBytes(bytes): string`, `targetOs()` and `targetArch()` for std/os, `toC`, `fromC`, `toCN`, `fromCN`, `peek` and `poke`
for std/c, builtin/mem's `addr`, `load[T]`, `memcpy` and `memcmp`, as boot provides that module itself (its intrinsics have no body), builtin/array's `elements` and builtin/string's `bytesAt` and `copy` for src/link/bytes.bob, and the methods of strings and arrays the compiler uses: `slice`, `at`, `push`, `append`, `pop`, `join`, `map`, `filter`, `find`, `some`, `every` and `equals`. A builtin's type arg comes as its `self`. Any other function without a body in builtin/ traps when called.

Out of scope: type checking and static errors (it accepts more than the spec allows), async/await/spawn/isolates,
freezing, private and readonly in `fields`, names of types other than classes and primitives, embedding without a field
name, `throws` checking, string16/string32.
Known differences: `addr` of a string is its bytes' address, of an array a tagged one of its elements, whose bytes `memcpy`, `memcmp` and `copy` read and write as those of the elements' numbers, little-endian; `T[n]` is an ordinary reference array, an embedded field `a: ...T` is a reference to its own `new T()`, which `x.a = {...v}` copies into and `{...x}` copies,
top-level declarations take a plain name, not a pattern, and the newline filter guesses 2.2 from the tokens around
a newline, so some line breaks the spec allows are rejected.
