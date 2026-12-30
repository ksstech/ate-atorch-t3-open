#!/usr/bin/env bash
# Pack a built or downloaded ATORCH T3 Release app.bin into a flashable slot using your local OEM template.
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
#
# Usage: scripts/pack_slot.sh <app.bin> [template] [out_slot]
#   app.bin    Path to unpacked Release app.bin (e.g. downloaded from GitHub Releases)
#   template   Path to 0x000000..0x138000 local OEM template (default: .ref/t3_oem_slot_template_138000.bin,
#              or .ref/xt369p_oem_slot_template_138000.bin with MODEL=XT369P)
#   out_slot   Output packed slot path (default: build/t3-f1-scpi-slot.bin or build/xt369p-f1-scpi-slot.bin)
#
# Environment variables:
#   MODEL=T3|XT369P        Meter the app.bin is for (default: T3)
#   ALLOW_UNPINNED_REF=0|1 Bypass .ref/Open-Atorch-T3 commit pin check (default: 0)
set -euo pipefail

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" || $# -lt 1 ]]; then
    sed -n '2,14p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
    [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]] && exit 0 || exit 2
fi

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REF_DIR="${REPO_ROOT}/.ref/Open-Atorch-T3"
MODEL="${MODEL:-T3}"
case "${MODEL}" in
    T3)     PREFIX=t3 ;;
    XT369P) PREFIX=xt369p ;;
    *) echo "[pack_slot] ERROR: MODEL must be 'T3' or 'XT369P', got '${MODEL}'." >&2; exit 1 ;;
esac
APP_BIN="$1"
TEMPLATE="${2:-${REPO_ROOT}/.ref/${PREFIX}_oem_slot_template_138000.bin}"
OUT_SLOT="${3:-${REPO_ROOT}/build/${PREFIX}-f1-scpi-slot.bin}"
EXPECTED_REF_SHA="b60c326"
ALLOW_UNPINNED_REF="${ALLOW_UNPINNED_REF:-0}"

if [[ ! -f "${APP_BIN}" ]]; then
    echo "[pack_slot] ERROR: app.bin not found: ${APP_BIN}" >&2
    exit 1
fi
if [[ ! -f "${TEMPLATE}" ]]; then
    echo "[pack_slot] ERROR: OEM slot template not found: ${TEMPLATE}" >&2
    echo "[pack_slot] Extract it from your own 2 MB backup first — see docs/INSTALL.md." >&2
    exit 1
fi

if [[ -d "${REF_DIR}/.git" ]]; then
    ACTUAL_REF_SHA="$(git -C "${REF_DIR}" rev-parse --short=7 HEAD)"
    if [[ "${ACTUAL_REF_SHA}" != "${EXPECTED_REF_SHA}" && "${ALLOW_UNPINNED_REF}" != "1" ]]; then
        echo "[pack_slot] ERROR: .ref/Open-Atorch-T3 is at ${ACTUAL_REF_SHA}, expected pinned ${EXPECTED_REF_SHA}." >&2
        echo "[pack_slot] Run: git -C ${REF_DIR} checkout ${EXPECTED_REF_SHA} (or set ALLOW_UNPINNED_REF=1)" >&2
        exit 1
    fi
elif [[ "${ALLOW_UNPINNED_REF}" != "1" ]]; then
    echo "[pack_slot] ERROR: ${REF_DIR}/.git is missing; cannot verify pinned ref ${EXPECTED_REF_SHA}." >&2
    echo "[pack_slot] Clone Open-Atorch-T3 and checkout ${EXPECTED_REF_SHA} (or set ALLOW_UNPINNED_REF=1)." >&2
    exit 1
fi

echo "[pack_slot] Packing ${APP_BIN} ($(sha256sum "${APP_BIN}" | awk '{print $1}'))..."
python3 "${REPO_ROOT}/scripts/t3_model.py" --app "${APP_BIN}" --template "${TEMPLATE}" --model "${MODEL}"
mkdir -p "$(dirname "${OUT_SLOT}")"
python3 "${REF_DIR}/scripts/pack_t3_slot.py" --self-test --template "${TEMPLATE}" --app "${APP_BIN}" --out "${OUT_SLOT}"
python3 "${REPO_ROOT}/scripts/patch_slot_header.py" --slot "${OUT_SLOT}"
echo "[pack_slot] Packed slot SHA-256: $(sha256sum "${OUT_SLOT}")"
