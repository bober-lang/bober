# --help and -h print the help of bober or of a command, but after a program they are its own; a wrong argument is said
# to be, with where to find help.
cat > main.bob <<'E'
import { args } from "std/process"

function main() { print(args().join(" ")) }
E
"$bober" --help > all
grep -q -- '-h, --help' all
"$bober" -h | cmp - all
"$bober" help | cmp - all
"$bober" version > version
"$bober" --version | cmp - version
"$bober" run --help > run
grep '^usage: ' run
"$bober" run -h | cmp - run
"$bober" --help run | cmp - run
"$bober" help run | cmp - run
"$bober" run main.bob --help -h
"$bober" run main.bob a --help
"$bober" run main.bob -- --help
"$bober" run -release main.bob --help
bad() { echo "+ bober $*"; "$bober" "$@" || echo "exit $?"; }
bad rnu main.bob
bad --hepl
bad help rnu
bad run --release main.bob
bad run -relese main.bob
bad check --fix main.bob
bad test -j
bad test -j many
bad test -name
bad run -tune small main.bob
bad run -tune big=1 main.bob
bad run -Os main.bob
bad build -o
bad build main.bob
bad run nope.bob
bad check nope.bob
bad format nope.bob
bad version now
# build -release builds what run -release runs, a file or the package's main.bob; without it, build makes no program.
unset CI
exe=$("$bober" build -release main.bob)
cmp "$exe" build/bin/main
"$exe" one two
"$bober" build -release -o out/tool main.bob
out/tool three
bad build
bad build -release
mkdir pkg
cd pkg
echo '{"name": "@local/pkg"}' > bober.pkg
cp ../main.bob .
"$bober" build
"$bober" build -release -o tool
./tool four
