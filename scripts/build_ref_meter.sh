#!/usr/bin/env bash
# Build unmodified reference Open-Atorch-T3 "meter" project in Docker on Linux.
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REF_DIR="${REPO_ROOT}/.ref/Open-Atorch-T3"
TEMPLATE="${1:-${REPO_ROOT}/.ref/t3_oem_slot_template_138000.bin}"
OUT_SLOT="${2:-${REPO_ROOT}/build/ref-t3-meter-fw-slot.bin}"
JOBS="${JOBS:-$(nproc)}"

if [[ ! -d "${REF_DIR}" ]]; then
    echo "[build_ref_meter] ERROR: ${REF_DIR} missing. Clone Open-Atorch-T3 there first." >&2
    exit 1
fi
if [[ ! -f "${REF_DIR}/sdk/ac707n/SDK/Makefile" ]]; then
    echo "[build_ref_meter] ERROR: SDK missing at ${REF_DIR}/sdk/ac707n/SDK/Makefile." >&2
    echo "  Run: python3 ${REPO_ROOT}/scripts/fetch_sdk.py --dest ${REF_DIR}/sdk/ac707n" >&2
    exit 1
fi

echo "[build_ref_meter] Applying shared/t3-bsp overlay (meter)..."
python3 "${REF_DIR}/scripts/apply_t3_bsp.py" --project meter

if docker compose version >/dev/null 2>&1; then
    DC=(docker compose)
elif command -v docker-compose >/dev/null 2>&1; then
    DC=(docker-compose)
else
    echo "[build_ref_meter] ERROR: neither 'docker compose' nor 'docker-compose' found." >&2
    exit 1
fi

echo "[build_ref_meter] Building Docker image (if needed) and compiling AC707N SDK (jobs=${JOBS})..."
"${DC[@]}" -f "${REF_DIR}/docker-compose.yml" build builder
"${DC[@]}" -f "${REF_DIR}/docker-compose.yml" run --rm builder bash -lc \
    "mkdir -p /workspace/sdk/ac707n/SDK/tools/linux && cp -an /opt/jieli/postbuild/. /workspace/sdk/ac707n/SDK/tools/linux/ && make -C /workspace/sdk/ac707n/SDK -j${JOBS}"

APP_BIN="${REF_DIR}/sdk/ac707n/SDK/cpu/br35/tools/app.bin"
if [[ ! -f "${APP_BIN}" ]]; then
    echo "[build_ref_meter] ERROR: build finished but ${APP_BIN} was not produced." >&2
    exit 1
fi
echo "[build_ref_meter] Built app.bin: $(stat -c%s "${APP_BIN}") bytes ($(sha256sum "${APP_BIN}" | awk '{print $1}'))"

if [[ -f "${TEMPLATE}" ]]; then
    mkdir -p "$(dirname "${OUT_SLOT}")"
    python3 "${REF_DIR}/scripts/pack_t3_slot.py" --self-test --template "${TEMPLATE}" --app "${APP_BIN}" --out "${OUT_SLOT}"
    echo "[build_ref_meter] Packed slot SHA-256: $(sha256sum "${OUT_SLOT}")"
else
    echo "[build_ref_meter] NOTE: template ${TEMPLATE} not found yet; skipping slot packing."
fi
