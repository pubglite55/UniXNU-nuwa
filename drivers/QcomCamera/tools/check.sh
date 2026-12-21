#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${TMPDIR:-/tmp}/qcomcamera-check-$$"
trap 'rm -rf "$BUILD"' EXIT
mkdir -p "$BUILD"

CC="${CC:-cc}"
CXX="${CXX:-c++}"
SAN_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
CFLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -Wshadow -Wconversion -Wsign-conversion -I$ROOT/include $SAN_FLAGS"
CXXFLAGS="-std=c++20 -O1 -g -Wall -Wextra -Werror -Wshadow -I$ROOT/include -I$ROOT/kernel -I$ROOT/tests/kernel-stub -DQCOM_CAM_HOST_STUB $SAN_FLAGS"

CORE_SRCS=(
  "$ROOT/src/QcomCamBoard.c"
  "$ROOT/src/QcomCamNuwa.c"
  "$ROOT/src/QcomCamHw.c"
  "$ROOT/src/QcomCamCci.c"
  "$ROOT/src/QcomCamCsiphy.c"
  "$ROOT/src/QcomCamCsid.c"
  "$ROOT/src/QcomCamVfe.c"
  "$ROOT/src/QcomCamSensor.c"
  "$ROOT/src/QcomCamIsp.c"
  "$ROOT/src/QcomCamPipeline.c"
)

echo "[1/3] Compiling and running host unit tests (ASan + UBSan + -Werror)..."
for t in cam_hw_host cam_cci_host cam_csiphy_host cam_csid_vfe_host cam_sensor_host cam_isp_host cam_pipeline_host cam_nuwa_board_host; do
  "$CC" $CFLAGS "${CORE_SRCS[@]}" "$ROOT/tests/$t.c" -o "$BUILD/$t"
  "$BUILD/$t"
done

"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -I"$ROOT/include" $SAN_FLAGS -c "$ROOT/src/QcomCamBoard.c" -o "$BUILD/board.o"
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -I"$ROOT/include" $SAN_FLAGS -c "$ROOT/src/QcomCamNuwa.c" -o "$BUILD/nuwa.o"
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -I"$ROOT/include" $SAN_FLAGS -c "$ROOT/src/QcomCamHw.c" -o "$BUILD/hw.o"
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -I"$ROOT/include" $SAN_FLAGS -c "$ROOT/src/QcomCamCci.c" -o "$BUILD/cci.o"
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -I"$ROOT/include" $SAN_FLAGS -c "$ROOT/src/QcomCamCsiphy.c" -o "$BUILD/csiphy.o"
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -I"$ROOT/include" $SAN_FLAGS -c "$ROOT/src/QcomCamCsid.c" -o "$BUILD/csid.o"
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -I"$ROOT/include" $SAN_FLAGS -c "$ROOT/src/QcomCamVfe.c" -o "$BUILD/vfe.o"
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -I"$ROOT/include" $SAN_FLAGS -c "$ROOT/src/QcomCamSensor.c" -o "$BUILD/sensor.o"
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -I"$ROOT/include" $SAN_FLAGS -c "$ROOT/src/QcomCamIsp.c" -o "$BUILD/isp.o"
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -I"$ROOT/include" $SAN_FLAGS -c "$ROOT/src/QcomCamPipeline.c" -o "$BUILD/pipeline.o"
"$CXX" $CXXFLAGS \
  "$BUILD/board.o" "$BUILD/nuwa.o" "$BUILD/hw.o" "$BUILD/cci.o" "$BUILD/csiphy.o" "$BUILD/csid.o" \
  "$BUILD/vfe.o" "$BUILD/sensor.o" "$BUILD/isp.o" "$BUILD/pipeline.o" \
  "$ROOT/kernel/QcomCameraDarwin.cpp" "$ROOT/tests/cam_darwin_host.cpp" \
  -o "$BUILD/cam_darwin_host"
"$BUILD/cam_darwin_host" sheng
"$BUILD/cam_darwin_host" nuwa

echo "[2/3] Freestanding arm64e kernel compile & section placement check..."
if [[ "$(uname -s)" == "Darwin" ]]; then
  KCFLAGS="-arch arm64e -std=c11 -Oz -Wall -Wextra -Werror -fno-builtin -fno-common -DXNU_TARGET_OS_OSX=1 -I$ROOT/include"
  KCXXFLAGS="-arch arm64e -std=gnu++2b -Oz -Wall -Wextra -Werror -fno-builtin -fno-common -fno-exceptions -fc++-static-destructors=none -DXNU_TARGET_OS_OSX=1 -I$ROOT/include -I$ROOT/kernel -I$ROOT/tests/kernel-stub"
  xcrun clang $KCFLAGS -c "$ROOT/src/QcomCamBoard.c" -o "$BUILD/k_board.o"
  xcrun clang $KCFLAGS -c "$ROOT/src/QcomCamNuwa.c" -o "$BUILD/k_nuwa.o"
  xcrun clang $KCFLAGS -c "$ROOT/src/QcomCamSensor.c" -o "$BUILD/k_sensor.o"
  xcrun clang $KCFLAGS -c "$ROOT/src/QcomCamCsiphy.c" -o "$BUILD/k_csiphy.o"
  xcrun clang $KCFLAGS -c "$ROOT/src/QcomCamIsp.c" -o "$BUILD/k_isp.o"
  xcrun clang $KCFLAGS -c "$ROOT/src/QcomCamHw.c" -o "$BUILD/k_hw.o"
  xcrun clang $KCFLAGS -c "$ROOT/src/QcomCamCci.c" -o "$BUILD/k_cci.o"
  xcrun clang $KCFLAGS -c "$ROOT/src/QcomCamCsid.c" -o "$BUILD/k_csid.o"
  xcrun clang $KCFLAGS -c "$ROOT/src/QcomCamVfe.c" -o "$BUILD/k_vfe.o"
  xcrun clang $KCFLAGS -c "$ROOT/src/QcomCamPipeline.c" -o "$BUILD/k_pipeline.o"
  xcrun clang++ $KCXXFLAGS -c "$ROOT/kernel/QcomCameraDarwin.cpp" -o "$BUILD/k_darwin.o"

  echo "--- Section sizes (must keep large tables in __DATA,__firmware, 0 B in __TEXT,__const) ---"
  for obj in k_sensor.o k_csiphy.o k_isp.o; do
    xcrun size -m "$BUILD/$obj"
    TEXT_CONST=$(xcrun size -m "$BUILD/$obj" | awk '/Section \(__TEXT, __const\):/{print $4; exit}')
    FW_DATA=$(xcrun size -m "$BUILD/$obj" | awk '/Section \(__DATA, __firmware\):/{print $4; exit}')
    if [[ "${TEXT_CONST:-0}" != "0" ]]; then
      echo "ERROR: $obj placed ${TEXT_CONST} B in __TEXT,__const (expected 0)" >&2
      exit 1
    fi
    if [[ -z "${FW_DATA:-}" || "${FW_DATA}" == "0" ]]; then
      echo "ERROR: $obj placed 0 B in __DATA,__firmware" >&2
      exit 1
    fi
  done
else
  echo "Skipping Darwin arm64e size check on $(uname -s); syntax-checking with cc/c++..."
  for src in "${CORE_SRCS[@]}"; do
    obj="$BUILD/k_$(basename "${src%.c}").o"
    "$CC" -std=c11 -Oz -Wall -Wextra -Werror -fno-builtin -fno-common -I"$ROOT/include" -c "$src" -o "$obj"
  done
  "$CXX" -std=c++20 -Oz -Wall -Wextra -Werror -fno-builtin -fno-common -fno-exceptions -I"$ROOT/include" -I"$ROOT/kernel" -I"$ROOT/tests/kernel-stub" -c "$ROOT/kernel/QcomCameraDarwin.cpp" -o "$BUILD/k_darwin.o"
fi

echo "[3/3] Running mainline register cross-check..."
python3 "$ROOT/tools/verify-mainline.py"

echo "ALL CHECKS PASSED"
