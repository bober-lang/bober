# A loop of C's hosting main's fibers (tests/host) on real time: each fiber started runs till it parks, then the loop
# has its turn before the fiber that started it goes on; sockets, spawns and sleeps wake them through its waits.
[ "$(uname)" = Linux ] || exit 77
cp "$(dirname "$0")/../tests/host/main.bob" "$(dirname "$0")/../tests/host/loop.c" .
timeout 90s "$bober" run -O1 main.bob
