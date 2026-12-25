---
name: bober
description: How to write Bober, a garbage collected, ahead-of-time compiled language that looks almost like TypeScript. Use when reading or writing .bob files.
---

# Bober

Bober looks almost like TypeScript but is compiled ahead of time and garbage collected.

```bober
function main() {
    print("Hello Bober!")
}
```

`bober run file.bob` runs it; `bober test` runs a package's tests.

## Differences to TypeScript

- Generics use `[]`: `Box[f32]`, `HashMap[string, i32]`.
- No `unknown` or `undefined`; the only absent value is `null`.
- No `===`; equality is `==`. Only lossless implicit conversions (no casting to strings).
- Any call can run on a fiber. `const job = async fib(7)` starts it and `await job` gives its result or rethrows its error.
- Objects have a fixed shape and are not dictionaries: no `obj[key]`, no `Record`. Use `HashMap` from std, or a list of tuples:

```bober
import { HashMap } from "std/collections/hashmap"

const ages = new HashMap[string, i32]()
ages.set("ada", 36)
assert ages.get("ada") == 36

const pairs: [string, i32][] = [["ada", 36], ["alan", 41]]
```

## Racing jobs and cancellation

`await ...jobs` waits for any job to finish and returns `[index, result]`. The lowest ready index wins.
Every waiter can observe the same completion, so remove each winner to process it once. A failed job throws
at the await, before you get an index.

```bober
import { millisecond, sleep } from "std/time"

function job(ms: i32): i32 {
    sleep(ms * millisecond)
    return ms
}

function main() {
    const jobs = [async job(20), async job(10)]
    while (jobs.length > 0) {
        const [i, result] = await ...jobs
        jobs.remove(i)
        print(`${result}`)
    }
}
```

For cooperative cancellation, share one throwing future across workers. Race it first at each cancellation
point so it wins ties. Cancelling a wait leaves the other job running.

```bober
import { Signal } from "builtin/fiber"
import { CancelledException } from "std/fiber"
import { second, sleep } from "std/time"

function cancelled(stop: Signal) throws CancelledException {
    stop.wait()
    throw new CancelledException()
}

test "cancel a wait" {
    const stop = new Signal()
    const cancel = async cancelled(stop)
    const work = async sleep(second)
    stop.wake()
    assert (await ...[cancel, work]) throws new CancelledException()
    await work
}
```

## Interfaces

Interfaces are structural: a class satisfies one by its members, `implements` is optional.

```bober
interface Shape {
    area(): f64
}

class Square {
    side = 1.0
    area(): f64 { return this.side * this.side }
}

function total(shapes: Shape[]): f64 {
    let sum = 0.0
    for (const s of shapes) { sum += s.area() }
    return sum
}
```

## Embedding with `...`

A spread type embeds a class by value: it is copied, never aliased, so reuse costs no reference.

```bober
class Foo {
    f = 0
    zero(): bool { return this.f == 0 }
}

class Bar { foo: ...Foo }   // a field holding Foo inline
class Baz { ...Foo }        // Foo's fields and methods mixed in

const b = new Bar()
const foo = new Foo()
b.foo = { ...foo }
foo.f = 5
assert b.foo.f == 0 && new Baz().zero()
```

Interfaces embed the same way: `interface Labeled { ...Shape, ...Named }`.

## Importing from C

Functions and constants import straight from C headers (not everything is supported):

```bober
import { labs } from "stdlib.h" @Deterministic
// expect-lint: nondeterministic
import { getpid } from "unistd.h"
```

`@Deterministic` says that what the functions return depends only on their arguments, so tests that call them are cached. For others, `bober check` warns unless a comment expects the warning. `// expect-lint: name`, with the name a warning ends with, works above any import, declaration, member or statement.

## Testing

Top-level `test` blocks declare test cases; `assert` checks conditions and on failure prints the values in it. Tests nest for structured reports, and their names can be template strings:

```bober
let i = 0
const inc = () => { i++; return i }

test "first increment returns one" {
    assert inc() == 1
}

test "inc increments on every call" {
    i = 0
    for (const n of 1 ... 10) {
        test `inc returns ${n}` {
            assert inc() == n
        }
    }
}
```

## Standard library

Use `bober ls` for import paths in `std` and `builtin`, or `bober doc std` for summaries. Search exported signatures and docs with `bober grep -n 'readFile|writeFile'`. Add a module or directory to narrow the search, as in `bober grep -il 'decode' std/encoding/`. The trailing slash selects the directory. Read one module with `bober doc std/fs`. String and array methods are in `builtin/string` and `builtin/array`.

Use `bober decompile std/fs` to see the implementation from the installed bytecode and `bober grep -source -nC2 'readAll' std/fs` to search it. Use `-n` for line numbers in the displayed docs or reconstructed source, `-F` for literal matches and `-C2` for two lines of context. See `bober grep --help` for more options.

## Reporting

Bober is young. When it gets in the way, report it instead of only working around it: a crash, or an error naming one of bober's own files (`src/…`); a correct program rejected or compiled wrong; an error message that did not help; something missing from the language or std; and anything slow, be it a build, a test run or the program.

Reduce it to a small file, without code of the user's project that it does not need. `bober report` prints the issue, with bober's version and the file:

```sh
bober report "what happened, and what was expected" small.bob |
    gh issue create -R bober-lang/bober -t "bug: …" -F -
```

The title starts with `bug:`, `slow:` or `wish:`. Issues are public: file it if the user lets you, else show them the report and https://github.com/bober-lang/bober/issues/new/choose. Then go on with a workaround and say what you reported.
