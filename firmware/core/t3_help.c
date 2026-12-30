/*
 * ATORCH T3 Open Firmware — XIP SCPI Help Document & Word-Wrapped Formatter
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_help.h"
#include "help.h"

#include <stdio.h>
#include <string.h>

static t3_help_diag_fn s_diag_fn   = NULL;
static t3_help_lock_fn s_lock_fn   = NULL;
static t3_help_lock_fn s_unlock_fn = NULL;
static void           *s_cb_ctx    = NULL;
static uint8_t         s_inited    = 0U;

/* XIP-resident SCPI & UI reference (9 topics for 3x3 matrix, dynamic data-sec="diag"). */
static const char s_t3_help_html[] =
    "<section id=\"ieee\" data-title=\"IEEE / *\">"
      "<h1>IEEE 488.2 &amp; STATUS</h1>"
      "<p><code>*IDN?</code> ID string (SN=BT MAC)</p>"
      "<p><code>*RST</code> Reset volatile state</p>"
      "<p><code>*CLS</code> Clear errors, ESR, STAT</p>"
      "<p><code>*ESE &lt;n&gt;|?</code> <code>*ESR?</code> Event reg</p>"
      "<p><code>*SRE &lt;n&gt;|?</code> <code>*STB?</code> Status byte</p>"
      "<p><code>*OPC</code> <code>*OPC?</code> <code>*TST?</code> <code>*WAI</code></p>"
      "<p><code>STAT:OPER|QUES:EVEN?|COND?|ENAB</code></p>"
      "<p><code>STAT:PRES</code> Reset enable regs</p>"
    "</section>"
    "<section id=\"syst\" data-title=\"SYSTEM\">"
      "<h1>SYSTEM &amp; CLOCK</h1>"
      "<p><code>SYST:ERR?</code> <code>SYST:ERR:COUN?</code></p>"
      "<p><code>SYST:VERS?</code> <code>SYST:UPT?</code></p>"
      "<p><code>SYST:INF:URL?</code> Source URL</p>"
      "<p><code>SYST:DATE &lt;y,m,d&gt;</code> <code>TIME &lt;h,m,s&gt;</code></p>"
      "<p><code>SYST:TIME:EPOCH &lt;s.mmm&gt;</code> <code>SYNC?</code></p>"
      "<p><code>SYST:LOCK ON|OFF</code> <code>LOCK:REAS?</code></p>"
      "<p><code>SYST:LOG:COUN?|POP?|CLE</code></p>"
      "<p><code>SYST:DEB:LEV &lt;0..3&gt;</code> <code>DIAG ON|OFF</code></p>"
      "<p><code>SYST:DIAG:MEM?|MEM:PEAK?|STAC?</code></p>"
      "<p><code>SYST:OTA:BEG|DATA|POS?|VER?|COMM</code></p>"
      "<p><code>SYST:OTA:ABOR|STAT?</code> BLE OTA</p>"
      "<p><code>SYST:COMM:BLE:PEER?|ACL*</code></p>"
      "<p><code>SYST:HELP:TOP?</code> <code>HELP? [&lt;id&gt;,n]</code></p>"
    "</section>"
    "<section id=\"disp\" data-title=\"DISPLAY\">"
      "<h1>DISPLAY &amp; POPUP</h1>"
      "<p><code>DISP:HOME HERO|MINMAX|BIG|0..2</code></p>"
      "<p>Tap HOME body for next layout</p>"
      "<p><code>DISP:THEM &lt;name&gt;|0..5</code> <code>THEM:CAT?</code></p>"
      "<p><code>DISP:FONT SMOOTH|PIXEL</code></p>"
      "<p><code>DISP:UNIT ON|OFF</code> V/A/W on HOME</p>"
      "<p><code>DISP:ROT AUTO|0|90|180|270</code></p>"
      "<p><code>DISP:TEXT \"&lt;msg&gt;\"[,s[,vib]]</code></p>"
      "<p>4x24 lines sep by |, 0..600s, 0..500ms</p>"
      "<p><code>DISP:TEXT?</code> ACTIVE,REM_S,ACK</p>"
      "<p><code>DISP:TEXT:CLE</code> Close popup</p>"
    "</section>"
    "<section id=\"meas\" data-title=\"MEASURE\">"
      "<h1>LIVE MEASUREMENTS</h1>"
      "<p><b>+A</b> = Bot IN &rarr; Top OUT</p>"
      "<p><code>FETCh?</code> V,A,W,Ah,Wh,D+,D-,C</p>"
      "<p><code>MEAS:VOLT?</code> <code>CURR?</code> <code>POW?</code> <code>RES?</code></p>"
      "<p><code>MEAS:VOLT:MIN?|MAX?</code> <code>CURR:MAX?</code></p>"
      "<p><code>MEAS:POW:MAX?</code> <code>TEMP?</code></p>"
      "<p><code>MEAS:VOLT:RIPP?</code> <code>FREQ:RIPP?</code></p>"
      "<p><code>MEAS:VOLT:DPL?</code> <code>DMIN?</code></p>"
      "<p><code>MEAS:PRES?</code> <code>ALT?</code> (hPa, m)</p>"
    "</section>"
    "<section id=\"sens\" data-title=\"SENSE\">"
      "<h1>ACCUM &amp; SAMPLER</h1>"
      "<p><code>SENS:CHAR?</code> (Ah) <code>ENER?</code> (Wh)</p>"
      "<p><code>SENS:TIME?</code> <code>TIME:SESS?</code></p>"
      "<p><code>SENS:ACC:RES</code> Clear Ah/Wh/minmax</p>"
      "<p><code>SENS:CURR:ZERO</code> <code>ZERO:TIME?</code></p>"
      "<p><code>SENS:CURR:DEAD &lt;0..10&gt;</code> (mA)</p>"
      "<p><code>SENS:AVER:COUN &lt;1..128&gt;</code></p>"
      "<p><code>SENS:AVER:CTIM &lt;140..8244&gt;</code> (us)</p>"
      "<p><code>SENS:SAMP:RATE &lt;10..500&gt;</code> (Hz)</p>"
      "<p><code>SENS:SAMP:STAT?</code> <code>PRES:ZERO</code></p>"
    "</section>"
    "<section id=\"vib\" data-title=\"VIB/IMU\">"
      "<h1>VIBRATION &amp; ATTITUDE</h1>"
      "<p><code>SENS:VIB:STAT ON|OFF</code></p>"
      "<p><code>SENS:VIB:RANG &lt;2|4|8|16&gt;</code> (g)</p>"
      "<p><code>SENS:VIB:THR &lt;mg&gt;</code> <code>STATUS?</code></p>"
      "<p><code>MEAS:VIB:RMS?|PEAK?|ACC?</code></p>"
      "<p><code>MEAS:ORI?</code> <code>ORI:STAT?</code></p>"
      "<p><code>SENS:ORI:ZERO[:CLE]</code> Tare</p>"
      "<p><code>SENS:ACC:CAL ox,oy,oz,gx,gy,gz</code></p>"
      "<p><code>SENS:ACC:CAL:CLE</code></p>"
    "</section>"
    "<section id=\"mic\" data-title=\"MIC/AUD\">"
      "<h1>MIC &amp; AUDIO CAPTURE</h1>"
      "<p><code>SENS:MIC:STAT ON|OFF</code></p>"
      "<p><code>SENS:MIC:GAIN &lt;0..5&gt;</code> <code>DCC &lt;0..15&gt;</code></p>"
      "<p><code>SENS:MIC:SRAT &lt;8000..48000&gt;</code></p>"
      "<p><code>SENS:MIC:FFT:SIZE &lt;64..512&gt;</code></p>"
      "<p><code>SENS:MIC:FFT:WIND RECT|HANN</code></p>"
      "<p><code>SENS:MIC:LIM:LOW|HIGH</code> <code>HYST</code> <code>DWEL</code></p>"
      "<p><code>MEAS:MIC:LEV?|ZONE?|FREQ?|SPEC?</code></p>"
      "<p><code>AUD:CAP:MODE|FORM|DUR|STAT?</code></p>"
      "<p><code>AUD:CAP:STAR|STOP</code> (needs REC ARM)</p>"
    "</section>"
    "<section id=\"cal\" data-title=\"CAL/LOG\">"
      "<h1>NVCAL &amp; LITTLEFS LOG</h1>"
      "<p><code>CAL:STOR</code> <code>LOAD</code> <code>STAT?</code> <code>OEM?</code></p>"
      "<p><code>SENS:RIPP:CAL g,off[,fhp,flp]</code></p>"
      "<p><code>MMEM:STAT?</code> <code>CAT? [dir]</code></p>"
      "<p><code>MMEM:DATA:HEX? \"&lt;p&gt;\",off,len</code></p>"
      "<p><code>MMEM:DEL \"&lt;p&gt;\"</code> <code>MMEM:FORM</code></p>"
      "<p><code>DATA:LOG:INT &lt;100..60000&gt;</code></p>"
      "<p><code>DATA:LOG:MODE CIRC|STOP</code></p>"
      "<p><code>DATA:LOG:MAXS &lt;16384..655360&gt;</code></p>"
      "<p><code>DATA:LOG:EVEN ON|OFF</code> <code>STAT?</code></p>"
      "<p><code>DATA:LOG:STAR|STOP|CLE|READ?</code></p>"
    "</section>"
    "<section id=\"syn\" data-title=\"SYNTAX\">"
      "<h1>SCPI SYNTAX &amp; ERRORS</h1>"
      "<p>End lines with LF/CR; max 256 B; ; sep</p>"
      "<p><code>-102</code> Syntax  <code>-104</code> Data type</p>"
      "<p><code>-109</code> Missing <code>-113</code> Bad header</p>"
      "<p><code>-200</code> Exec    <code>-221</code> Conflict/Lock</p>"
      "<p><code>-222</code> Range   <code>-224</code> Bad value</p>"
      "<p><code>-241</code> No HW   <code>-256</code> No file</p>"
      "<div data-sec=\"diag\">"
        "<h2>DIAG UNLOCKED (ON)</h2>"
        "<p><code>DIAG:TOUC:TAP|SWIP</code> <code>KEY L|R</code></p>"
        "<p><code>DIAG:UI:PAGE|STAT?</code> <code>ROT</code></p>"
        "<p><code>DIAG:I2C:SCAN?|MODE|STR|STATs?</code></p>"
        "<p><code>DIAG:MEM?</code> <code>LOG:BURS</code> <code>VIB:*</code></p>"
        "<p><code>DIAG:MIC:*</code> <code>DCAC:*</code> <code>AUD:*</code> <code>LCD:*</code></p>"
        "<p><code>DIAG:OTA:SPIP?</code> SPI0 JEDEC/probe</p>"
        "<p><code>DIAG:OTA:LAST?</code> <code>DIAG:CRAS?</code> <code>CLE</code></p>"
        "<p><code>SYST:INF:BUILD?</code> <code>SYST:REB</code></p>"
      "</div>"
      "<div data-sec=\"!diag\">"
        "<h2>DIAG LOCKED (OFF)</h2>"
        "<p>Send <code>SYST:DIAG ON</code> to unlock <code>DIAG:*</code> &amp; <code>MMEM:FORM</code></p>"
      "</div>"
    "</section>";

static bool help_sec_cb(const char *name)
{
    if (name && strcmp(name, "diag") == 0) {
        return (s_diag_fn && s_diag_fn(s_cb_ctx)) ? true : false;
    }
    return true;
}

static void help_lock(void)
{
    if (s_lock_fn) s_lock_fn(s_cb_ctx);
}

static void help_unlock(void)
{
    if (s_unlock_fn) s_unlock_fn(s_cb_ctx);
}

int t3_help_init(t3_help_diag_fn diag_fn, t3_help_lock_fn lock_fn,
                 t3_help_lock_fn unlock_fn, void *ctx)
{
    s_diag_fn   = diag_fn;
    s_lock_fn   = lock_fn;
    s_unlock_fn = unlock_fn;
    s_cb_ctx    = ctx;
    vHelpSecCb(help_sec_cb);
    vHelpAscii(true);
    int n = xHelpInit(s_t3_help_html, sizeof(s_t3_help_html) - 1U);
    s_inited = (n > 0) ? 1U : 0U;
    return n;
}

int t3_help_topic_count(void)
{
    return s_inited ? iHelpCount() : 0;
}

int t3_help_topic_info(int idx, char *id_out, size_t id_cap,
                       char *title_out, size_t title_cap)
{
    const help_topic_t *t = s_inited ? psHelpTopic(idx) : NULL;
    if (!t) return -1;
    if (id_out && id_cap > 0U) {
        snprintf(id_out, id_cap, "%s", t->acId);
    }
    if (title_out && title_cap > 0U) {
        snprintf(title_out, title_cap, "%s", t->acTitle);
    }
    return 0;
}

static int str_eq_ci_help(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        char ca = (*a >= 'a' && *a <= 'z') ? (char)(*a - 32) : *a;
        char cb = (*b >= 'a' && *b <= 'z') ? (char)(*b - 32) : *b;
        if (ca != cb) return 0;
        a++; b++;
    }
    return (*a == '\0' && *b == '\0');
}

int t3_help_find_idx(const char *id_or_title)
{
    if (!s_inited || !id_or_title || id_or_title[0] == '\0') return -1;
    int cnt = iHelpCount();
    for (int i = 0; i < cnt; i++) {
        const help_topic_t *t = psHelpTopic(i);
        if (t && (str_eq_ci_help(t->acId, id_or_title) ||
                  str_eq_ci_help(t->acTitle, id_or_title))) {
            return i;
        }
    }
    return -1;
}

typedef struct {
    char   (*lines)[T3_HELP_LINE_STRIDE];
    uint8_t *styles;
    uint8_t  cols;
    uint8_t  win_cap;
    int32_t  start_line;
    int32_t  total_lines;
    uint8_t  ret_lines;
} help_wrap_ctx_t;

static void emit_wrapped_line(help_wrap_ctx_t *w, const char *s, size_t len, uint8_t sty)
{
    if (len > T3_HELP_COLS) len = T3_HELP_COLS;
    if (w->total_lines >= w->start_line && w->ret_lines < w->win_cap) {
        uint8_t idx = w->ret_lines++;
        memcpy(w->lines[idx], s, len);
        w->lines[idx][len] = '\0';
        if (w->styles) w->styles[idx] = sty;
    }
    w->total_lines++;
}

static uint8_t block_style(const help_block_t *b)
{
    if (b->Kind == helpB_H1 || b->Kind == helpB_H2 || b->Kind == helpB_H3) {
        return T3_HELP_STY_HEAD;
    }
    if (b->Kind == helpB_PRE) {
        return T3_HELP_STY_CODE;
    }
    for (int i = 0; i < b->nRun; i++) {
        if (b->psRun[i].Flags & helpF_CODE) return T3_HELP_STY_CODE;
    }
    for (int i = 0; i < b->nRun; i++) {
        if (b->psRun[i].Flags & helpF_BOLD) return T3_HELP_STY_BOLD;
    }
    return T3_HELP_STY_BODY;
}

static int wrap_block_cb(const help_block_t *b, void *pv)
{
    help_wrap_ctx_t *w = (help_wrap_ctx_t *)pv;
    uint8_t sty = block_style(b);
    uint8_t cols = (w->cols == 0U || w->cols > T3_HELP_COLS) ? T3_HELP_COLS : w->cols;

    const char *p = b->pcText;
    int rem = b->nText;
    while (rem > 0) {
        /* Split explicit newlines inside <br>/<pre> blocks first. */
        const char *nl = memchr(p, '\n', (size_t)rem);
        int seg_len = nl ? (int)(nl - p) : rem;
        const char *s = p;
        int slen = seg_len;
        while (slen > 0) {
            while (slen > 0 && *s == ' ') { s++; slen--; }
            if (slen == 0) break;
            if (slen <= (int)cols) {
                emit_wrapped_line(w, s, (size_t)slen, sty);
                break;
            }
            int cut = (int)cols;
            while (cut > 0 && s[cut] != ' ') {
                cut--;
            }
            int next_off = cut + 1;
            if (cut == 0) {
                cut = (int)cols;
                next_off = cut;
            }
            emit_wrapped_line(w, s, (size_t)cut, sty);
            s += next_off;
            slen -= next_off;
        }
        if (!nl) break;
        int adv = seg_len + 1;
        p += adv;
        rem -= adv;
    }
    return 0;
}

static int render_topic_window(int topic_idx,
                               int32_t start_line,
                               char (*out_lines)[T3_HELP_LINE_STRIDE],
                               uint8_t *out_styles,
                               uint8_t win_cap,
                               uint8_t cols,
                               int32_t *out_total)
{
    const help_topic_t *t = s_inited ? psHelpTopic(topic_idx) : NULL;
    if (!t || !out_lines || win_cap == 0U || start_line < 0) return -1;

    help_wrap_ctx_t w = {
        .lines       = out_lines,
        .styles      = out_styles,
        .cols        = cols,
        .win_cap     = win_cap,
        .start_line  = start_line,
        .total_lines = 0,
        .ret_lines   = 0U,
    };

    help_lock();
    int brc = xHelpBlocks(t, wrap_block_cb, &w);
    help_unlock();
    if (brc < 0) return -1;
    if (out_total) *out_total = w.total_lines;
    return (int)w.ret_lines;
}

int t3_help_render_topic(int topic_idx,
                         char (*out_lines)[T3_HELP_LINE_STRIDE],
                         uint8_t *out_styles,
                         uint8_t max_lines,
                         uint8_t cols)
{
    int32_t total = 0;
    int rc = render_topic_window(topic_idx, 0, out_lines, out_styles, max_lines, cols, &total);
    return (rc < 0) ? -1 : rc;
}

int t3_help_format_topics(char *buf, size_t cap)
{
    if (!s_inited || !buf || cap < 16U) return -200;
    int cnt = iHelpCount();
    size_t max_out = (cap - 1U < 250U) ? (cap - 1U) : 250U;
    int w = snprintf(buf, cap, "%d", cnt);
    if (w < 0 || (size_t)w > max_out) return -200;
    size_t pos = (size_t)w;

    for (int i = 0; i < cnt; i++) {
        const help_topic_t *t = psHelpTopic(i);
        if (!t) continue;
        char entry[48];
        int ew = snprintf(entry, sizeof(entry), ",\"%s:%s\"", t->acId, t->acTitle);
        if (ew < 0 || (size_t)ew >= sizeof(entry)) continue;
        if (pos + (size_t)ew > max_out) break;
        memcpy(buf + pos, entry, (size_t)ew + 1U);
        pos += (size_t)ew;
    }
    return 0;
}

int t3_help_query_topic(const char *topic, int32_t start_line, char *buf, size_t cap)
{
    if (!s_inited || !buf || cap < 32U) return -200;
    if (start_line < 0) return -222;
    int idx = t3_help_find_idx(topic);
    if (idx < 0) return -224;

    const help_topic_t *t = psHelpTopic(idx);
    if (!t) return -224;

    char win[8][T3_HELP_LINE_STRIDE];
    int32_t total = 0;
    int n = render_topic_window(idx, start_line, win, NULL, 8U, T3_HELP_COLS, &total);
    if (n < 0) return -200;

    size_t max_out = (cap - 1U < 245U) ? (cap - 1U) : 245U;
    /* Reserve up to 24 bytes for "<id>,<start>,<ret>,<total>" prefix. */
    char body[246];
    size_t bpos = 0U;
    uint8_t ret_n = 0U;
    for (int i = 0; i < n; i++) {
        size_t llen = strlen(win[i]);
        char clean[T3_HELP_LINE_STRIDE];
        for (size_t k = 0U; k < llen; k++) {
            clean[k] = (win[i][k] == '|') ? '/' : win[i][k];
        }
        clean[llen] = '\0';
        size_t need = 1U + llen; /* '|' + line */
        char hdr[32];
        int hw = snprintf(hdr, sizeof(hdr), "%s,%ld,%u,%ld",
                          t->acId, (long)start_line, (unsigned)(ret_n + 1U), (long)total);
        if (hw < 0) return -200;
        if ((size_t)hw + bpos + need > max_out) {
            break;
        }
        body[bpos++] = '|';
        memcpy(body + bpos, clean, llen);
        bpos += llen;
        ret_n++;
    }
    body[bpos] = '\0';

    int w = snprintf(buf, cap, "%s,%ld,%u,%ld%s",
                     t->acId, (long)start_line, (unsigned)ret_n, (long)total, body);
    return (w < 0 || (size_t)w > max_out) ? -200 : 0;
}
