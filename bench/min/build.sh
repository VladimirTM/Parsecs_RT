#!/bin/sh
# Builds every MIN bench image: master, comm, mobility, pm for each
# configuration, into bench/min/build/<config>/<board>.elf (the paths used by
# tools/bench/campaign/min.yaml). Needs arm-none-eabi-gcc and cmake >= 3.20.
#
#   bench/min/build.sh                 # C0 C1 C1K1, CMAKE_BUILD_TYPE Debug (-Og -g)
#   BUILD_TYPE=Release bench/min/build.sh C0
#
# BUILD_TYPE must be the one used for the PARSECS images of the campaign
# (plan 3.1: same flags for every stack); it is printed in the BOOT line.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
CONFIGS=${*:-C0 C1 C1K1}
BT=${BUILD_TYPE:-Debug}
GEN=""
command -v ninja >/dev/null 2>&1 && GEN="-G Ninja"
[ -f "$ROOT/third_party/min/target/min.c" ] || git -C "$ROOT" submodule update --init third_party/min

for cfg in $CONFIGS; do
  out="$ROOT/bench/min/build/$cfg"
  mkdir -p "$out"
  cmake -S "$ROOT/BENCH_MIN_master" -B "$out/master" $GEN -DCMAKE_BUILD_TYPE="$BT" -DBENCH_MIN_CONFIG="$cfg" >/dev/null
  cmake --build "$out/master"
  cp "$out/master/bench-min-master.elf" "$out/master.elf"
  i=0
  for board in comm mobility pm; do
    cmake -S "$ROOT/BENCH_MIN_slave" -B "$out/$board" $GEN -DCMAKE_BUILD_TYPE="$BT" -DBENCH_MIN_CONFIG="$cfg" \
          -DBENCH_SLAVE_INDEX=$i >/dev/null
    cmake --build "$out/$board"
    cp "$out/$board/bench-min-slave.elf" "$out/$board.elf"
    i=$((i + 1))
  done
  echo "== $cfg: $out/{master,comm,mobility,pm}.elf"
  arm-none-eabi-size "$out"/master.elf "$out"/comm.elf
done
