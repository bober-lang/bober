# Integer and character range types

Quoted ranges such as `"a" ... "z"` denote ASCII byte codes (97 through 122, stored as u8).
This follows the existing rule for character literals in byte contexts.

```bob
type Port = 1 ... 6500
type WidePort = 1 ... 6500 as u32
type Sample = -128 ... 127 as i8
type LargeId = 9223372036854775808 ... 18446744073709551615
type DateOffset = -365 ... -1 | 1 ... 365
type Letter = "A" ... "Z" | "a" ... "z"

function connect(port: 1 ... 6500) {}
const yesterday: DateOffset = -1
const c: Letter = "b"
const today: DateOffset = 0        // error
```

A range restricts the values of an integer. A union of ranges of the same base is **one type and one
union member**. A DateOffset is the signed number itself. It has no tag, index, box or reference to
a descriptor. In `DateOffset | null` there are two alternatives. The ordinary union layout tells a
number from null. The sign of the number already tells us which interval contains it.

## Source rules

- Use the existing three ASCII dots, inclusive at both ends, as in `case` and `for`. Accept `1...6500`
  and format it as `1 ... 6500`. Keep the Unicode ellipsis out of the grammar.
- Bind `...` more tightly than `|`. Write `(1 ... 9)[]` and `x as (1 ... 9)` like other compound types.
  Reject a chained range such as `1 ... 2 ... 3`. A bare range is no new runtime expression.
- Use `as` on either integer endpoint to select the base of the whole interval. The eight choices are
  `i8`, `i16`, `i32`, `i64`, `u8`, `u16`, `u32` and `u64`. If both are annotated they must agree.
  Without an annotation, select the smallest width holding all written numeric ranges and points.
  Use an unsigned type for a nonnegative set and a signed type if any value is negative.
  For example, `1 ... 6500` takes one u16 and `-365 ... -1 | 1 ... 365` takes one i16.
  A single specified base applies to the other numeric intervals if it holds them, so
  `1 ... 5 | 9 ... 10 as u32` takes one u32. Check the mathematical value before conversion.
  Reject overflow, reversed endpoints and inferred groups that fit no integer type.
- Two quoted endpoints are single ASCII characters after escape decoding, with base u8. Both quote
  styles work. Reject empty, multi-character and non-ASCII bounds, floats and mixed endpoint kinds.
- Endpoints are literals. Read primitive annotations directly from the syntax. No evaluation of endpoint
  expressions, name resolution for bounds or general interval arithmetic is needed.
- Keep ordinary literal unions observable as today. For example, `1 | 2` still has two reflected
  members. Where a range is present, absorb same-base integer literals as points. A default
  i32 point brought in by an alias or type argument participates like a written point. For
  example, with `type Four = 4`, `1 ... 3 | Four` is the same u8 range as `1 ... 4`.
  Choose storage for the intervals before placing points. In
  `1 ... 3 | 4 ... 5 as u16 | 65536` the intervals share a u16 and the point takes a u32,
  even if a generic argument supplies the point. An ordinary
  `"a"` in a type remains a string literal, so use `"_" ... "_"` for a single byte or an existing
  u8 constant. Do not silently reinterpret string alternatives in a union.

## What counts as one type

Flatten nested unions and ordinary aliases. Classify each range by whether its base is
minimal for its values before combining inputs of equal width. An explicit annotation equal
to the inferred base has the same identity and participates in the same rule. Combine the
minimal groups if one integer type holds their values, including after generic substitution.
When a base participates in this widening, move all its intervals together. For example,
`-1 ... -1 as i8 | 5 ... 5 as i8 | 254 ... 255 as u8` occupies one i16.
A separate wider storage choice or nominally distinct type does not prevent those groups
from combining. Normalize the resulting groups by exact base into ordered disjoint closed
intervals. Drop duplicates, merge overlaps and neighbors, and preserve gaps. Check overlap
before testing adjacency so the largest endpoint cannot overflow.
Leave other alternatives, including an explicitly listed unrestricted base, under the existing
union rules. When the base is also present, testing for the range is a value test on that base.

The checker chooses storage for written intervals when it checks the declaration.
For example, with `type F = 4 ... 5 as u16`, the expression `1 ... 3 | F` uses u16
throughout. In `type G[T] = 1 ... 3 | T`, the first interval already has u8
storage before T is supplied. Substitution merges compatible minimal groups
and respects F's explicit wider storage, so `G[F]` has a u8 and a u16 member.

Separately typed ranges can include both negative values and values above the maximum i64.
No integer type holds both. In that case, normalize the inferred intervals on each side of
zero separately, choose the smallest base for each contiguous run, and group runs by base.
For example, adding a range above the maximum i64 to `-1 ... -1 | 254 ... 255` produces
three members stored as i8, u8 and u64. Grouping the first two in an alias gives the same
result. A test for that alias covers both of the corresponding tags. If the union also
lists unrestricted i16, the same test checks values on the i16 tag too.

An alias for a single normalized range records its base and values. It retains no per-arm
annotations. For example, an independent `5 ... 5 as i16` keeps its i16 tag alongside the
three members above. If an earlier declaration has already merged that point into the
i16 range containing -1 and 254 through 255, splitting that range places 5 on the u8 tag.

```bob
type Negative = -365 ... -1
type Positive = 1 ... 365
type A = Positive | (Negative | Positive)   // same as DateOffset
type B = A | 0                             // -365 ... 365
type C = 8 ... 9 | 1 ... 4 | 4 ... 7       // 1 ... 9
type D = A | string | null                 // three members
```

Keep a single-point range as a range. This way `1 ... 1 | 3 ... 3` is one member even through
aliases. A range set has its own exact identity, even where an old literal union accepts the same
values. Allow assignment both ways when the sets are equal. For example, `1 ... 3` stores a u8
and `1 | 2 | 3` stores an i32. They can be assigned to each other, and a switch over the range
can use a type alias for `1 | 2` alongside `case 3`. A mixed union still distinguishes integer
tags. Keep mutable containers invariant.

## Checking and execution

| Operation | Rule |
| --- | --- |
| Constant into a range | Accept exactly members, including endpoints. Apply existing contextual ASCII conversion for a byte. Use literal priority for matching constants in a mixed union. |
| Range into another range | Require full inclusion, including holes, before converting to the target base. A literal union can cover a range collectively. |
| Range into a number | Use its base and existing widening rules. Arithmetic yields the ordinary numeric result. A write back must fit again. |
| General integer into a range | Require proof or an explicit checked cast. Evaluate once and test the original mathematical value before any truncation or sign change. Trap on failure. |
| `x instanceof DateOffset` | For a standalone integer, compare in the source domain. In a mixed union, first select the matching base. Narrow the true branch to the intersection. Remove only values proved absent on the false branch. |
| `switch` | Match cases in source order. Combine coverage from compatible point, range and type labels. A switch on DateOffset covering both intervals is exhaustive. Leaving out -1 fails. Covering 0 is unnecessary. |
| Default initialization | Follow literal types. Require an initializer even if the set contains zero. Nullable unions still default to null. |
| Generics | Preserve exact ranges through substitution and explicit type arguments. For an integer constant parameter constrained by a range, require a single member as the argument. |
| Reflection | Report a set as one restricted integer with kind `"int"`, the base width, a canonical name and no `.value`. Its own `.members` is empty. A containing union lists it once. Exact equality and type hashes include its base and intervals. |

Choose a destination range that contains the entire source set before erasing its bounds.
Prefer a matching base among those candidates, then use primitive order. If incompatible
extrema split the source across tags, assign overlapping values in that same order. Test the
original value before changing width. Type interning order cannot affect the chosen tag.
When narrowing a merged scalar back into several alternatives, partition the reachable
values by destination. Check a cast against the combined accepted values in the source
width. Only then convert to the matching tag. A primitive widening that holds the whole
source takes priority over a partial match.

Check each source member for inclusion before trying to reverse an earlier merge.
For example, two singleton ranges on different tags can each supply the same literal
result. The choice of a tag for that literal in the opposite direction does not
change which inputs are valid.

If a primitive and a restriction share a tag, a successful cast only proves that
*some* destination accepts the value. Each route must test its own accepted values.
For example, converting `1 ... 6 | u8` to `1 ... 3 as i32 | 4 ... 8 as u8` sends 5 to
u8. The route to i32 only covers 1 through 3. The same rule applies to single
literal points. Integer literal casts use the same comparisons as ranges, so the
byte 1 fails a cast to `2 | 257`. Group the destination points by their storage
type even when the target also contains `null`, strings or other alternatives.
For example, specializing `1 ... 3 | T | null` with `T = 4` stores 4 in the
merged u8 range. A cast back to `T | null` accepts 4 and null and rejects 3.
The temporary membership test leaves the reflected type and interval budget unchanged.

Only integers can enter a range by checked conversion. A cast from a float or bool
to an open numeric parameter traps if the argument turns out to be a range.
A matching unrestricted alternative, such as f64 in `Port | f64`, still accepts
its own values.

An untyped integer in a direct cast uses the same member selection as an
assignment. For example, `4294967295 as (0 ... 4294967295)` takes the u32
width of the range without first requiring the literal to fit i32.

A membership test on a generic union keeps the alternatives on both sides until specialization.
For example, given `A = -10 ... -1` and `B = 1 ... 200`, a parameter of type `A | T` uses i16
when T is B. An `instanceof i8` guard still recognizes the original A values. Translate only
the values that match the original guard onto the new tag. A compound guard such as
`instanceof (A | T)` tests those alternatives independently. Reapplying storage inference
to the test itself could turn it into a test for a different tag.
The same rule applies when an alternative already used the new tag. If the original
union also contained `-3 ... -3 as i16`, an `instanceof i16` guard matches only -3
after merging A and B into i16. It cannot admit 200 into the branch for -3.

A type set admitting a distinct range through its primitive base also grants that
view to a successful tag test and the corresponding narrowed read. The nominal
tag remains observable outside that constraint. Split a range label within each
substituted argument before projecting its matches onto the enclosing union.

A literal label proves only its reachable points, independent of the configured interval
limit. Within the successful branch the value retains its original width. A read can also
be assigned to a literal set covering those points. An unchanged local `const` copy keeps
that proof. A further guard can remove more points. A switch records the surviving points
on the read before joining the results of the cases.

Prove narrowing from membership and existing equality tests. General inequalities such as
`x > 0` need no new arithmetic solver. When a complement cannot be expressed safely, retain
the original type. Guard every path that can introduce a restricted value, including casts
through generic parameters, fields and unions. An erased storage type alone never proves membership.

## Where ranges meet other features

- A writable array keeps its element restriction through generic type-set guards.
  For `type R = 1 ... 3`, an `R[]` cannot supply a `u8[]` view. The view could write 0
  directly or escape to a caller. A constraint listing `R[]` can accept that array.
- An interface field keeps its declared range through embedding, a type argument and reflection.
  A method accepting `Offset` must accept every value in it. A method returning `Offset` must
  guarantee a member. A writable view must also respect the original field’s restriction on writes.
  A readonly view may widen the field. When the view is used to obtain a writable
  alias, check the original field before storing. Include every integer alternative
  in that check. For example, an i64 view can write 50 into `1 ... 3 | i32` because
  the value fits i32. A value of 4294967297 must fail before any width conversion.
  Objects with different restrictions retain distinct receiver types even when
  the fields have identical widths. This also applies to nested replacements.
  Recheck a narrowed field when an alias can change it. A guard for `{ n: 1 }`
  and a guard for `{ n: 1 ... 1 as i32 }` both describe the value at the time
  of the guard. On an object with a standalone range field, a point or interval
  label compares in the field's width, just like a direct guard on that value.
  A mixed union still selects the matching tag first.
  The two guards narrow different expressions. Given `x.n` of type `1 ... 3`,
  testing `x.n instanceof (2 ... 4 as i32)` proves that the field value lies
  in `2 ... 3`. Testing `x instanceof { n: 2 ... 4 as i32 }` gives x the
  structural view in the guard. Reads through that view have its declared
  field type, so use the direct field test when the smaller result is needed.
- A writable callback field must support both reading and replacing the callback.
  For `type R = 1 ... 3`, a function accepting every u8 can be read through a
  readonly field of type `(x: R) => void`. Replacing it with a function that only
  accepts R would break callers that pass 0. Check parameter and result types
  in both directions for writable views and validate replacements against the
  concrete field when a readonly view hides its original signature. Preserve the
  replacement's signature through assignment and destructuring. A callback already
  widened to `() => u8` cannot guarantee a result in R.
- A loop between two range values can cross a gap. Its counter has the ordinary base type, even
  with distinct endpoints. A generic counter that must remain of type T checks each iteration.
- Integer parameters constrained by a range accept constants across its entire domain. A range can
  constrain a fixed-array length when all its values lie between 0 and 2147483647 inclusive.
- An ordinary alias shares the normalized type. A generic alias such as
  `type Maybe[T] = Before | T | null` normalizes again when T is supplied. With After as T,
  reflection sees the same type as `Offset | null` when Offset is the union of Before and After.
- A range can be the base of an `@Distinct` type. With `type Days @Distinct = Offset`,
  constants still have to fit Offset. Days occupies one integer. Its reflected base is Offset.
  Another declaration Hours with that same base retains a separate identity, as do different
  instantiations of a generic distinct alias. A union of Days and Hours therefore needs an
  ordinary tag. An untyped constant that could select either needs an explicit choice.
- Reflecting a field through `Slot[Offset].value.type` recovers the restriction. Type equality
  and hashes agree for equivalent sets across modules, including bytecode imports. Filling a
  gap changes the type even though storage stays the same.

## Parsing without speculation

Bober parses types as expressions. In [parse.bob](parse.bob), keep a binary `...` node and
give it a binding power just above `|` in the shared precedence loop. The checker already knows
when it needs a type. No parser query to the symbol table, scan ahead for a closing bracket, or
retry as a different grammar is needed.

Preserve two existing boundaries.

1. `Parser.range` owns the outer separator in a loop or case. Suppress the new infix at that
   expression depth while parsing those bounds, including binary operands at the same depth.
   Nested parentheses and generic arguments start a fresh expression context. In particular
   `for (const i of a | b ... n - 1)` still starts at `a | b`.
2. A leading `...` on a new line can open a spread or embedded member. Require an infix type
   separator on the same line as the lower bound. Wrap long unions at `|`. Keep prefix spread,
   rest, embedding, `await ...` and the existing loop and case newline rules intact.

## Linear work and storage

- Visit a maximal union expression once with an explicit stack. Walk through parentheses and
  resolved union members. Group endpoints by the eight primitive integer bases. Keep other
  alternatives on the normal union path. Never make a growing sequence of prefix types in
  [check.bob](check.bob) or concatenate prefix lists in [lower.bob](lower.bob). Preserve source
  positions and leaf annotations for diagnostics, the language server and spelling.
- For k input intervals, order by lower bound using eight byte-wise radix passes over ordered
  64-bit keys. The keys use signed order. For u64, flip the sign bit on entry and exit, mapping zero
  to the signed minimum and the largest unsigned value to the signed maximum. Follow with
  one coalescing scan. Skip sorting for ordered input. Time and scratch space are O(k) even for reversed input. One interval spanning all
  of u64 costs the same as one spanning two values. Use the existing structural type interner
  once for the result. The checker stores immutable endpoints on the type. Bytecode interns
  the same keys in a dedicated pool.
- Reuse the interned identity for aliases and equality. Check a point against the ordered bounds
  with binary search over the disjoint pairs. Seek to the first possible overlap before
  sweeping inclusion and intersection. A singleton label against L disjoint intervals costs
  O(log L) even near the last interval. Difference uses a two-cursor sweep. Accumulate switch
  labels once and normalize coverage once per base.
- Emit immediate comparisons only where membership has to be proved at runtime. Use two
  comparisons for an interval and a balanced decision tree for many intervals. There is no
  table lookup, helper call or work per represented value. A proved assignment is a scalar copy.

### What the linear guarantee covers

The scan above is linear in syntax plus interval data consumed. That alone cannot guarantee
linear time in source bytes for arbitrary alias reuse. For example, each `A_i = A_previous | R_i`
can copy a longer list even though each line adds one disjoint range. Measuring only one long
union would miss this.

The default limit is **32 disjoint intervals per base after merging**. Count only the final
normalized set. Parenthesized subexpressions, duplicates and intermediate prefixes do not
consume extra slots. For example, 33 intervals separated by single missing values fit when the
last arm fills one gap. Each named declaration has to fit on its own. Check again after generic
substitution. A mixed union can hold 32 i32 intervals and 32 u8 intervals as two members.
Switch labels do not consume slots. Report the interval count and active limit when a completed
type exceeds it. Never discard holes or fall back to tagging intervals.

To allow up to 64 intervals, use `-tune ranges=64`. The setting uses [Tune](emit.bob) and the existing option
decoder in [bober.bob](bober.bob). The limit applies during checking and specialization. It
affects which programs compile, so hashing it only into optimized output is insufficient.
Checked modules and test results are keyed by the active limit. A build at 64 must never let a
later default build accept 33 intervals. The override changes neither type identity nor layout.

For any fixed limit L, combining checked aliases consumes at most L intervals per referenced
range set. With k such references this bounds their extra work by O(kL), linear in k for
fixed L. Keep the batch algorithm for arbitrary numbers of written arms.


## Verification

The parser, formatter, checker, lowering and specialization suites include tests named
`range types`. The bytecode tests cover canonicalization, hashing and round trips.
[Interval tests](bc/interval.test.bob) compare the set operations against exhaustive small domains.

Run both integration fixtures with a compiler built from the current tree.

```sh
build/bin/bober build -release -o build/bin/bober-ranges src/bober.bob
e2e/run.sh build/bin/bober-ranges ranges
e2e/run.sh build/bin/bober-ranges range-limit
```

[The runtime fixture](../e2e/ranges.sh) checks scalar storage, generic interfaces, nominal dispatch,
reflection, type hashes and checked casts across modules. [The limit fixture](../e2e/range-limit.sh)
changes the limit across cached builds, bridges a gap and checks a union formed in a generic body.
