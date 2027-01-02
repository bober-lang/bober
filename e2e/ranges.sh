# Exercise exact type identity, generic specialization and the scalar layout in the same program.
cat > lib.bob <<'X'
export type Before = -7 ... -1 as i32
export type After = 1 ... 7 as i32
export type Offset = Before | After
export type Past = -365 ... -1
export type FutureDays = 1 ... 365
export type Letter = "A" ... "Z" | "a" ... "z"
export type High = 9223372036854775808 ... 18446744073709551615
export type Id @Distinct = High
export type Port = 1 ... 65535 as u16
export type Days @Distinct = Offset
export type Hours @Distinct = Offset
export interface Slot[T] { value: T }
export function get[T](s: Slot[T]): T { return s.value }
X
cat > ranges.bob <<'X'
import { sizeOf } from "builtin/mem"
import { typeHash } from "builtin/type"
import { After, Before, Days, FutureDays, High, Hours, Id, Letter, Offset, Past, Port, Slot, get } from "./lib"

type Same = After | (-7 ... -3 | -2 ... -1) | Before
type Maybe[T] = Before | T | null
type Filled = Offset | 0
type DateOffset[T] = Past | T

function sign(d: Offset): i32 {
	return switch (d) { case -7 ... -1: -1; case 1 ... 7: 1 }
}

function unit(v: Days | Hours): string {
	return switch (v) { case Days: "days"; case Hours: "hours" }
}

test "aliases agree across a generic interface and preserve scalar storage" {
	const slot: Slot[Same] = { value: -7 }
	assert sign(get[Offset](slot)) == -1
	slot.value = 7
	assert sign(get[Offset](slot)) == 1
	const c: Slot[Letter] = { value: "b" }
	assert get[Letter](c) == 98
	assert sizeOf[Offset]() == sizeOf[i32]() && sizeOf[Letter]() == sizeOf[u8]()
	assert sizeOf[Maybe[After]]() == sizeOf[i32 | null]()
	assert sizeOf[1 ... 6500]() == 2 && sizeOf[1 ... 6500 as u32]() == 4
	assert sizeOf[DateOffset[FutureDays]]() == 2
	assert typeInfo[DateOffset[FutureDays]] == typeInfo[-365 ... -1 | 1 ... 365]
	assert typeHash[DateOffset[FutureDays]]() == typeHash[Past | FutureDays]()
}

test "reflection and hashing use the normalized set after substitution" {
	assert typeInfo[Offset] == typeInfo[Same] && typeHash[Offset]() == typeHash[Same]()
	assert typeInfo[Offset] != typeInfo[Filled] && typeHash[Offset]() != typeHash[Filled]()
	assert typeInfo[Offset] != typeInfo[i32] && typeInfo[Letter] != typeInfo[u8]
	assert typeInfo[Offset].kind == "int" && typeInfo[Offset].bits == 32
	assert typeInfo[Letter].kind == "int" && typeInfo[Letter].bits == 8
	assert Slot[Same].value.type == Offset && Slot[Letter].value.type == Letter
	assert typeInfo[Offset].members.length == 0 && typeInfo[Maybe[After]].members.length == 2
	assert typeInfo[Maybe[After]] == typeInfo[Offset | null]
	assert typeInfo[1 | 2].members.length == 2
}

test "wide aliases preserve scalar storage and exact identity across modules" {
	type SameHigh = 9223372036854775808 ... 9223372036854775809 as u64 | 9223372036854775810 ... 18446744073709551615
	const slot: Slot[Id] = { value: 18446744073709551615 }
	assert (get(slot) as u64) == 18446744073709551615
	assert typeInfo[Id].base == High && typeInfo[High] == typeInfo[SameHigh]
	assert typeHash[High]() == typeHash[SameHigh]() && typeHash[Port]() == typeHash[1 ... 65535]()
	assert typeInfo[High].name == "9223372036854775808 ... 18446744073709551615 as u64"
	assert sizeOf[High]() == 8 && sizeOf[Id]() == 8 && sizeOf[Port]() == 2
	assert sizeOf[-1 ... 1 as i8]() == 1 && sizeOf[-1 ... 1 as i16]() == 2
	assert sizeOf[0 ... 4294967295 as u32]() == 4 && sizeOf[-9223372036854775808 ... 0]() == 8
}

test "distinct ranges keep nominal tags only when combined" {
	const days: Days = 1
	const hours: Hours = 1
	assert unit(days) == "days" && unit(hours) == "hours"
	assert sizeOf[Days]() == sizeOf[i32]()
	assert typeInfo[Days].base == Offset && typeInfo[Hours].base == Offset
	assert typeInfo[Days | Hours | Offset].members.length == 3
	assert typeInfo[Days] != typeInfo[Hours]
}

function contains(n: i32): bool { return n instanceof Offset }

test "membership preserves holes after the type is erased for storage" {
	assert contains(-7) && contains(7) && contains(-1) && contains(1)
	assert !contains(-8) && !contains(0) && !contains(8)
}
function mixed(n: i32 | string | u8): Offset | null {
	if (n instanceof Offset) { return n }
	return null
}

function checked(n: i64): Letter { return n as Letter }
function narrow(n: i32): Offset { return n as Offset }
function cast[T](n: i32 | T): T { return n as T }
function throughGeneric(n: i32): Offset { return cast[Offset](n) }
function toDays(n: i32): Days { return n as Days }
function byValue(n: Offset | i32): bool { return n instanceof Offset }

test "mixed unions select the base before checking membership" {
	assert mixed("a") == null && mixed(0) == null
	assert mixed(2 as u8) == null && mixed(2) == 2
	assert byValue(7) && !byValue(0)
	assert throughGeneric(-7) == -7
	assert (toDays(7) as Offset) == 7
}

test "checked casts precede narrowing and evaluate the source once" {
	let calls = 0
	const next = (): i64 => { calls++; return 65 }
	const x = next() as Letter
	assert x == 65 && calls == 1
	assert checked(122) == 122
	let traps = 0
	try { await spawn checked(321) } catch (e: Trap) { traps++ }
	try { await spawn checked(-191) } catch (e: Trap) { traps++ }
	try { await spawn narrow(0) } catch (e: Trap) { traps++ }
	try { await spawn throughGeneric(8) } catch (e: Trap) { traps++ }
	try { await spawn toDays(0) } catch (e: Trap) { traps++ }
	assert traps == 5
}

interface Signed extends i32 | i64 {}
function zero[T extends Signed](): T { return 0 as T }
function twice[T extends Signed](n: T): T { return n + n }
function none(): Offset { return zero[Offset]() }
function double(n: Offset): Offset { return twice[Offset](n) }
function classify(n: Days): bool {
	return switch (n) { case -7 ... -1: false; case 1 ... 7: true }
}

test "generic arithmetic and constants must satisfy their specialized result type" {
	assert double(3) == 6 && double(-1) == -2
	assert !classify(-7) && classify(7)
	let traps = 0
	try { await spawn none() } catch (e: Trap) { traps++ }
	try { await spawn double(4) } catch (e: Trap) { traps++ }
	assert traps == 2
}
X
"$bober" test -O1 ranges.bob
