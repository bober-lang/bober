# Benchmarks against Go

Each program exists twice, as `<name>.bob` and `go/<name>/main.go`, doing the same work and printing the same checksum.

    build/bin/bober run -release bench/<name>.bob
    (cd bench/go && go build -o ../../build/go-<name> ./<name>) && build/go-<name>

`httpd` is a server; load it with `build/go-load -addr http://127.0.0.1:<port> -mode ping|orders -c 32 -d 5s`.
Bober serves on one core; compare it with `GOMAXPROCS=1 build/go-httpd <port>`. The server runs on core 0
(`taskset -c 0`), the load on cores 2-7.

Results on 2026-12-03, dev 5a25d193, arm64, go1.26.8, ms (lower is better), medians of 10 runs (httpd: 3). Bober runs on
one core; Go is shown with `GOMAXPROCS=1`, which makes its collector share that core too, and with all 8 cores, but
for httpd with cores 0-1.

| benchmark | bober | go, 1 core | go, all cores | note |
|---|---|---|---|---|
| hanoi-count | 171 | 224 | 223 | recursion |
| hanoi-stacks | 51 | 43 | 43 | push and pop |
| sort-quick-i32 | 278 | 288 | 287 | int array indexing |
| sort-merge-objects | 645 | 559 | 344 | 314 once Item is held as a ref (sortref.bob); Go with Item by value (go/sortval): 1041 / 625 |
| sort-std-objects | 323 | 267 | 265 | std/algo stableSort vs slices.SortStableFunc |
| binarytrees | 374 | 1423 | 949 | allocation and collection |
| nbody | 410 | 578 | 578 | floats through objects |
| fannkuch | 1731 | 1698 | 1698 | array indexing |
| hashmap-u64 | 478 | 401 | 418 | |
| hashmap-string | 246 | 130 | 117 | |
| backend | 382 | 720 | 662 | json, middleware closures, string building |
| float-format | 82 | 59 | 55 | `${x}` vs strconv 'f' -1 |
| float-parse | 61 | 56 | 57 | std/float parseFloat vs strconv |
| httpd ping, 32 conns | 172k req/s | 136k req/s | 152k req/s | 41 MB peak, Go 19 MB on 1 core |
| httpd orders, 32 conns | 120k req/s | 73k req/s | 122k req/s | |

## Collections in perf

The run time has USDT probes `bober:gc_start`, of the bytes allocated since the last collection, and `bober:gc_end`, of
those still live after it; the time between them is the pause. Each build moves them, so register them after it, as
root; the rest runs as a user if `kernel.perf_event_paranoid` is -1 and /sys/kernel/tracing is readable.

    sudo perf probe -q -d 'sdt_bober:*'; sudo perf probe -q -x build/bin/<name> 'sdt_bober:*'
    perf stat -e 'sdt_bober:*' build/bin/<name>
    perf record -e 'sdt_bober:*' build/bin/<name> && perf script
