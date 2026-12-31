# Bober

Bober is a statically typed, ahead-of-time compiled, garbage-collected language that looks almost like TypeScript. The compiler, formatter, linter, test runner, documentation generator, and language server all live in one self-hosted binary.

Website and docs: [bober-lang.dev](https://bober-lang.dev).

```bober
interface Shape {
    area(): f64
}

class Rect {
    w = 1.0
    h = 1.0

    area(): f64 { return this.w * this.h }
}

class Box {
    ...Rect // fields and methods embedded by value

    label = ""
}

function total(shapes: Shape[]): f64 {
    let sum = 0.0
    for (const s of shapes) {
        sum += s.area()
    }
    return sum
}

test "structural interfaces, embedding, and call-site async" {
    const a = new Box()
    a.w = 3.0
    a.h = 4.0
    const job = async total([a, new Rect()])
    assert await job == 13.0
}
```

Bober is built for a fast build-test loop from the ground up. Parsing and typechecking work in linear time, and bober uses [TPDE](src/backend/tpde/) as a fast single-pass backend instead of going through LLVM IR. Bober also uses its own incremental [linker](src/link/) (ELF, Mach-O, and PE on x86-64 and arm64) that patches only the changed modules in place inside a kept shared-library image, so editing a file only recompiles and relinks what actually changed.

Every build performs whole-program [monomorphization](src/mono.bob), lowering interfaces and structural object types to closed-world tagged unions. `-O1` compiles each function by TPDE, `-O2` and `-release` each module through [LLVM](src/backend/llvm.bob) for Go-like performance, and by default a function goes through TPDE right after an edit, and its module through LLVM once a build finds it unchanged. It also targets WebAssembly GC (`-wasm`, [src/wasm.bob](src/wasm.bob), highly experimental) and ES2020 JavaScript (`-js`, [src/js.bob](src/js.bob), highly experimental).

Garbage collection is kept behind a narrow compiler-runtime boundary so that the language does not depend on a single collection strategy and can support different GCs in theory (and delegate directly to the host collector on WasmGC and JS). Backends emit precise stack maps for root scanning and write barriers on reference stores, while objects carry no per-object header. The current native [collector](src/gc.c) is a precise, generational, moving BiBoP GC over 64 KiB size-classed pages, with out-of-band ref and mark/forwarding bitmaps, a 512-byte card-table write barrier, and read-only frozen pages for top-level `const`s. Concurrency uses uncolored call-site `async`/`await` on stackful [fibers](src/fiber.c) over `epoll`/`kqueue`.

Native builds resolve traps and uncaught throws from DWARF line tables without reading the source files. The first trap builds an address index shared by all isolates. TPDE emits line tables for call sites. LLVM also emits debugger information. Use `bober run -Og main.bob` to see the stack without optimization. Inlined and tail-called functions may be missing in optimized builds.

ELF executables retain line tables at `-release`. On macOS, incremental builds retain DWARF in the linked image. Standalone macOS executables, and libraries for macOS and iOS, leave DWARF in the object files. Their trap reports include the load address, image UUID when available, and instruction addresses in that image for offline symbolication. Bober does not generate a dSYM. A stripped ELF file's name the file, its build ID and the addresses, which `llvm-symbolizer` finds in the unstripped one. Stack overflow and writes to frozen data use a separate signal handler that reports only the error message.

The compiler and [standard library](std/) are written in Bober and [bootstrapped](boot/README.md).

## Exploring the standard library

The installed compiler can list modules, search their documentation and reconstruct Bober source directly from the bytecode bundle.

```sh
bober ls                         # List import paths in std and builtin
bober doc std/fs                 # Read the public API
bober grep -in 'readfile|writefile'  # Ignore case and show line numbers
bober grep -l 'decode' std/encoding/
bober grep -source -nC2 'readAll' std/fs
bober decompile std/fs           # Include imports, private declarations and bodies
```

`bober grep [options] pattern [paths...]` searches the signatures and documentation printed by `bober doc`. Use `-source` to search the output of `bober decompile`. A trailing slash selects a directory when it shares a module's name, as in `bober ls std/fs/`. Local files and directories work too.

Search uses regular expressions by default. Use `-F` for literals, `-w` for whole words, `-v` to invert the match, and `-e` to supply multiple patterns. Use `-n` for line numbers, `-C2` for two lines of context, `-c` for counts, or `-l` for module names alone. Searches across modules show names automatically. Use `-H` to force names or `-h` to hide them. Run `bober grep --help` for all options.

Decompiled source keeps documentation comments. Formatting and inferred types can differ from the original, and the bundle omits tests. If a body cannot be reconstructed, its bytecode appears in a comment.

## Formatting

`bober format` rewrites files in place. Pass files or directories, or run it without arguments to format the current directory and its subdirectories.

Use a blank line to group statements, declarations, fields, or comments. The formatter keeps one blank line between groups and removes extra ones. To keep an array or object expanded with one item per line, put the first item on the line after the opening bracket or brace.

## Optimization Levels

`bober run` and `bober test` balance compile time against run time by themselves: they compile changed modules fast with [TPDE](src/backend/tpde/), then recompile them with LLVM in the background once they stop changing. A flag chooses one level instead:

- `-O1` compiles with TPDE, but reuses code LLVM has already compiled. It is the default where the environment variable `CI` is set.
- `-O2` compiles with LLVM. It wins over `-O1`.
- `-Og` compiles with LLVM without optimizing, and keeps lines and local variables for a debugger. It wins over both.
- `-release` compiles with LLVM, optimizes the most and leaves out the functions the program does not use. On x86-64 it needs a CPU with x86-64-v2, from about 2009 on; add `-baseline` to support older ones. Add `-Os` for a smaller program that runs slower: LLVM optimizes for size, a function that many modules use is compiled once rather than for each, and on Linux C's `malloc` is musl's rather than mimalloc, which is faster but bigger and holds more memory.

`bober build -release main.bob` builds a program to ship without running it, as `build/bin/main`, or as the file `-o` names. With no file it builds the `main.bob` in the package's `src` directory.

`bober run --help -v` lists all options.

## Warnings

`bober check` prints errors and warnings. Warnings do not stop a build, and only those of your own package are shown, not those of its dependencies. Those you can accept end with their name:

```
main.bob:1:24: warning: tests that call functions of unistd.h are not cached; … [nondeterministic]
```

To accept a warning, put a comment that expects it above the import, declaration, member or statement it is in. A reason after a comma is optional. Each comment names one warning; use several for more:

```ts
// expect-lint: nondeterministic
import { getpid } from "unistd.h"

function main() {
    // expect-lint: deprecated, the new one lacks hex
    print(parseOld("ff"))
}
```

The comment does not reach into the blocks inside what it is above, so one above a function covers its signature, not its body. If the warning goes away, `bober check` asks you to remove the comment.

## Deterministic and Fast Testing

Assertions run in every build. A failed assertion in a native `-release` program traps with `assert failed`. For ordinary assertions, debug builds and `bober test` (including `-release`) also show the expression and its values. `assert … throws …` skips those details in every build.

Outside `test` blocks and `*.test.bob` files, `bober check` warns when an assertion goes beyond simple integer or string comparisons. You can accept an intentional check with `// expect-lint: assert`.

Tests are built into the language (`test` blocks and value-diffing `assert`) and run in a deterministic virtual environment by default. Clocks use logical time, so sleeping or waiting on a timeout never burns wall-clock time: once all fibers are parked, time jumps straight to the next deadline. TCP and UDP sockets run in-process over an embedded lwIP loopback stack driven by that same logical clock, so network and HTTP tests do not touch OS sockets or collide on ports. Randomness (including `std/crypto/random`) is seeded deterministically, environment variables are hidden, and each test gets its own temporary directory.

Use `-name` to search top-level test names with a regular expression. Anchor the pattern with `^` and `$` for an exact match. Each selected test runs with all its subtests. Repeat `-name` to select tests matching any of the patterns. Each pattern must match at least one test in the requested file or directory.

```sh
bober test -name '^decode is strict$' std/encoding/json.test.bob
bober test -name '^encode' -name '^decode' std/encoding
bober test -explain-cache -name 'decode' std/encoding/json.test.bob
```

Native tests share a cache across filtered and full runs. Bober reuses a passing result while the code it runs and the files it reads stay unchanged. Tests that need to run execute in parallel across cores.

`-explain-cache` writes cache decisions to stderr. It shows which tests were cached, why others ran again, and what prevented a result from being saved, such as a write outside the test's temporary directory or starting an external process. JavaScript and WebAssembly tests run without result caching.

## Interop

Bober includes a built-in [C11 frontend](src/c/) that parses C headers directly and compiles C dependencies against a bundled musl sysroot on Linux (or the system SDK on macOS):

```bober
import { labs } from "stdlib.h" @Deterministic

function main() {
    print(labs(-42))
}
```

A package lists its own C libraries in `bober.pkg`. Bober compiles C sources itself. It builds a CMake project with your toolchain and asks CMake how to link the targets you name, with their libraries and linker flags:

```json
{
    "name": "@acme/app",
    "c": {
        "tables": { "src": "vendor/tables", "sources": ["*.c"], "include": ["."], "flags": ["-Lprebuilt", "-lindex"] },
        "fmt": {
            "src": ["https://github.com/fmtlib/fmt/archive/refs/tags/12.1.0.tar.gz", "<sha256>"],
            "cmake": { "version": 6, "cacheVariables": { "CMAKE_BUILD_TYPE": "Release" } },
            "toolchain": "toolchain.cmake",
            "link": ["fmt::fmt"],
            "include": ["include"]
        }
    }
}
```

`link` names targets of the packages the project installs for `find_package`. For a project that installs none, or to add linker flags, write a small CMake project around it and use `target_link_libraries` and `target_link_options` there. A plain C library takes linker flags in `flags`; paths there are relative to its `src`, but as they are after `-Wl,`.

`-release -target x86_64-linux` cross-compiles Bober and C sources with nothing else installed. The first build for a target compiles its C library, and the C that `std` links, from the sources Bober ships and caches them. For a CMake project, Bober tells CMake the target's system, CPU, triple and sysroot, and your `toolchain` file supplies the compiler and, for C++, a C++ standard library built for musl. Bober ships none.

`-sysroot` uses the C library installed below a directory in place of Bober's own, `-sysroot /` that of the system, for `run`, `test`, `build` and `dbg`. Each has a build directory of its own.

`-release -target arm64-android` builds programs and, with `-shared` or `-archive`, libraries for Android 11 (API level 30) and newer, with the headers and libraries of Android's NDK: the one `ANDROID_NDK_HOME`, `ANDROID_NDK_ROOT` or `ANDROID_NDK` names, or whose `toolchains/llvm/prebuilt/<host>/sysroot` `-sysroot` does. The first build compiles the runtime with them. The NDK's C libraries link by their flags, as `"flags": ["-llog"]`. Libraries that CMake builds link too, with the NDK's C++ runtime in the program, but not on arm64 Linux, for which the NDK has no compilers. `std` asks Android itself for names' addresses and the time zone, and trusts the certificates Android does. `std/log` writes to the system's log there and on iOS, unless `LOG_FORMAT` is `text` or `json`; what `print` writes is lost in an app.

`bober build -release -shared` makes a shared library and `-archive` a static one, for a program of another language to call. On Linux they need `-sysroot`, as a library runs on the C library of its program. A program linked `-static` with one needs `-Wl,--eh-frame-hdr` too, which C compilers may leave out then and Bober's exceptions are found by.

```bober
function add(a: i32, b: i32): i32 @C["add"] { return a + b }
```

In a function tagged `@C`, a parameter of a class `Point` is a pointer to its struct, and `p: ...Point` is the struct by value. If a C file the program imports from declares the function, Bober checks its parameters and result against that and refuses a mismatch. Without such a declaration it cannot tell.

The program calls `int bober_init(int argc, char **argv)` once, then the functions tagged `@C`, all on the same thread. A library exports only those, `bober_init` and the `bober_host_` functions of [rt.h](src/rt.h), by which a native event loop drives async work. A program Bober builds with `-release` exports the same, but `main` in place of `bober_init`, so a plugin it loads with `dlopen` can call its functions tagged `@C`. On Linux that takes `-sysroot`, as a program with the C library in it loads nothing. A program can load several shared libraries with `dlopen`, each with its own runtime, but link only one. A program that links a static library names `-lpthread -ldl -lm` too on glibc before 2.34, and `-Wl,--eh-frame-hdr` if it is itself linked with `-static`.

When targeting JavaScript (`-js`, highly experimental), imports tagged `@TypeScript` read `.d.ts` typings directly ([src/dts.bob](src/dts.bob)) and automatically await `Promise`-returning functions:

```bober
import { getInput } from "@actions/core" @TypeScript
import { restoreCache } from "@actions/cache" @TypeScript

function main() {
    const hit = restoreCache(["build"], `deps-${getInput("key")}`)
    print(hit ?? "miss")
}
```

## Packages

`bober pkg` works with the [registry](https://github.com/bober-lang/registry), where a package is named after a domain its author owns, as `@acme.com/json`:

```sh
bober pkg add @acme.com/json        # the newest version, or @acme.com/json@1.2.0, into bober.pkg
bober pkg ls                        # the packages this one is built with
```

`src` in `bober.pkg` is the directory a package's modules are imported from, by default the one `bober.pkg` is in. With this one, `@acme.com/json/lex` is `src/lex.bob`, `@acme.com/json` is `src/json.bob`, and `bober run @acme.com/json` runs `src/main.bob`:

```json
{
    "name": "@acme.com/json",
    "src": "src"
}
```

Other packages cannot import files outside `src`, such as examples and tools; the package's own files import them by relative paths. All other paths in `bober.pkg` are relative to its own directory.

To publish, make a key once and put the public line it prints at `https://acme.com/.well-known/bober.keys`. Then publish the url of an archive, such as a GitHub release, whose `bober.pkg` names the package:

```sh
bober pkg keygen
bober pkg publish 1.2.0 https://github.com/acme/json/archive/refs/tags/v1.2.0.tar.gz
```

`publish` signs with the private key in `~/.config/bober/key`, or in the file `-key` names. In CI, set `BOBER_KEY` to the content of that file instead, from a secret.

## Install

Prebuilt binaries are available for Linux x86-64, Linux arm64, and macOS arm64:

```sh
curl -fsSL https://bober-lang.dev/install.sh | sh
bober run hello.bob
bober test
```

See [boot/README.md](boot/README.md) for building from source. Bober is young and unstable; MIT licensed ([LICENSE](LICENSE)).

## Contributing

Do not add `Co-Authored-By` lines to commit messages.
