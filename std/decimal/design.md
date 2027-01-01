# std/decimal

Finite decimal arithmetic on native targets, backed by libmpdec. Arithmetic defaults to
**34 significant digits, ties to even**. Pass a `Context` as the last argument to change
that rule for one operation.

```bober
import { Context, parse } from "std/decimal"

test "split a bill" {
    const total = parse("19.95").mul(parse("3"))
    assert total.toString() == "59.85"

    const half = total.div(parse("2"))
    assert half.toString() == "29.925"
    assert half.round(2).toString() == "29.92"

    const halfUp = new Context(34, "halfUp")
    assert half.round(2, halfUp).toString() == "29.93"
}
```

## Precision and rounding

`parse` and `fromInt` are exact. A decimal holds a sign, an integer coefficient and
a power of ten. Both `1.20` and `1.2` keep their exponents. A value carries no context.
`Decimal` and `Context` are immutable. Fibers can safely share the same operands.

The default precision is that of decimal128, with libmpdec's wider exponent range.
`add`, `sub`, `mul` and `div` each round once, using the full input coefficients.
At precision 34, adding 1 to `1E+34` leaves its numeric value unchanged. At precision 35
the sum ends in 1. Squaring a 1,000-digit integer with `new Context(2000, "exact")`
can produce all 2,000 digits. The caller chooses precision in advance.

```bober
test "a context applies only to the call that takes it" {
    const third = parse("1").div(parse("3"), new Context(3))
    assert third.toString() == "0.333"
    assert third.add(parse("0.0004")).toString() == "0.3334"
}
```

`round(places)` sets the exponent to `-places`. It can add trailing zeros. Negative places
round to tens, hundreds and so on. The rounded coefficient must fit the context. For example,
`999.995` to two places gives `1000.00`, which needs six digits. Precision five gives a range error.

`x.div(y).round(2)` requests two separate roundings. Dividing 12451 by 10000 at precision four
gives `1.245`, which rounds to `1.24`. Rounding the exact quotient `1.2451` directly to cents
gives `1.25`.

The three half modes round to nearest. At a tie, `halfEven` picks the even last digit,
`halfUp` goes away from zero and `halfDown` goes toward zero. `up` and `down` always go
away from and toward zero respectively. `ceiling` goes toward positive infinity and
`floor` toward negative infinity.

Use `new Context(34, "exact")` to reject any loss of numeric value. Dropping a trailing
zero from `1.230` to get `1.23` succeeds. Rounding `1.231` to two places and dividing 1 by 3
both throw. The bridge checks `MPD_Inexact` separately from `MPD_Rounded`.

## Values and errors

- `parse` accepts a whole ASCII decimal with an optional sign, optional point, at least one
  digit across both sides of the point, and an optional `e` or `E` followed by a signed or
  unsigned integer. Whitespace, separators, embedded NUL, infinities and NaNs give a
  `ParseError` with kind `"syntax"` at the offending byte or end. A `"range"` error points
  at the start of the offending coefficient or exponent.
- Input coefficients have a limit of 1,000,000 digits. Context precision ranges from 1 through
  1,000,000. The bridge uses libmpdec's maximum context exponent bounds with clamping disabled.
- `toString` preserves signed zero and significant trailing zeros. The encoding hooks use
  decimal strings, so JSON writes `"1.20"`. No conversion passes through a float.
- Use `a.compare(b) == 0` for numeric equality. It ignores trailing zeros and the sign of zero.
  Class identity and default map keys do not provide numeric equality. Comparison, `neg`,
  `abs` and formatting use all stored digits regardless of the default precision.
- Arithmetic errors throw `DecimalError` with fields `op` and `kind`. Nonzero divided by zero
  gives `"divisionByZero"`, 0/0 gives `"invalid"`, and bad precision, overflow, underflow
  or a requested scale that cannot fit gives `"range"`. These take precedence over
  `"inexact"`. Allocation failure traps. No special value escapes into Bober.

## Native storage

Each decimal owns a private Bober `u64[]` holding its exponent, digit count, sign and
base-10¹⁹ coefficient words, least significant first. The default zero shares a frozen array.
The [bridge](decimal.h) borrows operands as stack `mpd_t` views with
`MPD_STATIC | MPD_CONST_DATA` for a synchronous call. No C address survives in a decimal,
so the collector can move it between calls.

Each arithmetic operation allocates a fresh result with room for the context precision,
at least two coefficient words. Parsing sizes the array from the input digit count instead.
The bridge marks the destination `MPD_STATIC | MPD_STATIC_DATA` and calls the quiet
`mpd_q*` operation once with a local context and status word.

Usually libmpdec writes into the Bober array directly. Some operations need more
intermediate space, and libmpdec 4.0.1 can replace even a sufficiently large destination
for wide products. In that case the bridge copies the final coefficient back after
checking status and length. It calls `mpd_del` on both success and failure to free any
temporary storage. Formatting copies the native text into a Bober string and releases
the native allocation in `finally`.

See the [public API](../decimal.bob), [tests](../decimal.test.bob) and
[vendoring notes](../../vendor/mpdecimal/VENDORED).
