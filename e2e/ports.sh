# A port of the system's network, which a test does not use, is in use unless each of its sockets has reusePort.
cat > ports.bob <<'Y'
import { Server } from "std/http"
import { dial, listen, listenUdp } from "std/net"
import { ParseError } from "std/types"

/// What f, asked to listen on a port, says of it.
function said(f: () => void throws IoError | ParseError): string {
	try {
		f()
		return "shared"
	} catch (e: IoError | ParseError) {
		return if (e instanceof IoError) e.kind else "ParseError"
	}
}

function main() {
	for (const first of [false, true]) {
		const l = listen("127.0.0.1:0", 1024, first)
		const u = listenUdp("127.0.0.1:0", first)
		const s = new Server()
		s.addr = "127.0.0.1:0"
		s.reusePort = first
		s.listen()
		for (const second of [false, true]) {
			const tcp = said(() => { listen(`${l.addr}`, 1024, second).close() })
			const udp = said(() => { listenUdp(`${u.addr}`, second).close() })
			const http = said(() => {
				const t = new Server()
				t.addr = s.addr
				t.reusePort = second
				t.listen()
				t.close()
			})
			print(`${first} ${second}: tcp ${tcp}, udp ${udp}, http ${http}`)
		}
		l.close()
		u.close()
		s.close()
	}
	const l = listen("127.0.0.1:0", 1024, true)
	const m = listen(`${l.addr}`, 1024, true)
	l.close()
	const c = dial(`${m.addr}`) // to m, the one left
	c.write("hello")
	print(m.accept().read(5) ?? "nothing")
}
Y
"$bober" run -O1 ports.bob
