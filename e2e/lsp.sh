# The language server's fix that lists an error imports it as its package may: from a dependency by that one's name
# and its place in that one's src, not at all from outside that, from another directory of its own by a relative path.
mkdir -p app/sub lib/src/in
echo '{ "name": "@local/lib", "src": "src" }' > lib/bober.pkg
echo '{ "name": "@local/app", "deps": { "@local/lib": "../lib" } }' > app/bober.pkg
echo 'export class Deep {}' > lib/src/in/deep.bob
echo 'export class Hidden {}' > lib/hidden.bob
cat > lib/src/lib.bob <<'X'
import { Hidden } from "../hidden"
import { Deep } from "./in/deep"
export class Top {}
export function deep() throws Deep { throw new Deep() }
export function hidden() throws Hidden { throw new Hidden() }
export function top() throws Top { throw new Top() }
X
echo 'export class Up {}' > app/up.bob
cat > app/near.bob <<'X'
import { Up } from "./up"
export function up() throws Up { throw new Up() }
X
send() { printf 'Content-Length: %d\r\n\r\n%s' ${#1} "$1"; }
for f in deep hidden top up; do
	from=@local/lib
	[ $f = up ] && from=../near
	uri="file://$PWD/app/sub/$f.bob"
	at='{"line":1,"character":0},"end":{"line":1,"character":40}'
	{
		send '{"id":0,"method":"initialize","params":{"capabilities":{}}}'
		send '{"method":"textDocument/didOpen","params":{"textDocument":{"uri":"'"$uri"'","text":"import { '$f' } from \"'$from'\"\nexport function f() { '$f'() }"}}}'
		send '{"id":1,"method":"textDocument/codeAction","params":{"textDocument":{"uri":"'"$uri"'"},"range":{"start":'"$at"'}}}'
		send '{"id":2,"method":"shutdown"}'
		send '{"method":"exit"}'
	} | "$bober" lsp | tr '\r' '\n' | grep -oE '"title":"List [A-Z][a-z]*"|"newText":"([^"\\]|\\.)*"' || [ $f = hidden ]
done

# A definition in the installed library must name the actual file and the range of its identifier.
pkg=$(cd "$(dirname "$bober")/.." && pwd -P)
[ -f "$pkg/std/fs/path.bob" ] || pkg=$(dirname "$pkg")
file=$pkg/std/fs/path.bob
line=$(awk '/^export function base\(/ { print NR - 1 }' "$file")
uri="file://$PWD/main.bob"
{
	send '{"id":0,"method":"initialize","params":{"capabilities":{}}}'
	send '{"method":"textDocument/didOpen","params":{"textDocument":{"uri":"'"$uri"'","text":"import { base } from \"std/fs/path\"\nconst name = base(\"dir/file\")"}}}'
	send '{"id":1,"method":"textDocument/definition","params":{"textDocument":{"uri":"'"$uri"'"},"position":{"line":1,"character":14}}}'
	send '{"id":2,"method":"shutdown"}'
	send '{"method":"exit"}'
} | "$bober" lsp > response
grep -Fq '"result":{"uri":"file://'"$file"'","range":{"start":{"line":'"$line"',"character":16},"end":{"line":'"$line"',"character":20}}}' response

# When the installation is below the server's working directory, its open files still override disk.
# Keep that working directory even when CI runs the package from the compiler checkout's build/dist.
{
	send '{"id":0,"method":"initialize","params":{"capabilities":{}}}'
	send '{"method":"textDocument/didOpen","params":{"textDocument":{"uri":"'"$uri"'","text":"import { base } from \"std/fs/path\"\nconst name = base(\"dir/file\")"}}}'
	send '{"method":"textDocument/didOpen","params":{"textDocument":{"uri":"file://'"$file"'","text":"\n\nexport function base(p: string): string { return p }"}}}'
	send '{"id":1,"method":"textDocument/definition","params":{"textDocument":{"uri":"'"$uri"'"},"position":{"line":1,"character":14}}}'
	send '{"method":"textDocument/didClose","params":{"textDocument":{"uri":"file://'"$file"'"}}}'
	send '{"id":3,"method":"textDocument/definition","params":{"textDocument":{"uri":"'"$uri"'"},"position":{"line":1,"character":14}}}'
	send '{"id":2,"method":"shutdown"}'
	send '{"method":"exit"}'
} | (cd "$(dirname "$pkg")" && BOBER_PKG="$PWD" "$bober" lsp) > response
grep -Fq '"result":{"uri":"file://'"$file"'","range":{"start":{"line":2,"character":16},"end":{"line":2,"character":20}}}' response
grep -Fq '"result":{"uri":"file://'"$file"'","range":{"start":{"line":'"$line"',"character":16},"end":{"line":'"$line"',"character":20}}}' response
