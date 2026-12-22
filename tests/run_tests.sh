#!/bin/bash
# Runs the core unit tests and a CLI smoke test against the simulated scope.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build
cc -O1 -Wall -Icore -o build/test_core tests/test_core.c core/isds.c core/isds_sim.c -lm -lpthread
./build/test_core
for model in ISDS205B ISDS210A ISDS220B; do
    for proto in 7 10 12; do
        out=$(ISDS_SIM_PROTO=$proto swift run -c release isdsctl --sim $model capture -r 1000000 -1 2000 -2 5000 -n 16384 2>/dev/null) || {
            echo "FAIL isdsctl $model proto $proto"; exit 1; }
        echo "$out" | grep -q "CH1: min -1.6.*freq 1000 Hz" || { echo "FAIL $model proto $proto: $out"; exit 1; }
        echo "ok   isdsctl --sim $model (protocol $proto)"
    done
done
swift build -c release --product Scopelet >/dev/null
"$(swift build -c release --show-bin-path)/Scopelet" --selftest
