// help.h - z-comp help: a linked help document for small devices, shown on the web (help_http.c) and on an LVGL
// display (help_lvgl.c), with content sections switched on and off at run time. Core (help.c): plain C, host-tested.
//
// THE DOCUMENT (one per project, embedded with EMBED_TXTFILES; author it in the project's repo):
//   <section id="topic-id" data-title="Title shown in the index" data-sec="name">  ...  </section>   one per topic
//   Inside: <h1> <h2> <h3> <p> <ul> <ol> <li> <b> <strong> <i> <em> <code> <pre> <br> <table> <tr> <th> <td> <div>
//   <span> and links <a href="#topic-id">text</a>. Entities: &amp; &lt; &gt; &quot; &#39; &nbsp; &deg; &plusmn;
//   &mu; &Omega; &rarr; &larr; &uarr; &middot; &hellip; &ndash; &mdash; &times; &bull; &le; &ge; (others: '?' in the
//   blocks; the web page shows any entity). Comments <!-- --> are dropped.
// SECTIONS: any element (and a topic's <section>) may carry data-sec="name": shown only while "name" is on;
//   data-sec="!name": shown only while "name" is off; "a,b": shown while a AND b are on. No data-sec = always shown.
//   A name is on or off by, first, the override table (vHelpSecSet), else the application callback (vHelpSecCb),
//   else on. A link to a topic that is not shown becomes plain text.
// GENERATED CONTENT: <div data-gen="name"></div> asks the application's generator (vHelpGenCb) to write HTML (same
//   subset) in its place, for content that only the running firmware knows (a command list, a version, a map).
//
// The document must stay in memory (flash) for the life of the program: the index points into it.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef helpMAX_TOPICS
#define helpMAX_TOPICS		64
#endif
#ifndef helpMAX_OVERRIDE
#define helpMAX_OVERRIDE	16
#endif
#define helpID_LEN			32
#define helpTITLE_LEN		56
#define helpSEC_LEN			32
#ifndef helpBLOCK_TEXT
#define helpBLOCK_TEXT		1536						// one block's decoded text (help_block_t)
#endif
#ifndef helpBLOCK_RUNS
#define helpBLOCK_RUNS		48
#endif

typedef struct {
	char acId[helpID_LEN];
	char acTitle[helpTITLE_LEN];
	char acSec[helpSEC_LEN];							// the <section>'s data-sec, "" = always
	const char * pBody;									// the text between <section ...> and </section>
	uint32_t nBody;
} help_topic_t;

typedef int (*help_wr_t)(const void * p, int n, void * pv);	// a writer: returns n, or < 0 to stop
typedef bool (*help_sec_cb_t)(const char * pcName);		// true = the section is on
typedef int (*help_gen_cb_t)(const char * pcName, help_wr_t pfWr, void * pv);	// writes HTML; returns >= 0

// ############################################ set-up #############################################

int  xHelpInit(const char * pcDoc, size_t Len);			// index the document: the topic count, or -1 (no topic / NULL)
void vHelpSecCb(help_sec_cb_t pf);						// the application's section rule; NULL = every name on
void vHelpGenCb(help_gen_cb_t pf);						// generated content; NULL = data-gen blocks are empty
int  xHelpSecSet(const char * pcName, bool bOn);		// override one name at run time; 0, or -1 (table full)
void vHelpSecClear(const char * pcName);				// remove an override (NULL = all)
bool bHelpSecOn(const char * pcSpec);					// "" / NULL = on; "name", "!name", "a,b" as above

// ############################################ topics #############################################

int  iHelpCount(void);									// every topic of the document
const help_topic_t * psHelpTopic(int i);				// NULL = out of range
const help_topic_t * psHelpFind(const char * pcId);		// NULL = no such topic
bool bHelpShown(const help_topic_t * psT);				// the topic's own data-sec is on
int  iHelpIndex(const help_topic_t * psT);				// its position, -1 = not a topic

// ############################################ output #############################################

// The topic's body as HTML: hidden sections removed, links to hidden topics made plain text, data-gen expanded.
// Returns the bytes written, or < 0 (the writer stopped).
int  xHelpHtml(const help_topic_t * psT, help_wr_t pfWr, void * pv);

// A whole web page: a responsive frame (light / dark), the index of the shown topics, and every shown topic as
// <section id=...>, so links work as in-page anchors (also with JavaScript off). pcTitle = the page title; pcBack =
// a link back to the application ("" = none).
int  xHelpPage(const char * pcTitle, const char * pcBack, help_wr_t pfWr, void * pv);

// ############################################ blocks #############################################
// For a display without HTML: the topic as blocks (heading, paragraph, list item, preformatted, table row), each with
// decoded text and its runs (plain, bold, code, link). Hidden sections are left out, data-gen is expanded.

enum { helpB_H1, helpB_H2, helpB_H3, helpB_P, helpB_LI, helpB_PRE, helpB_ROW };
enum { helpF_BOLD = 0x01, helpF_CODE = 0x02, helpF_LINK = 0x04, helpF_ITAL = 0x08 };

typedef struct {
	uint16_t Off, Len;									// in help_block_t.pcText
	uint8_t Flags;										// helpF_*
	int8_t Link;										// helpF_LINK: the topic index; -1 = none
} help_run_t;

typedef struct {
	uint8_t Kind;										// helpB_*
	uint8_t Depth;										// list nesting for helpB_LI (1 = top)
	const char * pcText;								// decoded, NUL-terminated
	int nText;
	const help_run_t * psRun;
	int nRun;
} help_block_t;

typedef int (*help_blk_t)(const help_block_t * psB, void * pv);	// return < 0 to stop

int  xHelpBlocks(const help_topic_t * psT, help_blk_t pfBlk, void * pv);	// the block count, or < 0
void vHelpAscii(bool bOn);								// blocks: entities and UTF-8 as ASCII stand-ins (deg, u, Ohm,
														// ->, +/-, -) for fonts with 0x20..0x7E only; '?' = unknown

#ifdef __cplusplus
}
#endif
