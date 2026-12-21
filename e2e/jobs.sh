# A file killed while initializing must leave its one job for the next file. Neither that nor a normal exit
# should leave an extra job for a helper, which would also append after the subtest.
command -v timeout >/dev/null || exit 77
mkdir jobs
cat > jobs/a.bob <<'X'
import { SIGKILL, kill } from "signal.h"
import { getpid } from "unistd.h"

const killed: i32 = kill(getpid(), SIGKILL)
test "a" { assert killed == 0 }
X
echo 'test "b" { assert true }' > jobs/b.bob
cat > jobs/c.bob <<'X'
import { appendFile } from "std/fs"

test "c" {
	test "nested" { assert true }
	appendFile("ran", "c\n")
}
X
timeout 60s "$bober" test -O1 -j 1 jobs || echo "exit $?"
cat ran
# A test and its helper can both die before either could give the helper's job back.
mkdir helpers
cat > helpers/a.bob <<'X'
import { SIGKILL, kill } from "signal.h"
import { getpid } from "unistd.h"

test "parent" {
	test "nested" { assert true }
	assert kill(getpid(), SIGKILL) == 0
}
X
echo 'test "after" { assert true }' > helpers/b.bob
timeout 60s "$bober" test -O1 -j 2 helpers || echo "exit $?"
