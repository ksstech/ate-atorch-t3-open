#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
# Idempotent installer for the unified ATORCH T3 BLE -> TCP SCPI + RFC 5424 Syslog gateway.
# Reads Syslog destination from /etc/t3-ble-gateway.conf (never via CLI args).
#
# Usage:
#   sudo T3_MAC=AA:BB:CC:DD:EE:FF GW_USER=pi T3_PORT=5026 ./install-gateway.sh
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
T3_MAC="${T3_MAC:-}"
T3_PORT="${T3_PORT:-5026}"
GW_USER="${GW_USER:-${SUDO_USER:-pi}}"
VENV_DIR="/home/${GW_USER}/t3-scpi-gw/.venv"
CONF_FILE="/etc/t3-ble-gateway.conf"

if [ "$(id -u)" -ne 0 ]; then
    echo "Run as root (sudo T3_MAC=AA:BB:CC:DD:EE:FF $0)" >&2
    exit 1
fi

if ! [[ "${GW_USER}" =~ ^[a-z_][a-z0-9_-]{0,31}$ ]] || ! id -u "${GW_USER}" >/dev/null 2>&1; then
    echo "ERROR: Invalid or nonexistent GW_USER '${GW_USER}'" >&2
    exit 1
fi

if ! [ -f "${CONF_FILE}" ]; then
    if [ -z "${T3_MAC}" ] || ! [[ "${T3_MAC}" =~ ^([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}$ ]]; then
        echo "ERROR: Create ${CONF_FILE} first or set valid T3_MAC=AA:BB:CC:DD:EE:FF" >&2
        exit 1
    fi
    if ! [[ "${T3_PORT}" =~ ^[0-9]+$ ]] || [ "${T3_PORT}" -lt 1024 ] || [ "${T3_PORT}" -gt 65535 ]; then
        echo "ERROR: Invalid T3_PORT '${T3_PORT}' (expected 1024..65535)" >&2
        exit 1
    fi
    sed "s/mac = AA:BB:CC:DD:EE:FF/mac = ${T3_MAC}/; s/port = 5026/port = ${T3_PORT}/" \
        "${SCRIPT_DIR}/t3-ble-gateway.conf.example" > "${CONF_FILE}"
    chmod 0644 "${CONF_FILE}"
    echo "[install-gateway] Created ${CONF_FILE} (edit [syslog] to enable RFC 5424 forwarding)."
else
    echo "[install-gateway] Preserving existing ${CONF_FILE}."
fi

echo "[install-gateway] Ensuring bleak venv at ${VENV_DIR}..."
if ! "${VENV_DIR}/bin/python" -c "import bleak" 2>/dev/null; then
    sudo -u "${GW_USER}" python3 -m venv "${VENV_DIR}"
    sudo -u "${GW_USER}" "${VENV_DIR}/bin/pip" install -q "bleak>=0.22"
fi

install -m 0755 "${SCRIPT_DIR}/t3-ble-gateway.py" /usr/local/bin/t3-ble-gateway.py
install -m 0755 "${SCRIPT_DIR}/t3-scpi-healthcheck.py" /usr/local/bin/t3-scpi-healthcheck.py
sed "s/__GW_USER__/${GW_USER}/g" \
    "${SCRIPT_DIR}/t3-ble-gateway.service" > /etc/systemd/system/t3-ble-gateway.service
sed "s/--port 5026/--port ${T3_PORT}/g" \
    "${SCRIPT_DIR}/t3-scpi-healthcheck.service" > /etc/systemd/system/t3-scpi-healthcheck.service
install -m 0644 "${SCRIPT_DIR}/t3-scpi-healthcheck.timer" /etc/systemd/system/t3-scpi-healthcheck.timer

# Retire legacy t3-ble-serial.service if present (never edit /etc/ser2net.yaml automatically).
if [ -f /etc/systemd/system/t3-ble-serial.service ] || systemctl list-unit-files t3-ble-serial.service >/dev/null 2>&1; then
    echo "[install-gateway] Retiring legacy t3-ble-serial.service..."
    systemctl disable --now t3-ble-serial.service 2>/dev/null || true
    if [ -f /etc/systemd/system/t3-ble-serial.service ]; then
        rm -f /etc/systemd/system/t3-ble-serial.service
        echo "[install-gateway] Removed /etc/systemd/system/t3-ble-serial.service."
    fi
fi
if ! systemctl is-active --quiet t3-ble-gateway.service 2>/dev/null; then
    if ss -tlnH "sport = :${T3_PORT}" 2>/dev/null | grep -q .; then
        echo "ERROR: TCP port ${T3_PORT} is already in use by another process." >&2
        echo "Free port ${T3_PORT} (without disturbing unrelated services on other ports) and re-run this installer." >&2
        exit 1
    fi
fi

systemctl daemon-reload
systemctl enable --now t3-ble-gateway.service
systemctl enable --now t3-scpi-healthcheck.timer
