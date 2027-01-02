# Quoted includes beside a source are outside the manifest include dirs. An edit recompiles just its
# dependents. Editing only an inline function's header must replace its weak definition in the kept image.
mkdir -p c/include c/src
echo '{"name":"@local/answer","c":{"example":{"src":"c","sources":["src/*.c"],"include":["include"]}}}' > bober.pkg
echo 'int answer(void);' > c/include/api.h
echo '#include "offset.h"
static inline int value(void) { return 40 + OFFSET; }' > value.h
echo '#include "api.h"
#include "local.h"
int answer(void) { return 10 + LOCAL; }' > c/src/answer.c
echo 'int other(void) { return 0; }' > c/src/other.c
echo 'import { answer } from "./c/include/api.h"
import { value } from "./value.h"
function main() { print(`${answer()} ${value()}`) }' > main.bob

run() { "$bober" run "$level" main.bob; }
for level in -O1 -O2; do
	echo '#include "detail.h"' > c/src/local.h
	echo '#define LOCAL 1' > c/src/detail.h
	echo '#define OFFSET 1' > offset.h
	run
	objects=build/@local/answer/example/src
	ln "$objects/answer.c.o" answer.o
	ln "$objects/other.c.o" other.o
	run
	[ answer.o -ef "$objects/answer.c.o" ]
	echo '#define LOCAL 2' > c/src/detail.h
	run
	echo '#define LOCAL 3' > c/src/local.h
	run
	# A previously missing file can take precedence over a header in the include path.
	echo '#include "pick.h"' > c/src/local.h
	echo '#define LOCAL 4' > c/include/pick.h
	run
	echo '#define LOCAL 5' > c/src/pick.h
	run
	rm c/src/pick.h
	run
	[ other.o -ef "$objects/other.c.o" ]
	echo '#define OFFSET 3' > offset.h
	run
	echo '#define OFFSET 1' > offset.h
	run
	mv build "kept$level"
	rm answer.o other.o
done

# Application headers are for the program alone. Neither rt.h nor std's generated glue may see them.
mkdir app
echo '#error application header' > app/stdint.h
echo '#error application header' > c/include/string.h
echo 'static inline int number(void) { return 42; }' > app/number.h
cat > decimal.bob <<'X'
import { number } from "number.h"
import { fromInt } from "std/decimal"

function main() { print(fromInt(number()).toString()) }
X
"$bober" run -I app decimal.bob

# Exercise a relative compiler root without writing to the installation.
pkg=$(cd "$(dirname "$bober")/.." && pwd -P)
if [ -f "$pkg/lib/version" ]; then
	for d in builtin std src lib; do ln -s "$pkg/$d" "$d"; done
	[ ! -d "$pkg/build/musl" ] || ln -s "$pkg/build/musl" build/musl
	# A project's other vendored headers still need its own include directories.
	mkdir -p vendor/mylib
	for d in "$pkg"/vendor/*; do ln -s "$d" vendor/; done
	echo '#include <number.h>
static inline int twice(void) { return 2 * number(); }' > vendor/mylib/twice.h
	echo 'import { twice } from "./vendor/mylib/twice.h"
function main() { print(twice()) }' > vendored.bob
	"$bober" run -I app vendored.bob > result
	grep -qx 84 result
	echo '#error working directory header' > stdint.h
	"$bober" run -I app decimal.bob > result
	grep -qx 42 result
fi
