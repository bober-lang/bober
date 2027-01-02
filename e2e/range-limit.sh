# The same imported type must be checked against each build's limit, even with cached bytecode.
i=0
arms=
while [ "$i" -lt 33 ]; do
	arms="$arms${arms:+ | }$((i * 3)) ... $((i * 3 + 1))"
	i=$((i + 1))
done
echo "export type Sparse = $arms" > lib.bob
cat > main.bob <<'X'
import { sizeOf } from "builtin/mem"
import { Sparse } from "./lib"
function contains(n: u8): bool { return n instanceof Sparse }
function main() {
	const last: Sparse = 97
	print(`${last} ${sizeOf[Sparse]()} ${typeInfo[Sparse | null].members.length} ${contains(2)}`)
}
X
"$bober" run -O1 -tune ranges=64 main.bob
if "$bober" run -O1 main.bob > log 2>&1; then
	echo "accepted 33 intervals at the default limit"
	exit 1
fi
grep -q 'interval' log && grep -q '32' log || { cat log; exit 1; }
"$bober" run -O1 -tune ranges=33 main.bob
# A late bridge changes membership while preserving the size and member count.
echo "export type Sparse = ($arms) | 2" > lib.bob
"$bober" run -O1 main.bob

# The union appears only when specializing the body of this function.
cat > late.bob <<'X'
type A = 1 ... 2
type B = 4 ... 6
function report[T]() { print(typeInfo[A | T].name) }
function main() { report[B]() }
X
if "$bober" run -O1 -tune ranges=1 late.bob > log 2>&1; then
	echo "accepted an oversized range after specialization"
	exit 1
fi
grep -q '2 disjoint intervals' log || { cat log; exit 1; }
"$bober" run -O1 -tune ranges=2 late.bob

# A label is a point set. Its positive branch can use the original width or
# return the label's literal union, even with fewer interval slots than points.
cat > points.bob <<'X'
type Small = 1 ... 5
type Odd = 1 | 3 | 5
function keep(x: Small): Odd { if (x instanceof Odd) { return x }; return 1 }
function byte(x: Small): u8 { return switch (x) { case Odd: x; default: 0 } }
function main() { print(`${keep(3)} ${keep(4)} ${byte(5)} ${byte(2)}`) }
X
"$bober" run -O1 -tune ranges=1 points.bob
"$bober" run -O1 -tune ranges=3 points.bob

# A default integer point chooses the same range group even through an alias
# or a type parameter. The gap belongs to the small inferred member.
for spelling in 9 Nine 'With[9]'; do
	cat > alias.bob <<'X'
type A = 1 ... 3
type Q = 5 ... 8 as i32
type Nine = 9
type With[T] = A | T | Q
X
	if [ "$spelling" = 'With[9]' ]; then
		echo "export type Result = $spelling" >> alias.bob
	else
		echo "export type Result = A | $spelling | Q" >> alias.bob
	fi
	if "$bober" check -tune ranges=1 alias.bob > log 2>&1; then
		echo "accepted a disjoint point through $spelling"
		exit 1
	fi
	grep -q '2 disjoint intervals' log || { cat log; exit 1; }
done

# A point outside the explicitly chosen base must not move any of the smaller arms.
cat > point-base.bob <<'X'
type P = 65536
type G[T] = 1 ... 3 | 4 ... 5 as u16 | T
export type Named = 1 ... 3 | 4 ... 5 as u16 | P
export type Written = 1 ... 3 | 4 ... 5 as u16 | 65536
export type Generic = G[65536]
X
"$bober" check -tune ranges=1 point-base.bob
