# An image edited twice is read by nm and codesign, of each unit's symbols once, but of no mark.
[ "$(uname)" = Darwin ] || exit 77
echo 'import { one } from "./dep"

function main() { print(`${one()}`) }' > main.bob
for n in 1 2 3; do
	echo "export function one(): i32 { return $n }" > dep.bob
	"$bober" run -O1 main.bob
done
nm -ap build/image.so > nm
grep -c 'dep\.bob\^.*:one$' nm
grep -c 'main\.bob\^.*:main$' nm
grep -c ' _~' nm || true
codesign -v build/image.so
# A release program's unwind table has one entry an address: a module without code adds none that hides the next one's
# first function from the collector and exceptions.
"$bober" run -release main.bob
objdump --macho --unwind-info build/bin/main > unwind
grep -o 'function offset=.*, encoding' unwind > entries
[ -s entries ] && sort entries | uniq -d
# The system treats a program as the SDK its executable names did, so a release program, an image's launcher and the image
# name that they were linked with, and are linked again once that is of another version; the least one if it does not say.
mkdir sdk
cp -cR /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk/usr sdk
echo 'unsigned dyld_get_program_sdk_version(void);
unsigned sdk(void) { return dyld_get_program_sdk_version(); }' > sdk.c
printf 'import { sdk } from "./sdk.c"\n\nfunction main() { print(`${sdk() >> 16}.${sdk() >> 8 & 255}`) }\n' > main.bob
for v in 26.5 27.2 ""; do
	[ -n "$v" ] && echo "{ \"Version\": \"$v\" }" > sdk/SDKSettings.json || rm sdk/SDKSettings.json
	"$bober" run -sysroot sdk main.bob
	"$bober" run -release -sysroot sdk main.bob
	vtool -show-build build/*+*/image.so | sed -n 's/^ *sdk //p'
done
# Data of C aligned to more than a page keeps no library from loading.
echo '_Alignas(65536) int big[4] = {1};
int first(void) { return big[0]; }' > big.c
printf 'import { first } from "./big.c"\n\nexport function one(): i32 @C["one"] { return first() }\n' > big.bob
"$bober" build -release -shared -o libbig.dylib big.bob
otool -l libbig.dylib | sed -n 's/^ *align //p' | sort -V | tail -1
