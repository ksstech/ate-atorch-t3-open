#!/usr/bin/env bash
# Build ATORCH T3 Open Firmware (F1 + BLE NUS SCPI) in Docker or Podman on Linux.
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
#
# Usage: scripts/build_f1.sh [template] [out_slot]
#   template   Path to 0x000000..0x138000 slot template (default: .ref/t3_oem_slot_template_138000.bin,
#              or .ref/xt369p_oem_slot_template_138000.bin with MODEL=XT369P)
#   out_slot   Output packed slot path (default: build/t3-f1-scpi-slot.bin or build/xt369p-f1-scpi-slot.bin)
#
# Environment variables:
#   MODEL=T3|XT369P        Meter to build for (default: T3)
#   PACK=0|1               Pack slot image with OEM template; 0 stops at app.bin (default: 1)
#   JOBS=<n>               Parallel make jobs inside the container (default: nproc)
#   CLEAN=0|1              Run make clean before compiling (default: 0)
#   ALLOW_UNPINNED_REF=0|1 Bypass .ref/Open-Atorch-T3 commit pin check (default: 0)
#   CONTAINER_ENGINE=docker|podman  Container engine (default: docker if installed, else podman)
set -euo pipefail

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
    sed -n '2,17p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
    exit 0
fi

if [[ -n "${BUILD_DIAGS:-}" ]]; then
    echo "[build_f1] WARNING: BUILD_DIAGS is deprecated and ignored; v0.5.2 builds a single unified firmware image." >&2
fi

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REF_DIR="${REPO_ROOT}/.ref/Open-Atorch-T3"
export MODEL="${MODEL:-T3}"
case "${MODEL}" in
    T3)     PREFIX=t3 ;;
    XT369P) PREFIX=xt369p ;;
    *) echo "[build_f1] ERROR: MODEL must be 'T3' or 'XT369P', got '${MODEL}'." >&2; exit 1 ;;
esac
TEMPLATE="${1:-${REPO_ROOT}/.ref/${PREFIX}_oem_slot_template_138000.bin}"
OUT_SLOT="${2:-${REPO_ROOT}/build/${PREFIX}-f1-scpi-slot.bin}"
JOBS="${JOBS:-$(nproc)}"
CLEAN="${CLEAN:-0}"
PACK="${PACK:-1}"
EXPECTED_REF_SHA="b60c326"
ALLOW_UNPINNED_REF="${ALLOW_UNPINNED_REF:-0}"

if [[ -d "${REF_DIR}/.git" ]]; then
    ACTUAL_REF_SHA="$(git -C "${REF_DIR}" rev-parse --short=7 HEAD)"
    if [[ "${ACTUAL_REF_SHA}" != "${EXPECTED_REF_SHA}" && "${ALLOW_UNPINNED_REF}" != "1" ]]; then
        echo "[build_f1] ERROR: .ref/Open-Atorch-T3 is at ${ACTUAL_REF_SHA}, expected pinned ${EXPECTED_REF_SHA}." >&2
        echo "[build_f1] Run: git -C ${REF_DIR} checkout ${EXPECTED_REF_SHA} (or set ALLOW_UNPINNED_REF=1)" >&2
        exit 1
    fi
elif [[ "${ALLOW_UNPINNED_REF}" != "1" ]]; then
    echo "[build_f1] ERROR: ${REF_DIR}/.git is missing; cannot verify pinned ref ${EXPECTED_REF_SHA}." >&2
    echo "[build_f1] Clone Open-Atorch-T3 and checkout ${EXPECTED_REF_SHA} (or set ALLOW_UNPINNED_REF=1)." >&2
    exit 1
fi

ENGINE="${CONTAINER_ENGINE:-}"
if [[ -z "${ENGINE}" ]]; then
    if command -v docker >/dev/null 2>&1; then ENGINE=docker; else ENGINE=podman; fi
fi
if [[ "${ENGINE}" != "docker" && "${ENGINE}" != "podman" ]]; then
    echo "[build_f1] ERROR: CONTAINER_ENGINE must be 'docker' or 'podman', got '${ENGINE}'." >&2
    exit 1
fi
if ! command -v "${ENGINE}" >/dev/null 2>&1; then
    echo "[build_f1] ERROR: ${ENGINE} is not installed (Docker or Podman is required)." >&2
    exit 1
fi

# JieLi's pi32v2 LTO linker needs a high open-file limit.
NOFILE=65536
VOL_OPTS=""
if [[ "${ENGINE}" == "podman" ]]; then
    # Private SELinux label, needed on enforcing hosts such as Fedora. No effect without SELinux.
    VOL_OPTS=":Z"
fi
if [[ "${ENGINE}" == "podman" && "${EUID}" -ne 0 ]]; then
    # Rootless Podman cannot raise the limit above the caller's hard limit.
    HARD_NOFILE="$(ulimit -Hn)"
    if [[ "${HARD_NOFILE}" != "unlimited" ]] && (( HARD_NOFILE < NOFILE )); then
        echo "[build_f1] WARNING: open-file hard limit is ${HARD_NOFILE} (< ${NOFILE}); linking may fail." >&2
        NOFILE="${HARD_NOFILE}"
    fi
    # Rootless Podman cannot overwrite root-owned files left by earlier Docker builds.
    # Files owned by a subordinate UID (e.g. 100999) come from Podman itself and are fine.
    ROOT_FILE="$(find "${REF_DIR}" -user 0 -print -quit)"
    if [[ -n "${ROOT_FILE}" ]]; then
        echo "[build_f1] ERROR: ${ROOT_FILE} is owned by root (probably left by a Docker build)." >&2
        echo "[build_f1] Run: sudo chown -R \"\$(id -u):\$(id -g)\" \"${REF_DIR}\"" >&2
        exit 1
    fi
fi

python3 "${REPO_ROOT}/scripts/fetch_sdk.py" --verify-only --dest "${REF_DIR}/sdk/ac707n"

python3 "${REPO_ROOT}/scripts/apply_f1_overlay.py"

if ! "${ENGINE}" image inspect t3-ac707n-builder:latest >/dev/null 2>&1; then
    echo "[build_f1] Building pinned ${ENGINE} image t3-ac707n-builder:latest..."
    "${ENGINE}" build --platform linux/amd64 -t t3-ac707n-builder:latest -f "${REPO_ROOT}/docker/Dockerfile.builder" "${REPO_ROOT}/docker"
fi

CLEAN_CMD=""
if [[ "${CLEAN}" == "1" ]]; then
    CLEAN_CMD="make -C /workspace/sdk/ac707n/SDK clean && "
fi

echo "[build_f1] Compiling AC707N unified F1 + BLE NUS SCPI firmware for ${MODEL} in ${ENGINE} (PACK=${PACK}, jobs=${JOBS})..."
"${ENGINE}" run --rm -i --platform linux/amd64 \
    --ulimit "nofile=${NOFILE}:${NOFILE}" \
    -v "${REF_DIR}:/workspace${VOL_OPTS}" -w /workspace \
    t3-ac707n-builder:latest bash -lc \
    "mkdir -p /workspace/sdk/ac707n/SDK/tools/linux && cp -an /opt/jieli/postbuild/. /workspace/sdk/ac707n/SDK/tools/linux/ && rm -rf /workspace/sdk/ac707n/SDK/objs/apps/watch/t3_f1 && ${CLEAN_CMD}make -C /workspace/sdk/ac707n/SDK -j${JOBS}"

APP_BIN="${REF_DIR}/sdk/ac707n/SDK/cpu/br35/tools/app.bin"
if [[ ! -f "${APP_BIN}" ]]; then
    echo "[build_f1] ERROR: ${APP_BIN} missing!" >&2
    exit 1
fi
APP_SIZE="$(stat -c%s "${APP_BIN}")"
APP_SHA="$(sha256sum "${APP_BIN}" | awk '{print $1}')"
echo "[build_f1] Built app.bin: ${APP_SIZE} bytes (${APP_SHA})"
python3 "${REPO_ROOT}/scripts/t3_model.py" --app "${APP_BIN}" --model "${MODEL}"

if [[ "${PACK}" == "0" ]]; then
    echo "[build_f1] PACK=0: skipping OEM slot packing."
    exit 0
fi

python3 "${REPO_ROOT}/scripts/t3_model.py" --app "${APP_BIN}" --template "${TEMPLATE}"
mkdir -p "$(dirname "${OUT_SLOT}")"
python3 "${REF_DIR}/scripts/pack_t3_slot.py" --self-test --template "${TEMPLATE}" --app "${APP_BIN}" --out "${OUT_SLOT}"
python3 "${REPO_ROOT}/scripts/patch_slot_header.py" --slot "${OUT_SLOT}"
echo "[build_f1] Packed slot SHA-256: $(sha256sum "${OUT_SLOT}")"
