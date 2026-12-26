# Each source is a fresh pipe, even when the previous build kept a module at the same path.
for name in first second second; do
	printf 'function main() { print("%s") }\n' "$name" | "$bober" run /dev/stdin
done

# Retrying a failed build must still see the error.
printf 'function main() { print(missing) }\n' | "$bober" run -O1 /dev/stdin || echo "exit $?"

# Errors are on stderr, so that neither a program's output nor a command's that is redirected hides or holds them.
printf 'function main() { print(missing) }\n' > bad.bob
for c in "run -O1 bad.bob" "check bad.bob" "run -target none bad.bob" "rnu"; do
	if "$bober" $c > out 2> err; then echo "$c passed"; fi
	wc -c < out | tr -d ' '
	head -n 1 err | cut -d ";" -f 1
done

# Validating the old module must leave the next program's input alone.
cat > main.bob <<'X'
import { readFile } from "std/fs"

function main() { print(readFile("/dev/stdin")) }
X
printf 'input' | "$bober" run -O1 main.bob

# A file redirected to stdin can have the same size and timestamp as the previous one.
for name in one two; do
	printf 'function main() { print("%s") }\n' "$name" > "$name.bob"
	touch -t 202001010100 "$name.bob"
	"$bober" run -O1 /dev/stdin < "$name.bob"
done
