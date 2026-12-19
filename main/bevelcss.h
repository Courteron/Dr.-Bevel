// .bevelcss : tiny per-site style sheets for the Bevel browser. No CSS, no cascade engine:
// a line-based file, parsed once per page, resolved into a ~1.5 KB table. Portable C (host-testable).
//
//   bevelcss 1
//   @ /wiki/*                      scope: URL path glob ('*' = anything); default scope is /*
//   page bg=332 fg=000             page background + default text colour (colours: 3 digits R G B, each 0..3)
//   h2 fg=003 bold line-after gap=6
//   a fg=002
//   sup.reference hide             hide an element: tag, tag.class, tag#id, .class or #id
//
// Properties: bg=RGB fg=RGB bold big hide line-before line-after (each also =0 to switch off), gap=N (px above).
// Style selectors: page h1 h2 h3 p a li b code pre quote td th table. Anything else only supports `hide`.
// A file is named <domain>.bevelcss and applies to that domain and its subdomains.
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define BC_MAX_RULES 96
#define BC_MAX_HIDE  24

enum { BC_BG = 1, BC_FG = 2, BC_BOLD = 4, BC_BIG = 8, BC_HIDE = 16, BC_GAP = 32, BC_LB = 64, BC_LA = 128 };

// 'set' says which properties are defined; 'val' holds the on/off value of the flag ones (BOLD BIG HIDE LB LA).
typedef struct { uint8_t set, val, bg, fg, gap; } bc_props_t;

enum { BT_PAGE, BT_TEXT, BT_H1, BT_H2, BT_H3, BT_P, BT_A, BT_LI, BT_B, BT_CODE, BT_PRE, BT_QUOTE, BT_TD, BT_TH, BT_TABLE, BT_COUNT };

typedef struct { char scope[32]; char sel[32]; bc_props_t p; } bc_rule_t;
typedef struct { int n; bc_rule_t r[BC_MAX_RULES]; } bc_doc_t;               // the whole file

typedef struct { char tag[12], cls[24], id[24]; } bc_hide_t;
typedef struct { bc_props_t t[BT_COUNT]; int nhide; bc_hide_t hide[BC_MAX_HIDE]; } bc_sheet_t;   // resolved for one URL

int         bc_tag_id(const char *name, int n);          // HTML or selector name -> BT_*, -1 if none (h4-h6 -> h3 ...)
const char *bc_tag_name(int id);
bool        bc_color(const char *s, int n, uint8_t *out); // "332" or a colour name -> RGB222 byte
void        bc_color_text(uint8_t c, char out[4]);

void bc_parse(bc_doc_t *d, const char *text, int len);   // adds to d (call on a cleared doc)
int  bc_serialize(const bc_doc_t *d, char *out, int cap); // returns length, -1 if cap too small
void bc_set(bc_doc_t *d, const char *scope, const char *sel, const bc_props_t *p);   // create or merge a rule
void bc_unset(bc_doc_t *d, const char *scope, const char *sel, uint8_t bits);        // forget properties
void bc_resolve(const bc_doc_t *d, const char *path, bc_sheet_t *s);                // rules whose scope matches path
bool bc_glob(const char *glob, const char *s);
bool bc_hide_match(const bc_sheet_t *s, const char *tag, int tn, const char *cls, const char *id);
const char *bc_builtin(const char *domain);              // shipped preset for a domain, or NULL
