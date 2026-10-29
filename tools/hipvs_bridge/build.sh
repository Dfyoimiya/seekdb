#!/usr/bin/env bash

set -Eeuo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
HIPVS_ROOT=${HIPVS_ROOT:-/opt/hipvs}
ROCM_ROOT=${ROCM_ROOT:-/opt/rocm}
HIPCC=${HIPCC:-$ROCM_ROOT/bin/hipcc}
OUTPUT=${1:-$SCRIPT_DIR/libseekdb_cuvs_bridge.so}

[[ -x "$HIPCC" ]] || { echo "hipcc is not executable: $HIPCC" >&2; exit 2; }
[[ -f "$HIPVS_ROOT/include/cuvs/core/c_api.h" ]] || {
  echo "hipVS headers are missing under $HIPVS_ROOT/include" >&2
  exit 2
}
[[ -f "$HIPVS_ROOT/lib/libcuvs_c.so" ]] || {
  echo "libcuvs_c.so is missing under $HIPVS_ROOT/lib" >&2
  exit 2
}

mkdir -p "$(dirname "$OUTPUT")"

WORK_DIR=$(mktemp -d)
trap 'rm -rf "$WORK_DIR"' EXIT

# [v5-c15] Optional custom GPU graph builder (custom_knn.hip). It is compiled to its own object first; the bridge
# is then compiled and linked from objects only (hipcc would otherwise try to parse a .o passed next to a .c as
# source). If any step involving the custom object fails, the bridge is rebuilt without it (stock CAGRA only).
build_bridge() {  # $1 = with | without
  local objs=() defs=()
  if [[ "$1" == with ]]; then
    objs=("$WORK_DIR/custom_knn.o")
  else
    defs=(-DSEEKDB_NO_CUSTOM_KNN)
  fi
  "$HIPCC" -c -fPIC -O2 -D__HIP_PLATFORM_AMD__ \
    ${defs[@]+"${defs[@]}"} \
    -I"$HIPVS_ROOT/include" \
    -I"$ROCM_ROOT/include" \
    "$SCRIPT_DIR/seekdb_cuvs_bridge.c" \
    -o "$WORK_DIR/bridge_$1.o" || return 1
  "$HIPCC" -shared -fPIC \
    "$WORK_DIR/bridge_$1.o" \
    ${objs[@]+"${objs[@]}"} \
    -L"$HIPVS_ROOT/lib" \
    -Wl,-soname,libseekdb_cuvs_bridge.so \
    -Wl,-rpath,"$HIPVS_ROOT/lib:$ROCM_ROOT/lib" \
    -lcuvs_c \
    -o "$OUTPUT"
}

BUILT=0
if "$HIPCC" -x hip -c -fPIC -O3 -D__HIP_PLATFORM_AMD__ --offload-arch=gfx1100 \
     -I"$ROCM_ROOT/include" "$SCRIPT_DIR/custom_knn.hip" -o "$WORK_DIR/custom_knn.o"; then
  if build_bridge with; then
    BUILT=1
    echo "bridge built with custom GPU graph builder"
  else
    echo "bridge link with custom_knn.o failed; rebuilding without it" >&2
  fi
else
  echo "custom_knn.hip failed to compile; building bridge without it" >&2
fi
if [[ "$BUILT" != 1 ]]; then
  build_bridge without
fi

echo "built $OUTPUT"
