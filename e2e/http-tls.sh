# Build these separately so the client or a configured server cannot keep TLS alive for the plain server.
server() {
	cat <<X
import * as http from "std/http"
import * as tls from "std/tls"
import { ParseError } from "std/types"

class Settings {
	config: ...tls.Config
	fallback = new tls.Config()
}
let settings: Settings | null = null

function configure(s: http.Server) {
	s.tls = new tls.Config()
	const cfg: tls.Config = s.tls!
	cfg.alpn = ["h2"]
}

function main() throws IoError | ParseError {
	const s = new http.Server()
	s.tls = settings?.config ?? null
	$1
	s.serve(req => new http.Response(200, req.url.scheme))
}
X
}
server '' > plain.bob
server 'configure(s)' > secure.bob
cat > client.bob <<'X'
import * as http from "std/http"
import { ParseError } from "std/types"

function main() throws IoError | ParseError {
	print(http.get("http://localhost/").status)
}
X
for name in plain secure client; do
	"$bober" build -release -o "$name" "$name.bob"
	nm "$name" > "$name.symbols"
done
if grep -Eq ' _?(mbedtls_|bober_inline_bober_tls_)' plain.symbols; then
	echo 'plain server linked TLS'
	exit 1
fi
for name in secure client; do
	grep -Eq ' _?mbedtls_ssl_handshake$' "$name.symbols" || { echo "$name lost TLS"; exit 1; }
done
