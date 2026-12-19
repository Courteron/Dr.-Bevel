// .bevelcss parser / resolver. See bevelcss.h for the format.
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdarg.h>
#include <ctype.h>
#include <stdlib.h>
#include "bevelcss.h"

static const char *const s_names[BT_COUNT] = {"page", "text", "h1", "h2", "h3", "p", "a", "li", "b", "code", "pre", "quote", "td", "th", "table"};

int bc_tag_id(const char *name, int n)
{
    static const struct { const char *html; int id; } m[] = {
        {"h1", BT_H1}, {"h2", BT_H2}, {"h3", BT_H3}, {"h4", BT_H3}, {"h5", BT_H3}, {"h6", BT_H3}, {"p", BT_P}, {"a", BT_A}, {"li", BT_LI},
        {"b", BT_B}, {"strong", BT_B}, {"code", BT_CODE}, {"tt", BT_CODE}, {"kbd", BT_CODE}, {"samp", BT_CODE}, {"pre", BT_PRE},
        {"blockquote", BT_QUOTE}, {"quote", BT_QUOTE}, {"td", BT_TD}, {"th", BT_TH}, {"table", BT_TABLE}, {"page", BT_PAGE}, {"body", BT_PAGE},
    };
    for (unsigned i = 0; i < sizeof(m) / sizeof(m[0]); i++)
        if ((int)strlen(m[i].html) == n && !strncasecmp(m[i].html, name, n)) return m[i].id;
    return -1;
}

const char *bc_tag_name(int id) { return id >= 0 && id < BT_COUNT ? s_names[id] : "page"; }

// ---------------------------------------------------------------- colours
bool bc_color(const char *s, int n, uint8_t *out)
{
    static const struct { const char *name; const char *rgb; } nm[] = {
        {"black", "000"}, {"white", "333"}, {"grey", "222"}, {"gray", "222"}, {"dkgrey", "111"}, {"navy", "002"}, {"blue", "003"},
        {"teal", "022"}, {"red", "300"}, {"dkred", "200"}, {"green", "030"}, {"dkgreen", "020"}, {"yellow", "330"}, {"olive", "220"},
        {"cyan", "033"}, {"magenta", "303"}, {"purple", "202"}, {"orange", "320"}, {"cream", "332"},
    };
    while (n > 0 && isspace((unsigned char)*s)) { s++; n--; }
    while (n > 0 && isspace((unsigned char)s[n - 1])) n--;
    for (unsigned i = 0; i < sizeof(nm) / sizeof(nm[0]); i++)
        if ((int)strlen(nm[i].name) == n && !strncasecmp(nm[i].name, s, n)) { s = nm[i].rgb; n = 3; break; }
    if (n != 3) return false;
    for (int i = 0; i < 3; i++) if (s[i] < '0' || s[i] > '3') return false;
    *out = (uint8_t)(((s[2] - '0') << 4) | ((s[1] - '0') << 2) | (s[0] - '0'));   // same layout as RGB222(r,g,b)
    return true;
}

void bc_color_text(uint8_t c, char out[4])
{
    out[0] = '0' + (c & 3); out[1] = '0' + ((c >> 2) & 3); out[2] = '0' + ((c >> 4) & 3); out[3] = 0;
}

// ---------------------------------------------------------------- glob
bool bc_glob(const char *g, const char *s)
{
    while (*g) {
        if (*g == '*') {
            while (*g == '*') g++;
            if (!*g) return true;
            for (; *s; s++) if (bc_glob(g, s)) return true;
            return bc_glob(g, s);
        }
        if (*g != *s) return false;
        g++; s++;
    }
    return !*s;
}

// ---------------------------------------------------------------- doc editing
static void props_merge(bc_props_t *d, const bc_props_t *s)
{
    uint8_t flags = BC_BOLD | BC_BIG | BC_HIDE | BC_LB | BC_LA;
    d->set |= s->set;
    d->val = (d->val & ~(s->set & flags)) | (s->val & s->set & flags);
    if (s->set & BC_BG) d->bg = s->bg;
    if (s->set & BC_FG) d->fg = s->fg;
    if (s->set & BC_GAP) d->gap = s->gap;
}

static bc_rule_t *find_rule(bc_doc_t *d, const char *scope, const char *sel, bool create)
{
    for (int i = 0; i < d->n; i++)
        if (!strcmp(d->r[i].scope, scope) && !strcasecmp(d->r[i].sel, sel)) return &d->r[i];
    if (!create || d->n >= BC_MAX_RULES) return NULL;
    bc_rule_t *r = &d->r[d->n++];
    memset(r, 0, sizeof(*r));
    snprintf(r->scope, sizeof(r->scope), "%s", scope);
    snprintf(r->sel, sizeof(r->sel), "%s", sel);
    return r;
}

void bc_set(bc_doc_t *d, const char *scope, const char *sel, const bc_props_t *p)
{
    bc_rule_t *r = find_rule(d, scope, sel, true);
    if (r) props_merge(&r->p, p);
}

void bc_unset(bc_doc_t *d, const char *scope, const char *sel, uint8_t bits)
{
    bc_rule_t *r = find_rule(d, scope, sel, false);
    if (!r) return;
    r->p.set &= ~bits;
    r->p.val &= ~bits;
    if (!r->p.set) { memmove(r, r + 1, (size_t)(d->r + d->n - (r + 1)) * sizeof(*r)); d->n--; }
}

// ---------------------------------------------------------------- parse
static bool flag_val(const char *v, int n) { return !(n == 1 && v[0] == '0'); }

static void parse_prop(bc_props_t *p, const char *tok, int n)
{
    const char *eq = memchr(tok, '=', n);
    int kn = eq ? (int)(eq - tok) : n;
    const char *v = eq ? eq + 1 : "1";
    int vn = eq ? n - kn - 1 : 1;
    uint8_t flag = 0;
    if (kn == 2 && !strncasecmp(tok, "bg", 2)) { if (bc_color(v, vn, &p->bg)) p->set |= BC_BG; return; }
    if (kn == 2 && !strncasecmp(tok, "fg", 2)) { if (bc_color(v, vn, &p->fg)) p->set |= BC_FG; return; }
    if (kn == 3 && !strncasecmp(tok, "gap", 3)) { int g = atoi(v); p->gap = g < 0 ? 0 : g > 60 ? 60 : g; p->set |= BC_GAP; return; }
    if (kn == 4 && !strncasecmp(tok, "bold", 4)) flag = BC_BOLD;
    else if (kn == 3 && !strncasecmp(tok, "big", 3)) flag = BC_BIG;
    else if (kn == 4 && !strncasecmp(tok, "hide", 4)) flag = BC_HIDE;
    else if (kn == 11 && !strncasecmp(tok, "line-before", 11)) flag = BC_LB;
    else if (kn == 10 && !strncasecmp(tok, "line-after", 10)) flag = BC_LA;
    if (!flag) return;
    p->set |= flag;
    if (flag_val(v, vn)) p->val |= flag; else p->val &= ~flag;
}

void bc_parse(bc_doc_t *d, const char *text, int len)
{
    char scope[32] = "/*";
    const char *e = text + len;
    for (const char *line = text; line < e;) {
        const char *nl = memchr(line, '\n', e - line);
        const char *end = nl ? nl : e;
        const char *p = line;
        line = nl ? nl + 1 : e;
        while (p < end && isspace((unsigned char)*p)) p++;
        while (end > p && isspace((unsigned char)end[-1])) end--;
        if (p >= end || *p == '#') continue;
        if (*p == '@') {
            p++;
            while (p < end && isspace((unsigned char)*p)) p++;
            int n = (int)(end - p);
            if (n <= 0 || n >= (int)sizeof(scope)) { strcpy(scope, "/*"); continue; }
            memcpy(scope, p, n); scope[n] = 0;
            continue;
        }
        const char *t = p;
        while (t < end && !isspace((unsigned char)*t)) t++;
        int sn = (int)(t - p);
        if (sn >= 32 || (sn == 8 && !strncasecmp(p, "bevelcss", 8))) continue;
        char sel[32];
        memcpy(sel, p, sn); sel[sn] = 0;
        bc_props_t pr = {0};
        while (t < end) {
            while (t < end && isspace((unsigned char)*t)) t++;
            const char *q = t;
            while (t < end && !isspace((unsigned char)*t)) t++;
            if (t > q) parse_prop(&pr, q, (int)(t - q));
        }
        if (pr.set) bc_set(d, scope, sel, &pr);
    }
}

// ---------------------------------------------------------------- serialize
static int app(char *out, int cap, int *n, const char *fmt, ...)
{
    if (*n < 0) return -1;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(out + *n, cap - *n, fmt, ap);
    va_end(ap);
    if (w < 0 || *n + w >= cap) { *n = -1; return -1; }
    *n += w;
    return 0;
}

int bc_serialize(const bc_doc_t *d, char *out, int cap)
{
    int n = 0;
    app(out, cap, &n, "bevelcss 1\n");
    bool done[BC_MAX_RULES] = {0};
    for (int i = 0; i < d->n; i++) {
        if (done[i]) continue;
        app(out, cap, &n, "@ %s\n", d->r[i].scope);
        for (int j = i; j < d->n; j++) {
            if (done[j] || strcmp(d->r[j].scope, d->r[i].scope)) continue;
            done[j] = true;
            const bc_props_t *p = &d->r[j].p;
            char c[4];
            app(out, cap, &n, "%s", d->r[j].sel);
            if (p->set & BC_BG) { bc_color_text(p->bg, c); app(out, cap, &n, " bg=%s", c); }
            if (p->set & BC_FG) { bc_color_text(p->fg, c); app(out, cap, &n, " fg=%s", c); }
            static const struct { uint8_t bit; const char *name; } fl[] = {{BC_BOLD, "bold"}, {BC_BIG, "big"}, {BC_LB, "line-before"}, {BC_LA, "line-after"}, {BC_HIDE, "hide"}};
            for (unsigned k = 0; k < sizeof(fl) / sizeof(fl[0]); k++)
                if (p->set & fl[k].bit) app(out, cap, &n, (p->val & fl[k].bit) ? " %s" : " %s=0", fl[k].name);
            if (p->set & BC_GAP) app(out, cap, &n, " gap=%d", p->gap);
            app(out, cap, &n, "\n");
        }
    }
    return n;
}

// ---------------------------------------------------------------- resolve
static void parse_selector(const char *sel, bc_hide_t *h)
{
    memset(h, 0, sizeof(*h));
    const char *p = sel;
    int n = 0;
    while (*p && *p != '.' && *p != '#' && n < (int)sizeof(h->tag) - 1) h->tag[n++] = tolower((unsigned char)*p++);
    if (*p == '.') { p++; n = 0; while (*p && *p != '#' && n < (int)sizeof(h->cls) - 1) h->cls[n++] = *p++; }
    if (*p == '#') { p++; n = 0; while (*p && n < (int)sizeof(h->id) - 1) h->id[n++] = *p++; }
}

void bc_resolve(const bc_doc_t *d, const char *path, bc_sheet_t *s)
{
    memset(s, 0, sizeof(*s));
    char pth[160];
    int pn = 0;
    while (path[pn] && path[pn] != '?' && path[pn] != '#' && pn < (int)sizeof(pth) - 1) { pth[pn] = path[pn]; pn++; }
    pth[pn] = 0;
    if (!pth[0]) strcpy(pth, "/");
    for (int i = 0; i < d->n; i++) {
        const bc_rule_t *r = &d->r[i];
        if (!bc_glob(r->scope, pth)) continue;
        bool plain = !strchr(r->sel, '.') && !strchr(r->sel, '#');
        int id = plain ? bc_tag_id(r->sel, (int)strlen(r->sel)) : -1;
        if (id >= 0) {
            bc_props_t pr = r->p;
            if (id == BT_PAGE) pr.set &= ~(BC_HIDE | BC_GAP | BC_LB | BC_LA);
            props_merge(&s->t[id], &pr);
        }
        if ((r->p.set & BC_HIDE) && (r->p.val & BC_HIDE) && id != BT_PAGE && s->nhide < BC_MAX_HIDE)
            parse_selector(r->sel, &s->hide[s->nhide++]);
    }
}

bool bc_hide_match(const bc_sheet_t *s, const char *tag, int tn, const char *cls, const char *id)
{
    for (int i = 0; i < s->nhide; i++) {
        const bc_hide_t *h = &s->hide[i];
        if (h->tag[0] && ((int)strlen(h->tag) != tn || strncasecmp(h->tag, tag, tn))) continue;
        if (h->id[0] && (!id || strcmp(h->id, id))) continue;
        if (h->cls[0]) {
            bool ok = false;
            int cl = (int)strlen(h->cls);
            for (const char *c = cls; c && *c;) {
                while (*c == ' ') c++;
                const char *e = c;
                while (*e && *e != ' ') e++;
                if ((int)(e - c) == cl && !strncmp(c, h->cls, cl)) { ok = true; break; }
                c = e;
            }
            if (!ok) continue;
        }
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- shipped presets
static const char s_wiki[] =
    "bevelcss 1\n"
    "@ /*\n"
    "page bg=333 fg=000\n"
    "a fg=003\n"
    "h1 fg=002 line-after gap=4\n"
    "h2 fg=002 bg=332 line-after gap=8\n"
    "h3 fg=002\n"
    "sup.reference hide\n"
    "span.mw-editsection hide\n"
    "div.hatnote hide\n"
    "div.navbox hide\n"
    "table.navbox hide\n"
    "table.ambox hide\n"
    "div.reflist hide\n"
    "ol.references hide\n"
    "div.printfooter hide\n"
    "nav hide\n"
    "footer hide\n";

const char *bc_builtin(const char *domain)
{
    return !strcasecmp(domain, "wikipedia.org") ? s_wiki : NULL;
}
