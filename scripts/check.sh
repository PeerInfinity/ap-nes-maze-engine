#!/usr/bin/env bash
# The differential gate, the same locally and in CI: build/engine.nes against the oracle.
#   scripts/check.sh <oracle dir>
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
O=${1:?usage: check.sh <oracle dir>}
cd "$here"
sha256sum build/engine.nes
fail=0
run() { local name=$1; shift; echo "== $name"; node harness/diff.mjs --oracle "$O" --json "build/diff-$name.json" "$@" | grep -a -v '^ok ' || fail=1; }
# Acceptance 1+2: AP_1, 1,000 seeded moves for each inventory of the lattice, both gate modes.
run ap1 --world procgen_maze/AP_1 --moves 1000 --seed 1 --gate-mode both
# Every bytecode op (AND/OR/TRUE/FALSE/count 2): AP_1 with a compound door, both gate modes.
run ap1-compound --world procgen_maze/AP_1 --variant compound --moves 1000 --seed 1 --gate-mode both
# AP_3 fits the data slot: 1,000 moves for each of its 64 inventories.
run ap3 --world procgen_maze/AP_3 --moves 1000 --seed 1 --gate-mode rom
exit $fail
