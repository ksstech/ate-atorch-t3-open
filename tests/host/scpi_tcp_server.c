/*
 * Host TCP SCPI-RAW server (127.0.0.1:<port>) for PyVISA / nc testing
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "t3_scpi.h"

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig)
{
    (void)sig;
    g_stop = 1;
}

typedef struct {
    t3_meas_snapshot_t snap;
    t3_ble_link_info_t ble;
} mock_meter_t;

static int m_get_snap(void *ctx, t3_meas_snapshot_t *out) { *out = ((mock_meter_t *)ctx)->snap; return 0; }
static int m_reset_acc(void *ctx) {
    mock_meter_t *m = (mock_meter_t *)ctx;
    m->snap.charge_uas = 0; m->snap.energy_uws = 0; m->snap.active_time_ms = 0;
    return 0;
}
static int m_zero_curr(void *ctx) { ((mock_meter_t *)ctx)->snap.ibus_ua = 0; return 0; }
static int m_set_avg(void *ctx, uint16_t a) { ((mock_meter_t *)ctx)->snap.ina_avg_count = a; return 0; }
static int m_trig_ripp(void *ctx) { (void)ctx; return 0; }
static int m_get_ble(void *ctx, t3_ble_link_info_t *out) { *out = ((mock_meter_t *)ctx)->ble; return 0; }
static int m_reset_def(void *ctx) { ((mock_meter_t *)ctx)->snap.ina_avg_count = 4; return 0; }
static int m_self_test(void *ctx) { (void)ctx; return 0; }

static const t3_meas_ops_t s_ops = {
    .get_snapshot       = m_get_snap,
    .reset_accumulators = m_reset_acc,
    .zero_current       = m_zero_curr,
    .set_avg_count      = m_set_avg,
    .trigger_ripple     = m_trig_ripp,
    .get_ble_info       = m_get_ble,
    .reset_defaults     = m_reset_def,
    .self_test          = m_self_test,
};

static int tcp_write(const void *data, int len, void *ud)
{
    int fd = *(int *)ud;
    const uint8_t *p = (const uint8_t *)data;
    int left = len;
    while (left > 0) {
        ssize_t n = send(fd, p, (size_t)left, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        p += n;
        left -= (int)n;
    }
    return len;
}

int main(int argc, char **argv)
{
    int port = (argc > 1) ? atoi(argv[1]) : 5025;
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);

    mock_meter_t meter = {
        .snap = {
            .seq = 1, .timestamp_ms = 54321,
            .ina_valid = 1, .temp_valid = 1, .baro_valid = 1, .ripple_valid = 1,
            .vbus_uv = 5012345, .ibus_ua = 1234500, .power_uw = 6187740,
            .ina_avg_count = 4,
            .vbus_min_uv = 4990000, .vbus_max_uv = 5050000,
            .ibus_max_ua = 1500000, .power_max_uw = 7500000,
            .charge_uas = 444441600ULL, .energy_uws = 2228040000ULL,
            .active_time_ms = 120000,
            .dp_uv = 601200, .dm_uv = 598800,
            .temp_deci_c = 314, .pressure_pa = 101325,
            .ripple_vpp_uv = 35000, .ripple_freq_hz = 1000,
        },
        .ble = { .connected = 1, .mtu = 247, .notify_en = 1 },
    };

    t3_scpi_config_t cfg = {
        .serial     = "000001",
        .fw_version = "0.1.0-scpi",
        .num_chans  = 1,
        .meas_ops   = &s_ops,
        .meas_ctx   = &meter,
    };
    if (t3_scpi_global_init(&cfg) != 0) {
        fprintf(stderr, "t3_scpi_global_init failed\n");
        return 1;
    }

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { perror("socket"); return 1; }
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0) { perror("bind"); return 1; }
    if (listen(srv, 4) < 0) { perror("listen"); return 1; }
    printf("[scpi_tcp_server] Listening on 127.0.0.1:%d\n", port);
    fflush(stdout);

    while (!g_stop) {
        int cli = accept(srv, NULL, NULL);
        if (cli < 0) {
            if (errno == EINTR) continue;
            break;
        }
        setsockopt(cli, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

        t3_scpi_chan_t ch;
        t3_scpi_chan_init(&ch, 0, tcp_write, &cli);

        uint8_t buf[256];
        for (;;) {
            ssize_t n = recv(cli, buf, sizeof(buf), 0);
            if (n <= 0) break;
            t3_scpi_chan_feed(&ch, buf, (size_t)n);
        }
        close(cli);
    }

    close(srv);
    return 0;
}
