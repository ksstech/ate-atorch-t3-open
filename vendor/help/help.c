// help.c - z-comp help core. See include/help.h. Plain C: no ESP-IDF, no LVGL (host tests: test/run.sh).
//
// One walker serves both outputs. It tokenises a body into text, tags and comments, removes hidden elements (data-sec
// off) with their content, turns links to hidden or unknown topics into plain text, and expands data-gen blocks. The
// HTML output echoes what remains; the block output builds decoded text with runs (help.h "blocks").

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "help.h"

#define helpGEN_MAX			16384						// generated content per data-gen block (blocks walk)
#define helpTAG_MAX			12

// ############################################ state ##############################################

static const char * pcDoc;
static size_t nDoc;
static help_topic_t asTopic[helpMAX_TOPICS];
static int nTopic;
static help_sec_cb_t pfSecCb;
static help_gen_cb_t pfGenCb;
static struct { char acName[helpSEC_LEN]; bool bOn; } asOver[helpMAX_OVERRIDE];
static int nOver;

// ########################################### helpers #############################################

static bool bSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static char cLow(char c) { return (c >= 'A' && c <= 'Z') ? (char) (c - 'A' + 'a') : c; }

static const char * pcFind(const char * p, const char * e, const char * pcS) {	// first pcS in [p, e), or NULL
	size_t n = strlen(pcS);
	for (; p + n <= e; ++p) if (memcmp(p, pcS, n) == 0) return p;
	return NULL;
}

// Attribute pcName of a tag: [p, e) = the text after the tag name up to '>'. Value copied to pcOut (NUL-terminated).
// Returns the value length, or -1 when absent.
static int xAttr(const char * p, const char * e, const char * pcName, char * pcOut, int nOut) {
	size_t nName = strlen(pcName);
	while (p < e) {
		while (p < e && (bSpace(*p) || *p == '/')) ++p;
		const char * n0 = p;
		while (p < e && !bSpace(*p) && *p != '=' && *p != '/') ++p;
		size_t nN = (size_t) (p - n0);
		while (p < e && bSpace(*p)) ++p;
		const char * v0 = NULL;
		size_t nV = 0;
		if (p < e && *p == '=') {
			++p;
			while (p < e && bSpace(*p)) ++p;
			if (p < e && (*p == '"' || *p == '\'')) {
				char q = *p++;
				v0 = p;
				while (p < e && *p != q) ++p;
				nV = (size_t) (p - v0);
				if (p < e) ++p;
			} else {
				v0 = p;
				while (p < e && !bSpace(*p)) ++p;
				nV = (size_t) (p - v0);
			}
		}
		if (nN == nName && strncmp(n0, pcName, nName) == 0) {
			if (pcOut && nOut > 0) {
				size_t k = nV < (size_t) nOut - 1 ? nV : (size_t) nOut - 1;
				if (v0) memcpy(pcOut, v0, k);
				pcOut[k] = 0;
			}
			return (int) nV;
		}
		if (nN == 0 && p < e) ++p;						// a stray character: step over it
	}
	return -1;
}

// ########################################### set-up ##############################################

int xHelpInit(const char * pc, size_t Len) {
	pcDoc = pc;
	nDoc = Len;
	nTopic = 0;
	if (pc == NULL) return -1;
	const char * p = pc, * e = pc + Len;
	while (nTopic < helpMAX_TOPICS && p < e) {
		const char * lt = memchr(p, '<', (size_t) (e - p));
		if (lt == NULL) break;
		if (lt + 4 <= e && memcmp(lt, "<!--", 4) == 0) {	// a comment may name <section>: never a topic
			const char * c = pcFind(lt + 4, e, "-->");
			p = c ? c + 3 : e;
			continue;
		}
		if (lt + 8 > e || memcmp(lt, "<section", 8) != 0 || !(bSpace(lt[8]) || lt[8] == '>')) { p = lt + 1; continue; }
		p = lt;
		const char * a = p + 8, * gt = memchr(a, '>', (size_t) (e - a));
		if (gt == NULL) break;
		const char * b = gt + 1, * c = pcFind(b, e, "</section>");
		if (c == NULL) c = e;
		help_topic_t * t = &asTopic[nTopic];
		memset(t, 0, sizeof(*t));
		if (xAttr(a, gt, "id", t->acId, sizeof(t->acId)) > 0) {
			if (xAttr(a, gt, "data-title", t->acTitle, sizeof(t->acTitle)) < 0) (void) xAttr(a, gt, "id", t->acTitle, sizeof(t->acTitle));
			(void) xAttr(a, gt, "data-sec", t->acSec, sizeof(t->acSec));
			t->pBody = b;
			t->nBody = (uint32_t) (c - b);
			++nTopic;
		}
		p = c;
	}
	return nTopic ? nTopic : -1;
}

void vHelpSecCb(help_sec_cb_t pf) { pfSecCb = pf; }
void vHelpGenCb(help_gen_cb_t pf) { pfGenCb = pf; }

int xHelpSecSet(const char * pcName, bool bOn) {
	if (pcName == NULL || *pcName == 0) return -1;
	for (int i = 0; i < nOver; ++i) if (strcmp(asOver[i].acName, pcName) == 0) { asOver[i].bOn = bOn; return 0; }
	if (nOver >= helpMAX_OVERRIDE) return -1;
	snprintf(asOver[nOver].acName, sizeof(asOver[nOver].acName), "%s", pcName);
	asOver[nOver++].bOn = bOn;
	return 0;
}

void vHelpSecClear(const char * pcName) {
	if (pcName == NULL) { nOver = 0; return; }
	for (int i = 0; i < nOver; ++i)
		if (strcmp(asOver[i].acName, pcName) == 0) { asOver[i] = asOver[--nOver]; return; }
}

static bool bNameOn(const char * pc, size_t n) {
	char ac[helpSEC_LEN];
	if (n >= sizeof(ac)) n = sizeof(ac) - 1;
	memcpy(ac, pc, n);
	ac[n] = 0;
	for (int i = 0; i < nOver; ++i) if (strcmp(asOver[i].acName, ac) == 0) return asOver[i].bOn;
	return pfSecCb ? pfSecCb(ac) : true;
}

bool bHelpSecOn(const char * pcSpec) {
	if (pcSpec == NULL) return true;
	const char * p = pcSpec;
	while (*p) {										// "a,!b,c": every item must hold
		while (*p == ' ' || *p == ',') ++p;
		if (*p == 0) break;
		bool bNot = (*p == '!');
		if (bNot) ++p;
		const char * n0 = p;
		while (*p && *p != ',' && *p != ' ') ++p;
		if (p > n0 && bNameOn(n0, (size_t) (p - n0)) == bNot) return false;
	}
	return true;
}

// ############################################ topics #############################################

int iHelpCount(void) { return nTopic; }
const help_topic_t * psHelpTopic(int i) { return (i >= 0 && i < nTopic) ? &asTopic[i] : NULL; }
bool bHelpShown(const help_topic_t * t) { return t != NULL && bHelpSecOn(t->acSec); }
int iHelpIndex(const help_topic_t * t) { return (t >= asTopic && t < asTopic + nTopic) ? (int) (t - asTopic) : -1; }

const help_topic_t * psHelpFind(const char * pcId) {
	if (pcId == NULL) return NULL;
	if (*pcId == '#') ++pcId;
	for (int i = 0; i < nTopic; ++i) if (strcmp(asTopic[i].acId, pcId) == 0) return &asTopic[i];
	return NULL;
}

static int iLinkTarget(const char * pcHref) {			// "#id" of a shown topic -> its index, else -1
	if (pcHref[0] != '#') return -1;
	const help_topic_t * t = psHelpFind(pcHref);
	return bHelpShown(t) ? iHelpIndex(t) : -1;
}

// ############################################ walker #############################################

typedef struct walk walk_t;
struct walk {											// one consumer: the HTML writer or the block builder
	void (*pfText)(walk_t * w, const char * p, int n);
	void (*pfOpen)(walk_t * w, const char * pcTag, const char * pRaw, int nRaw, const char * a, const char * e);
	void (*pfClose)(walk_t * w, const char * pcTag, const char * pRaw, int nRaw);
	void (*pfGen)(walk_t * w, const char * pcName);
	int iStop;											// < 0: a writer stopped
	bool bDropA;										// the open <a> was dropped: drop its </a> too
};

static bool bVoid(const char * t) { return !strcmp(t, "br") || !strcmp(t, "hr") || !strcmp(t, "img") || !strcmp(t, "meta"); }

// One tag at p ('<'): name (lower case), closing flag, attribute range. Returns the position after '>', or NULL.
static const char * pcTag(const char * p, const char * e, char * pcName, bool * pbClose, const char ** pA, const char ** pE) {
	const char * gt = memchr(p, '>', (size_t) (e - p));
	if (gt == NULL) return NULL;
	const char * q = p + 1;
	*pbClose = (q < gt && *q == '/');
	if (*pbClose) ++q;
	int n = 0;
	while (q < gt && !bSpace(*q) && *q != '/' && n < helpTAG_MAX - 1) pcName[n++] = cLow(*q++);
	pcName[n] = 0;
	while (q < gt && !bSpace(*q) && *q != '/') ++q;
	*pA = q;
	*pE = gt;
	return gt + 1;
}

// The end of the element that starts with the open tag name at pAfter (nesting of the same name counted).
static const char * pcSkip(const char * pAfter, const char * e, const char * pcName) {
	int Depth = 1;
	const char * p = pAfter;
	while (p < e) {
		const char * lt = memchr(p, '<', (size_t) (e - p));
		if (lt == NULL) return e;
		if (lt + 4 <= e && memcmp(lt, "<!--", 4) == 0) {
			const char * c = pcFind(lt + 4, e, "-->");
			p = c ? c + 3 : e;
			continue;
		}
		char Tag[helpTAG_MAX];
		bool bClose;
		const char * a, * ae;
		const char * nx = pcTag(lt, e, Tag, &bClose, &a, &ae);
		if (nx == NULL) return e;
		if (strcmp(Tag, pcName) == 0) {
			bool bSelf = ae > a && ae[-1] == '/';
			if (bClose) { if (--Depth == 0) return nx; }
			else if (!bSelf) ++Depth;
		}
		p = nx;
	}
	return e;
}

static void vWalk(walk_t * w, const char * p, const char * e) {
	while (p < e && w->iStop >= 0) {
		const char * lt = memchr(p, '<', (size_t) (e - p));
		if (lt != p) {
			const char * t = lt ? lt : e;
			w->pfText(w, p, (int) (t - p));
			p = t;
			continue;
		}
		if (lt + 4 <= e && memcmp(lt, "<!--", 4) == 0) {	// a comment: dropped
			const char * c = pcFind(lt + 4, e, "-->");
			p = c ? c + 3 : e;
			continue;
		}
		char Tag[helpTAG_MAX];
		bool bClose;
		const char * a, * ae;
		const char * nx = pcTag(lt, e, Tag, &bClose, &a, &ae);
		if (nx == NULL) { w->pfText(w, lt, (int) (e - lt)); return; }	// a '<' without '>': text
		if (bClose) {
			if (strcmp(Tag, "a") == 0 && w->bDropA) { w->bDropA = false; p = nx; continue; }
			w->pfClose(w, Tag, lt, (int) (nx - lt));
			p = nx;
			continue;
		}
		char Val[helpSEC_LEN + 8];
		bool bSelf = ae > a && ae[-1] == '/';
		if (xAttr(a, ae, "data-sec", Val, sizeof(Val)) >= 0 && !bHelpSecOn(Val)) {	// hidden: skip it with its content
			p = (bSelf || bVoid(Tag)) ? nx : pcSkip(nx, e, Tag);
			continue;
		}
		if (xAttr(a, ae, "data-gen", Val, sizeof(Val)) > 0) {	// generated: the generator's text, then skip the element
			w->pfGen(w, Val);
			p = (bSelf || bVoid(Tag)) ? nx : pcSkip(nx, e, Tag);
			continue;
		}
		if (strcmp(Tag, "a") == 0) {
			char Href[helpID_LEN + 2];
			if (xAttr(a, ae, "href", Href, sizeof(Href)) < 0 || Href[0] != '#' || iLinkTarget(Href) < 0) {
				w->bDropA = true;						// external, unknown or hidden topic: plain text
				p = nx;
				continue;
			}
		}
		w->pfOpen(w, Tag, lt, (int) (nx - lt), a, ae);
		p = nx;
	}
}

// ########################################### HTML out ############################################

typedef struct { walk_t W; help_wr_t pfWr; void * pv; int Total; } html_t;

static void vOut(html_t * h, const char * p, int n) {
	if (h->W.iStop < 0 || n <= 0) return;
	int r = h->pfWr(p, n, h->pv);
	if (r < 0) h->W.iStop = -1; else h->Total += n;
}
static void vHText(walk_t * w, const char * p, int n) { vOut((html_t *) w, p, n); }
static void vHOpen(walk_t * w, const char * t, const char * r, int n, const char * a, const char * e) { (void) t; (void) a; (void) e; vOut((html_t *) w, r, n); }
static void vHClose(walk_t * w, const char * t, const char * r, int n) { (void) t; vOut((html_t *) w, r, n); }
static int xHGenWr(const void * p, int n, void * pv) { vOut((html_t *) pv, p, n); return ((html_t *) pv)->W.iStop < 0 ? -1 : n; }
static void vHGen(walk_t * w, const char * pcName) { if (pfGenCb) (void) pfGenCb(pcName, xHGenWr, w); }

int xHelpHtml(const help_topic_t * t, help_wr_t pfWr, void * pv) {
	if (t == NULL || pfWr == NULL) return -1;
	html_t h = { { vHText, vHOpen, vHClose, vHGen, 0, false }, pfWr, pv, 0 };
	vWalk(&h.W, t->pBody, t->pBody + t->nBody);
	return h.W.iStop < 0 ? -1 : h.Total;
}

static int xPut(html_t * h, const char * pc) { vOut(h, pc, (int) strlen(pc)); return h->W.iStop; }

static void vPutEsc(html_t * h, const char * pc) {		// text into HTML
	for (; *pc; ++pc) {
		if (*pc == '<') xPut(h, "&lt;"); else if (*pc == '>') xPut(h, "&gt;"); else if (*pc == '&') xPut(h, "&amp;");
		else if (*pc == '"') xPut(h, "&quot;"); else vOut(h, pc, 1);
	}
}

// Primer-style colours (GitHub Primer tokens, MIT), light and dark by the system setting; index beside the text from
// 900 px, above it (folded) on a phone. Plain HTML anchors: works with JavaScript off.
static const char acHead[] =
	"<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\">"
	"<meta name=\"viewport\" content=\"width=device-width, initial-scale=1, viewport-fit=cover\"><title>";
static const char acStyle[] = "</title><style>"
	":root{color-scheme:light dark;--bg:#fff;--surface:#f6f8fa;--border:#d1d9e0;--text:#1f2328;--muted:#59636e;--accent:#0969da;--code:#eff2f5}"
	"@media (prefers-color-scheme:dark){:root{--bg:#0d1117;--surface:#151b23;--border:#3d444d;--text:#f0f6fc;--muted:#9198a1;--accent:#4493f8;--code:#262c36}}"
	"*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--text);font:16px/1.55 system-ui,-apple-system,'Segoe UI',Roboto,sans-serif;"
	"-webkit-text-size-adjust:100%;padding:env(safe-area-inset-top) env(safe-area-inset-right) env(safe-area-inset-bottom) env(safe-area-inset-left)}"
	"header{position:sticky;top:0;z-index:2;display:flex;gap:1rem;align-items:center;justify-content:space-between;padding:.7rem 1rem;"
	"background:var(--surface);border-bottom:1px solid var(--border)}header b{font-size:1.15rem}"
	"a{color:var(--accent);text-decoration:none}a:hover{text-decoration:underline}"
	".wrap{max-width:1180px;margin:0 auto;display:grid;grid-template-columns:15rem minmax(0,1fr);gap:1.5rem;padding:1rem}"
	"nav{position:sticky;top:4rem;align-self:start;max-height:calc(100vh - 5rem);overflow:auto;font-size:.9rem}"
	"nav ul{list-style:none;margin:0;padding:0}nav li a{display:block;padding:.3rem .6rem;border-radius:6px;color:var(--text)}"
	"nav li a:hover{background:var(--surface);text-decoration:none}nav summary{cursor:pointer;font-weight:600;padding:.3rem .6rem}"
	"main section{background:var(--surface);border:1px solid var(--border);border-radius:12px;padding:.2rem 1.1rem 1rem;margin-bottom:1rem;scroll-margin-top:4.5rem}"
	"h1{font-size:1.35rem;margin:.8rem 0 .5rem}h2{font-size:1.1rem;margin:1rem 0 .4rem}h3{font-size:1rem;margin:.9rem 0 .3rem}"
	"code,pre{font-family:ui-monospace,SFMono-Regular,Menlo,Consolas,monospace;font-size:.86em;background:var(--code);border-radius:5px}"
	"code{padding:.1em .3em}pre{padding:.6rem .8rem;overflow:auto;white-space:pre-wrap}"
	"table{border-collapse:collapse;width:100%;font-size:.9rem;display:block;overflow-x:auto}"
	"td,th{border-bottom:1px solid var(--border);padding:.3rem .5rem;text-align:left;vertical-align:top}th{color:var(--muted);font-weight:600}"
	".top{font-size:.8rem;color:var(--muted)}"
	"@media (max-width:900px){.wrap{grid-template-columns:minmax(0,1fr)}nav{position:static;max-height:none}}"
	"</style></head><body>";

int xHelpPage(const char * pcTitle, const char * pcBack, help_wr_t pfWr, void * pv) {
	if (pfWr == NULL) return -1;
	html_t h = { { vHText, vHOpen, vHClose, vHGen, 0, false }, pfWr, pv, 0 };
	const char * pcT = (pcTitle && *pcTitle) ? pcTitle : "Help";
	xPut(&h, acHead); vPutEsc(&h, pcT); xPut(&h, " &middot; help"); xPut(&h, acStyle);
	xPut(&h, "<header><b>"); vPutEsc(&h, pcT); xPut(&h, " &middot; help</b>");
	if (pcBack && *pcBack) { xPut(&h, "<a href=\""); vPutEsc(&h, pcBack); xPut(&h, "\">&larr; Back</a>"); }
	xPut(&h, "</header><div class=\"wrap\"><nav id=\"contents\"><details open><summary>Contents</summary><ul>");
	for (int i = 0; i < nTopic; ++i) {
		if (!bHelpShown(&asTopic[i])) continue;
		xPut(&h, "<li><a href=\"#"); vPutEsc(&h, asTopic[i].acId); xPut(&h, "\">"); vPutEsc(&h, asTopic[i].acTitle); xPut(&h, "</a></li>");
	}
	xPut(&h, "</ul></details></nav><main>");
	for (int i = 0; i < nTopic && h.W.iStop >= 0; ++i) {
		if (!bHelpShown(&asTopic[i])) continue;
		xPut(&h, "<section id=\""); vPutEsc(&h, asTopic[i].acId); xPut(&h, "\">");
		vWalk(&h.W, asTopic[i].pBody, asTopic[i].pBody + asTopic[i].nBody);
		xPut(&h, "<p class=\"top\"><a href=\"#contents\">&uarr; Contents</a></p></section>");
	}
	xPut(&h, "</main></div></body></html>");
	return h.W.iStop < 0 ? -1 : h.Total;
}

// ############################################ blocks #############################################

typedef struct {
	walk_t W;
	help_blk_t pfBlk;
	void * pv;
	int nBlocks;
	char acText[helpBLOCK_TEXT];
	int nText;
	help_run_t asRun[helpBLOCK_RUNS];
	int nRun;
	uint8_t Kind, Depth, ListDepth;
	int nBold, nCode, nItal, Link, nPre, nCell;
	bool bSpacePending;
} blk_t;

// Entities: UTF-8, and an ASCII stand-in for a display whose fonts have 0x20..0x7E only (vHelpAscii).
static const struct { const char * pcName; const char * pcUtf8; const char * pcAscii; } asEnt[] = {
	{ "amp", "&", "&" }, { "lt", "<", "<" }, { "gt", ">", ">" }, { "quot", "\"", "\"" }, { "#39", "'", "'" },
	{ "apos", "'", "'" }, { "nbsp", " ", " " }, { "deg", "\xC2\xB0", "deg" }, { "plusmn", "\xC2\xB1", "+/-" },
	{ "mu", "\xC2\xB5", "u" }, { "micro", "\xC2\xB5", "u" }, { "Omega", "\xCE\xA9", "Ohm" }, { "rarr", "\xE2\x86\x92", "->" },
	{ "larr", "\xE2\x86\x90", "<-" }, { "uarr", "\xE2\x86\x91", "^" }, { "middot", "\xC2\xB7", "-" }, { "hellip", "...", "..." },
	{ "ndash", "\xE2\x80\x93", "-" }, { "mdash", "\xE2\x80\x94", "-" }, { "times", "\xC3\x97", "x" }, { "bull", "\xE2\x80\xA2", "-" },
	{ "le", "\xE2\x89\xA4", "<=" }, { "ge", "\xE2\x89\xA5", ">=" },
};

static bool bAscii;
void vHelpAscii(bool bOn) { bAscii = bOn; }

static const char * pcAsciiOf(const char * pcU, int n) {	// UTF-8 sequence -> ASCII stand-in ("?" = unknown)
	for (size_t i = 0; i < sizeof(asEnt) / sizeof(asEnt[0]); ++i)
		if ((int) strlen(asEnt[i].pcUtf8) == n && memcmp(asEnt[i].pcUtf8, pcU, (size_t) n) == 0) return asEnt[i].pcAscii;
	return "?";
}

static void vFlush(blk_t * b) {
	while (b->nText > 0 && b->acText[b->nText - 1] == ' ' && b->nPre == 0) {	// trailing space
		--b->nText;
		if (b->nRun && b->asRun[b->nRun - 1].Len) { if (--b->asRun[b->nRun - 1].Len == 0) --b->nRun; }
	}
	if (b->nText > 0 && b->W.iStop >= 0) {
		b->acText[b->nText] = 0;
		help_block_t s = { b->Kind, b->Depth, b->acText, b->nText, b->asRun, b->nRun };
		if (b->pfBlk(&s, b->pv) < 0) b->W.iStop = -1;
		++b->nBlocks;
	}
	b->nText = 0;
	b->nRun = 0;
	b->nCell = 0;
	b->bSpacePending = false;
	b->Kind = helpB_P;									// text after a block, outside any block: a paragraph
	b->Depth = 0;
}

static void vAdd(blk_t * b, const char * p, int n) {	// decoded bytes in the current style
	if (n <= 0) return;
	if (b->nText + n > helpBLOCK_TEXT - 1) n = helpBLOCK_TEXT - 1 - b->nText;
	if (n <= 0) return;
	uint8_t f = (uint8_t) ((b->nBold ? helpF_BOLD : 0) | (b->nCode ? helpF_CODE : 0) | (b->nItal ? helpF_ITAL : 0) | (b->Link >= 0 ? helpF_LINK : 0));
	help_run_t * r = b->nRun ? &b->asRun[b->nRun - 1] : NULL;
	if (r && r->Flags == f && r->Link == (f & helpF_LINK ? b->Link : -1) && r->Off + r->Len == b->nText) r->Len = (uint16_t) (r->Len + n);
	else if (b->nRun < helpBLOCK_RUNS) b->asRun[b->nRun++] = (help_run_t) { (uint16_t) b->nText, (uint16_t) n, f, (int8_t) (f & helpF_LINK ? b->Link : -1) };
	else if (r) r->Len = (uint16_t) (r->Len + n);		// out of runs: the last style continues
	memcpy(b->acText + b->nText, p, (size_t) n);
	b->nText += n;
}

static void vBText(walk_t * w, const char * p, int n) {
	blk_t * b = (blk_t *) w;
	const char * e = p + n;
	while (p < e) {
		char c = *p;
		if (b->nPre == 0 && bSpace(c)) {				// collapse white space; none at a block start
			if (b->nText > 0) b->bSpacePending = true;
			++p;
			continue;
		}
		if (b->bSpacePending) { vAdd(b, " ", 1); b->bSpacePending = false; }
		if (c == '&') {									// an entity
			const char * sc = memchr(p, ';', (size_t) (e - p) < 10 ? (size_t) (e - p) : 10);
			const char * pcU = "?";
			if (sc) {
				size_t nE = (size_t) (sc - p - 1);
				pcU = NULL;
				for (size_t i = 0; i < sizeof(asEnt) / sizeof(asEnt[0]) && pcU == NULL; ++i)
					if (strlen(asEnt[i].pcName) == nE && memcmp(asEnt[i].pcName, p + 1, nE) == 0) pcU = bAscii ? asEnt[i].pcAscii : asEnt[i].pcUtf8;
				if (pcU == NULL) pcU = "?";
				p = sc + 1;
			} else ++p;
			vAdd(b, pcU, (int) strlen(pcU));
			continue;
		}
		if (bAscii && (uint8_t) c >= 0x80) {			// UTF-8 typed in the document: its stand-in
			int nU = ((uint8_t) c >= 0xF0) ? 4 : ((uint8_t) c >= 0xE0) ? 3 : ((uint8_t) c >= 0xC0) ? 2 : 1;
			if (p + nU > e) nU = (int) (e - p);
			const char * pcA = pcAsciiOf(p, nU);
			vAdd(b, pcA, (int) strlen(pcA));
			p += nU;
			continue;
		}
		const char * q = p;
		while (q < e && *q != '&' && (b->nPre || !bSpace(*q)) && !(bAscii && (uint8_t) *q >= 0x80)) ++q;
		if (b->nPre) {									// keep the text as written; CR dropped
			for (const char * k = p; k < q; ++k) if (*k != '\r') vAdd(b, k, 1);
		} else vAdd(b, p, (int) (q - p));
		p = q;
	}
}

static int iBlockKind(const char * t) {
	if (!strcmp(t, "h1")) return helpB_H1;
	if (!strcmp(t, "h2")) return helpB_H2;
	if (!strcmp(t, "h3")) return helpB_H3;
	if (!strcmp(t, "p")) return helpB_P;
	if (!strcmp(t, "li")) return helpB_LI;
	if (!strcmp(t, "pre")) return helpB_PRE;
	if (!strcmp(t, "tr")) return helpB_ROW;
	return -1;
}

static bool bInline(const char * t) {
	return !strcmp(t, "a") || !strcmp(t, "b") || !strcmp(t, "strong") || !strcmp(t, "i") || !strcmp(t, "em") || !strcmp(t, "code");
}

static void vSpaceNow(blk_t * b) {						// a space between words keeps the style before the tag
	if (b->bSpacePending) { b->bSpacePending = false; vAdd(b, " ", 1); }
}

static void vBOpen(walk_t * w, const char * t, const char * r, int n, const char * a, const char * e) {
	(void) r; (void) n;
	blk_t * b = (blk_t *) w;
	if (bInline(t)) vSpaceNow(b);
	int k = iBlockKind(t);
	if (k >= 0) { vFlush(b); b->Kind = (uint8_t) k; b->Depth = (k == helpB_LI) ? b->ListDepth : 0; if (k == helpB_PRE) ++b->nPre; return; }
	if (!strcmp(t, "ul") || !strcmp(t, "ol")) { vFlush(b); ++b->ListDepth; return; }
	if (!strcmp(t, "div") || !strcmp(t, "table") || !strcmp(t, "section")) { vFlush(b); return; }
	if (!strcmp(t, "br")) { vAdd(b, "\n", 1); b->bSpacePending = false; return; }
	if (!strcmp(t, "td") || !strcmp(t, "th")) {
		if (b->nCell++ > 0) { vAdd(b, " | ", 3); b->bSpacePending = false; }
		if (!strcmp(t, "th")) ++b->nBold;
		return;
	}
	if (!strcmp(t, "b") || !strcmp(t, "strong")) { ++b->nBold; return; }
	if (!strcmp(t, "i") || !strcmp(t, "em")) { ++b->nItal; return; }
	if (!strcmp(t, "code")) { ++b->nCode; return; }
	if (!strcmp(t, "a")) {
		char Href[helpID_LEN + 2];
		if (xAttr(a, e, "href", Href, sizeof(Href)) >= 0) b->Link = iLinkTarget(Href);
		return;
	}
}

static void vBClose(walk_t * w, const char * t, const char * r, int n) {
	(void) r; (void) n;
	blk_t * b = (blk_t *) w;
	int k = iBlockKind(t);
	if (k >= 0) { vFlush(b); if (k == helpB_PRE && b->nPre) --b->nPre; return; }
	if (bInline(t)) vSpaceNow(b);
	if (!strcmp(t, "ul") || !strcmp(t, "ol")) { vFlush(b); if (b->ListDepth) --b->ListDepth; return; }
	if (!strcmp(t, "div") || !strcmp(t, "table") || !strcmp(t, "section")) { vFlush(b); return; }
	if (!strcmp(t, "th")) { if (b->nBold) --b->nBold; return; }
	if (!strcmp(t, "b") || !strcmp(t, "strong")) { if (b->nBold) --b->nBold; return; }
	if (!strcmp(t, "i") || !strcmp(t, "em")) { if (b->nItal) --b->nItal; return; }
	if (!strcmp(t, "code")) { if (b->nCode) --b->nCode; return; }
	if (!strcmp(t, "a")) { b->Link = -1; return; }
}

#ifndef HELP_NO_MALLOC
typedef struct { char * p; int n, Max; } gbuf_t;
static int xGenBuf(const void * p, int n, void * pv) {
	gbuf_t * g = pv;
	if (g->n + n > g->Max) n = g->Max - g->n;
	if (n > 0) { memcpy(g->p + g->n, p, (size_t) n); g->n += n; }
	return n;
}
#endif

static void vBGen(walk_t * w, const char * pcName) {	// generated HTML, walked like the document
#ifndef HELP_NO_MALLOC
	if (pfGenCb == NULL) return;
	gbuf_t g = { malloc(helpGEN_MAX), 0, helpGEN_MAX };
	if (g.p == NULL) return;
	(void) pfGenCb(pcName, xGenBuf, &g);
	vFlush((blk_t *) w);
	vWalk(w, g.p, g.p + g.n);
	vFlush((blk_t *) w);
	free(g.p);
#else
	(void) w; (void) pcName;
#endif
}

#ifdef HELP_NO_MALLOC
static blk_t s_help_blk;
#endif

int xHelpBlocks(const help_topic_t * t, help_blk_t pfBlk, void * pv) {
	if (t == NULL || pfBlk == NULL) return -1;
#ifdef HELP_NO_MALLOC
	blk_t * b = &s_help_blk;
	memset(b, 0, sizeof(*b));
#else
	blk_t * b = calloc(1, sizeof(blk_t));				// about 2 KB: not on a small task stack
	if (b == NULL) return -1;
#endif
	b->W = (walk_t) { vBText, vBOpen, vBClose, vBGen, 0, false };
	b->pfBlk = pfBlk;
	b->pv = pv;
	b->Link = -1;
	b->Kind = helpB_P;
	vWalk(&b->W, t->pBody, t->pBody + t->nBody);
	vFlush(b);
	int r = b->W.iStop < 0 ? -1 : b->nBlocks;
#ifndef HELP_NO_MALLOC
	free(b);
#endif
	return r;
}
