// What src/rt.c is natively for a module of src/wasm.bob or src/js.bob, run by node: `node --experimental-wasm-jspi
// host.mjs x.wasm args…` or `node host.mjs x.mjs args…`, x.test.{wasm,mjs} its tests, its fibers parking by JSPI or
// JS async/await. It gives the module's imports; one it lacks traps with its name. Strings cross as Latin-1 bytes.

import { readFileSync, writeFileSync, writeSync } from "node:fs"
import { resolve } from "node:path"
import { pathToFileURL } from "node:url"

const [file, ...args] = process.argv.slice(2)
const js = file.endsWith(".mjs")
const tests = /\.test\.(wasm|mjs)$/.test(file)
const plan = process.env.BOBER_TEST_PLAN
let testIndex = 0
// In tests, now starts when Obergefell v. Hodges made same-sex marriage a right in all of the US, and random is seeded
// with the day Stonewall began.
const OBERGEFELL = 1435327200000000000n
const STONEWALL = 0x19690628n
let seed = tests ? STONEWALL : BigInt(Date.now()) ^ BigInt(Math.floor(Math.random() * 2 ** 52))
let ex // the module's exports

const str = js ? s => s : s => {
	if (s == null) return null
	let r = ""
	for (let i = 0, n = ex.strLen(s); i < n; i++) r += String.fromCharCode(ex.strAt(s, i))
	return r
}
const make = js ? s => s : s => {
	const r = ex.strNew(s.length)
	for (let i = 0; i < s.length; i++) ex.strSet(r, i, s.charCodeAt(i))
	return r
}
const write = (fd, s) => writeSync(fd, Buffer.from(s, "latin1"))

// Traps: a trap in a test fails just it, else it ends the program.
class Trap extends Error {}
let depth = 0 // of the tests and subtests running
let testFile = null
let testAt = -1
/// The function showing each box thrown, and where it was thrown: its file and byte.
const sites = new WeakMap()

/// The line and column of byte at of file, or null.
const position = (file, at) => {
	if (file == null || at < 0) return null
	let bytes
	try { bytes = readFileSync(file) } catch { return null }
	let [line, col] = [1, 1]
	for (let i = 0; i < at && i < bytes.length; i++) bytes[i] == 10 ? (line++, col = 1) : col++
	return [line, col]
}

/// What a trap with what at byte at of file prints, as bober_trap does.
const trapped = (what, file, at) => {
	const here = position(file, at)
	const test = depth > 0 ? position(testFile, testAt) : null
	const called = test && (file != testFile || here?.[0] != test[0]) ? ` (called at ${testFile}:${test[0]})` : ""
	const where = here ? `${file}:${here[0]}:${here[1]}: ` : file ? `${file}: ` : ""
	const first = what.indexOf("\n") < 0 ? what.length : what.indexOf("\n")
	return `${where}trap: ${what.slice(0, first)}${called}${what.slice(first)}`
}

const trap = (what, file, at) => {
	const msg = trapped(what, file, at)
	if (depth > 0) throw new Trap(msg)
	write(2, msg + "\n")
	process.exit(1)
}

/// What e, which code threw, prints: a trap's message, or of a throw not caught.
const failure = e => {
	if (e instanceof Trap) return e.message
	const box = !js && e instanceof WebAssembly.Exception && e.is(ex.bober) ? e.getArg(ex.bober, 0) : e
	if (sites.has(box)) {
		const [show, ...site] = sites.get(box)
		let shown = "<error displaying thrown value>"
		try {
			shown = str(show(box))
		} catch (nested) {
			if (nested instanceof Trap) return nested.message
		}
		return trapped(`uncaught throw: ${shown}`, ...site)
	}
	// Of the engine: a stack overflow, else what checks bober's code does not make, as of a null.
	if (e instanceof RangeError && /call stack/.test(e.message)) return trapped("stack overflow", null, -1)
	if (e instanceof WebAssembly.RuntimeError || js && e instanceof TypeError) return trapped(e.message, null, -1)
	throw e
}

// Tests: a report as bober_tested's, of what each printed, captured.
let cap = ""
const all = { up: null, kids: "", failed: false, from: 0 }
let level = all
let sent = 0
const esc = s => s.replace(/["\\\x00-\x1f]/g, c => c == '"' || c == "\\" ? `\\${c}` : c == "\n" ? "\\n" : c == "\t" ? "\\t"
	: `\\u${c.charCodeAt(0).toString(16).padStart(4, "0")}`)
const key = (l, name) => { l.kids += `${l.kids ? ',"' : '"'}${esc(name)}":` }
const flush = () => { write(1, all.kids.slice(sent)); sent = all.kids.length }

/// Ends l, which failed with msg if not null.
const end = (l, msg) => {
	const up = l.up
	if (msg != null) {
		const to = l.failed ? (key(l, "trap"), l) : up
		let b = cap.slice(l.from)
		if (b.length > 4096) {
			b = b.slice(-4096)
			while (b && (b.charCodeAt(0) & 0xc0) == 0x80) b = b.slice(1)
		}
		to.kids += `"${esc(b)}${b && !b.endsWith("\n") ? "\\n" : ""}${esc(msg)}"`
	}
	if (l.failed) up.kids += `{${l.kids}}`
	else if (msg == null) up.kids += '"ok"'
	up.failed ||= l.failed || msg != null
}

/// Runs f, which gives the promise of a call into the module, as the test or subtest name, in the running one if any;
/// it fails if the call or a fiber traps. What runs on after it sees no time passed and nothing random drawn, as in
/// src/rt.c.
const run = async (name, f) => {
	key(level, name)
	flush()
	const l = { up: level, kids: "", failed: false, from: cap.length }
	const t = logical, s = seed
	level = l
	depth++
	let msg = null
	try {
		await Promise.race([new Promise((_, no) => { l.fail = no }), f()])
	} catch (e) {
		msg = failure(e)
		reset()
	}
	while (due()) unheap() // what it left sleeping never wakes, as in src/io.c
	depth--
	end(l, msg)
	level = l.up, logical = t, seed = s
	flush()
}

// Fibers, as src/fiber.c's: each a promising call into the module, one running at a time until it parks by a
// suspending import, whose promise resolves once it is the next ready, or ends; then the next ready runs, the least
// nice first, and of the same niceness the first readied. The first runs start, and each test and subtest as a call of
// its own.
let fibers, running, ready
let made = 0n
let epoch = 0
let call // the module's call of a closure () => null, which gives a promise
const suspending = f => js ? f : new WebAssembly.Suspending(f)

/// A promise that resolves once the running fiber, which parks, runs again.
const resumed = () => new Promise(r => { running.resume = r })

/// Parks the running fiber: a promise that resolves once it runs again.
const park = () => {
	const p = resumed()
	next()
	return p
}

/// Readies fiber f, first of its niceness if first, else last, unless it is already or was dropped.
const wake = (f, first) => {
	if (!f || f.queued) return
	const i = ready.findIndex(g => first ? g.nice >= f.nice : g.nice > f.nice)
	f.queued = true
	ready.splice(i < 0 ? ready.length : i, 0, f)
}

// Sleepers, as src/io.c's: in a heap by deadline, the soonest first, those of one deadline in the order they slept. In
// tests the time is logical, as bober_mono's: it waits for nothing, but moves to the soonest deadline once no fiber is
// ready.
const MAX = 2n ** 63n - 1n // a deadline that never comes
let heap
let nth = 0 // sleepers so far
let logical = tests ? 1n : -1n
const mono = () => logical >= 0n ? logical : process.hrtime.bigint()

/// Whether a's deadline comes before b's, as of a deeper subtest, or is the same, set before.
const sooner = (a, b) =>
	a.level != b.level ? a.level > b.level : a.deadline < b.deadline || a.deadline == b.deadline && a.nth < b.nth

/// Puts w at i in the heap and moves it up or down to where its deadline belongs.
const sift = (w, i) => {
	for (let up; i && sooner(w, heap[up = (i - 1) >> 1]); i = up) heap[i] = heap[up]
	for (let c; (c = 2 * i + 1) < heap.length; i = c) {
		if (c + 1 < heap.length && sooner(heap[c + 1], heap[c])) c++
		if (!sooner(heap[c], w)) break
		heap[i] = heap[c]
	}
	heap[i] = w
}

/// The soonest deadline set in the subtest running, 0n if none, as src/io.c's due.
const due = () => heap.length && heap[0].level == depth ? heap[0].deadline : 0n

/// Takes the sleeper at i, the soonest's by default, from the heap.
const unheap = (i = 0) => {
	const w = heap[i], last = heap.pop()
	if (i < heap.length) sift(last, i)
	return w
}

/// The running fiber, put in the heap to be woken in ns, more than 0: done once it is.
const sleeper = ns => {
	const t = mono()
	const w = { fiber: running, deadline: ns > MAX - t ? MAX : t + ns, nth: nth++, level: depth }
	heap.push(w)
	sift(w, heap.length - 1)
	return w
}

/// Wakes the sleepers whose deadline passed.
const expire = () => {
	for (const t = mono(); due() && heap[0].deadline <= t;) {
		const w = unheap()
		w.done = true
		wake(w.fiber)
	}
}

/// Runs the next fiber ready, once a sleeper's deadline passes if none is.
const next = () => {
	if (!ready.length && due() && heap[0].deadline < MAX) {
		if (logical < 0n) {
			const ms = Number((heap[0].deadline - mono()) / 1000000n) + 1
			return void setTimeout(() => (expire(), next()), Math.min(ms, 2 ** 31 - 1))
		}
		logical = heap[0].deadline
		expire()
	}
	const f = ready.shift()
	if (!f) trap("deadlock: every fiber is waiting and nothing can wake one", null, -1)
	f.queued = false
	running = f
	f.resume()
}

/// Fails the test running, or ends the program, as a fiber threw e.
const fail = e => depth > 0 ? level.fail(e) : (write(2, `${failure(e)}\n`), process.exit(1))

/// Drops every fiber but the first, which runs again, as once a test trapped.
const reset = () => {
	epoch++
	running = { id: 0n, nice: 0 }
	fibers = new Map([[0n, running]])
	ready = []
	heap = []
}
reset()

const host = {
	trap: (what, file, at) => trap(str(what), str(file), at),
	thrown: (box, show, file, at) => { sites.set(box, [show, str(file), at]) },
	test: suspending(async (name, file, f) => {
		if (plan?.[testIndex++] === "s") return
		seed = STONEWALL
		testFile = str(file)
		testAt = -1
		if (!all.kids) write(1, "{")
		await run(str(name), js ? () => call(f) : WebAssembly.promising(f))
		cap = ""
	}),
	subtest: suspending((name, f) => run(str(name), () => call(f))),
	mark: at => { testAt = at },
	tested: () => {
		write(1, all.kids ? "}\n" : "{}\n")
		return all.failed ? 1 : 0
	},
	put: (fd, s) => {
		if (tests) cap += str(s)
		else write(fd, str(s))
		return 1
	},
	bober_exit: status => tests ? trap(`exit(${status})`, null, -1) : process.exit(status),
	argc: () => 1 + args.length,
	arg: i => make(i == 0 ? file : args[i - 1] ?? ""),
	now: () => tests ? OBERGEFELL + logical : BigInt(Date.now()) * 1000000n,
	env: name => {
		const v = tests ? null : process.env[str(name)]
		return v == null ? null : make(Buffer.from(v).toString("latin1"))
	},
	random: () => {
		// SplitMix64.
		let z = seed = BigInt.asUintN(64, seed + 0x9e3779b97f4a7c15n)
		z = BigInt.asUintN(64, (z ^ z >> 30n) * 0xbf58476d1ce4e5b9n)
		z = BigInt.asUintN(64, (z ^ z >> 27n) * 0x94d049bb133111ebn)
		return BigInt.asIntN(64, z ^ z >> 31n)
	},
	readFile: path => {
		try { return make(readFileSync(str(path), "latin1")) } catch { return null }
	},
	writeFile: (path, s) => {
		try { writeFileSync(str(path), Buffer.from(str(s), "latin1")); return 1 } catch { return 0 }
	},
	id: (() => {
		const ids = new WeakMap()
		let next = 1n
		return x => (typeof x == "object" && x != null) || typeof x == "function"
			? ids.get(x) ?? (ids.set(x, next), next++) : BigInt(x ?? 0)
	})(),
	bober_fiber: suspending(f => {
		const p = resumed()
		wake(running, true)
		const id = ++made
		const e = epoch
		fibers.set(id, running = { id, nice: running.nice })
		call(f).then(() => { if (epoch === e) { fibers.delete(id); next() } })
			.catch(err => { if (epoch === e) fail(err) })
		return p
	}),
	bober_self: () => running.id,
	bober_park: suspending(park),
	bober_wake: id => wake(fibers.get(id)),
	bober_yield: suspending(nice => {
		running.nice = nice
		expire()
		if (ready.length && ready[0].nice < nice) return wake(running, true), park()
	}),
	bober_mono: mono,
	bober_io_sleep: suspending(async ns => {
		if (ns <= 0n) return
		const w = sleeper(ns)
		while (!w.done) await park()
	}),
	bober_io_park: suspending(async ns => {
		const w = sleeper(ns)
		await park()
		if (w.done) return 0
		const i = heap.indexOf(w) // Not there if the subtest it was set in has ended.
		if (i >= 0) unheap(i)
		return 1
	}),
	fmod: (x, y) => x % y,
	pow: Math.pow,
}

const target = js ? "JavaScript" : "WebAssembly"
const imports = new Proxy(host, {
	get: (h, name) => h[name] ?? (() => trap(`\`${String(name)}\` is not available on ${target}`, null, -1)),
})
if (js) {
	call = async f => f()
	const mod = await import(pathToFileURL(resolve(file)).href)
	mod.start(imports).then(r => { process.exitCode = r }, fail)
} else {
	const { instance } = await WebAssembly.instantiate(readFileSync(file), { bober: imports })
	ex = instance.exports
	call = WebAssembly.promising(ex.call)
	WebAssembly.promising(ex.start)().then(r => { process.exitCode = r }, fail)
}
