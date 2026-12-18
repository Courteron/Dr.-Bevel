// Host test of the browser's page layout with thumbnails. app_browser.c is included as it is; the few OS functions the
// layout calls are replaced below, the rest is left unresolved (never called by this test).
//   gcc -std=gnu17 -g -fsanitize=address,undefined -I /tmp/stubs -I ../../../main -I ../../../main/assets \
//       layout_test.c -Wl,--unresolved-symbols=ignore-all -o layout_test && ./layout_test
#include <assert.h>
#include <stdio.h>
#include "../../../main/app_browser.c"

int gfx_text_w(const char *s, int n, int font) { (void)s; (void)font; return 6 * n; }
void *heap_caps_malloc(size_t n, unsigned caps) { (void)caps; return malloc(n); }
void *os_grow(void *p, size_t old, size_t nw) { (void)old; return realloc(p, nw); }

// recorded by the stub of the preview window
static int g_prev_calls; static char g_prev_fetch[600], g_prev_link[600]; static int g_prev_ready;
void img_preview_open(const char *fetch_url, const char *title, const uint8_t *thumb, int tw, int th,
                      const char *picture_url, const char *link_url, void (*nav)(const char *url))
{
    g_prev_calls++; strcpy(g_prev_fetch, fetch_url); strcpy(g_prev_link, link_url ? link_url : ""); g_prev_ready = thumb != NULL;
}
const char *fs_basename(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }
void ui_invalidate(widget_t *w) { (void)w; }
void ui_set_text(widget_t *w, const char *t) { (void)w; (void)t; }
uint8_t input_mods(void) { return 0; }

static int count_style(browser_t *b, int style) { int c = 0; for (int i = 0; i < b->nbox; i++) c += (b->boxes[i].style & style) != 0; return c; }
static int find_thumb(browser_t *b, int n) { for (int i = 0, k = 0; i < b->nbox; i++) if ((b->boxes[i].style & ST_THUMB) && k++ == n) return i; return -1; }

int main(void)
{
    static const char html[] =
        "<html><body><p>Hello <img src=\"a.jpg\" alt=\"A\" width=\"640\" height=\"480\"> world "
        "<a href=\"/page\"><img src=\"/b.PNG?x=1\"></a> <img src=\"c.gif\" alt=\"gif\"> <img src=\"http://other.org/d.jpeg\">"
        " <img src=\"e.jpg\" width=\"16\" height=\"16\"> <img src=\"data:image/png;base64,AAAA\" alt=\"inline\"></p></body></html>";
    browser_t *b = calloc(1, sizeof(browser_t));
    b->pics = true;
    strcpy(b->url, "http://example.com/dir/index.html");
    b->src = strdup(html); b->src_len = (int)strlen(html);

    page_layout(b, 600);
    assert(b->nth == 4);                                            // a.jpg, b.PNG, d.jpeg, e.jpg (gif and data: are not pictures we load)
    assert(!strcmp(b->th[0].url, "http://example.com/dir/a.jpg"));
    assert(!strcmp(b->th[1].url, "http://example.com/b.PNG?x=1"));
    assert(!strcmp(b->th[2].url, "http://other.org/d.jpeg"));
    assert(count_style(b, ST_THUMB) == 4);
    box_t *t0 = &b->boxes[find_thumb(b, 0)], *t1 = &b->boxes[find_thumb(b, 1)], *t3 = &b->boxes[find_thumb(b, 3)];
    fprintf(stderr, "t0 %dx%d t1 %dx%d t3 %dx%d\n", t0->w, t0->h, t1->w, t1->h, t3->w, t3->h);
    assert(t0->w == 100 && t0->h == 75);                            // 640x480 announced -> fits 100x100
    assert(t1->w == 100 && t1->h == 100);                           // size unknown -> full 100x100 room
    assert(t3->w == 16 && t3->h == 16);                             // small picture: never enlarged
    int nlinks = b->nlinks;
    assert(nlinks == 4);                                            // thumb:0, /page (around b.PNG), thumb:2, thumb:3
    printf("links before: ");
    for (int i = 0; i < b->nlinks; i++) printf("[%s] ", b->links[i]);
    printf("\n");

    // a thumbnail arrives: its box takes the decoded size, link numbering does not move
    b->th[0].state = TH_READY; b->th[0].w = 60; b->th[0].h = 45; b->th[0].px = calloc(1, 60 * 45);
    page_layout(b, 600);
    t0 = &b->boxes[find_thumb(b, 0)];
    assert(t0->w == 60 && t0->h == 45 && b->nlinks == nlinks);
    // a failed one becomes a [text] placeholder that opens the picture; the number of links stays the same
    b->th[2].state = TH_FAIL;
    page_layout(b, 600);
    assert(count_style(b, ST_THUMB) == 3 && b->nlinks == nlinks);
    int found = 0;
    for (int i = 0; i < b->nlinks; i++) found += !strcmp(b->links[i], "http://other.org/d.jpeg");
    assert(found == 1);
    // pictures off: no thumbnails, picture placeholders still open the picture
    b->pics = false;
    for (int i = 0; i < TH_MAX; i++) { free(b->th[i].px); free(b->th[i].url); }
    memset(b->th, 0, sizeof(b->th)); b->nth = 0;
    page_layout(b, 600);
    assert(count_style(b, ST_THUMB) == 0 && b->nth == 0);
    // the line holding a 100-high thumbnail is 100 high, text sits on its bottom edge
    b->pics = true;
    page_layout(b, 600);
    t0 = &b->boxes[find_thumb(b, 0)];
    int ty = t0->y;
    for (int i = 0; i < b->nbox; i++) if (!(b->boxes[i].style & ST_THUMB) && b->boxes[i].y >= ty && b->boxes[i].y < ty + 100) assert(b->boxes[i].y + b->boxes[i].h <= ty + 100 + 1);
    // very narrow window: thumbnails wrap, none sticks out
    page_layout(b, 150);
    for (int i = 0; i < b->nbox; i++) if (b->boxes[i].style & ST_THUMB) assert(b->boxes[i].x + b->boxes[i].w <= 150 + 100);
    // ---- clicks: a fake window with the view at the top left, 500 x 400
    window_t win; widget_t view, status;
    memset(&win, 0, sizeof(win)); memset(&view, 0, sizeof(view)); memset(&status, 0, sizeof(status));
    win.user = b; view.win = &win; view.r.w = 500; view.r.h = 400; status.win = &win;
    b->view = &view; b->status = &status;
    page_layout(b, 500 - 4 - SCROLL_W);
    b->th[0].state = TH_NONE;
    for (int n = 0; n < 4; n++) {
        if (b->th[n].state == TH_FAIL) continue;
        int bi = find_thumb(b, n);
        if (bi < 0) continue;
        box_t *bx = &b->boxes[bi];
        int cx = 2 + bx->x + bx->w / 2, cy = 2 + bx->y + bx->h / 2 - b->scroll;       // the middle of the thumbnail
        g_prev_calls = 0;
        view_mouse(&view, EV_MOUSE_DOWN, cx, cy, BTN_LEFT, 1);
        fprintf(stderr, "click on thumbnail %d (box %d at %d,%d %dx%d): preview calls %d, fetch %s, link '%s'\n", n, bi, bx->x, bx->y, bx->w, bx->h, g_prev_calls, g_prev_fetch, g_prev_link);
        assert(g_prev_calls == 1 && !strcmp(g_prev_fetch, b->th[n].url));
        if (n == 1) assert(!strcmp(g_prev_link, "http://example.com/page"));      // thumbnail inside a link: offered as 'Open link'
        else assert(g_prev_link[0] == 0);
    }
    // a click on the text of the same line, outside every thumbnail, does not open a preview
    for (int i = 0; i < b->nbox; i++) {
        box_t *bx = &b->boxes[i];
        if ((bx->style & ST_THUMB) || bx->link >= 0) continue;
        g_prev_calls = 0;
        view_mouse(&view, EV_MOUSE_DOWN, 2 + bx->x + 1, 2 + bx->y + 1, BTN_LEFT, 1);
        assert(g_prev_calls == 0);
        break;
    }
    // the thumbnail is tall, the text box before it is not: it must still be found when the click is above that text's top
    g_prev_calls = 0;
    {
        box_t *bx = &b->boxes[find_thumb(b, 0)];
        view_mouse(&view, EV_MOUSE_DOWN, 2 + bx->x + 3, 2 + bx->y + 2, BTN_LEFT, 1);
        assert(g_prev_calls == 1);
    }
    // Wayback simplification keeps JPEG pictures and their numeric size, drops the rest of the tag
    {
        static const char in[] = "<html><body><img src=\"/a.JPG\" width=\"40\" height=\"30\" border=\"0\" alt=\"x\"><img src=\"/b.gif\" alt=\"g\">"
                                 "<img src=\"/c.jpeg\" width=\"50%\" height=\"30\"></body></html>";
        int n2 = 0;
        char *o = wb_simplify(in, (int)strlen(in), false, &n2);
        fprintf(stderr, "simplified: %s\n", o);
        assert(strstr(o, "<img alt=\"x\" src=\"/a.JPG\" width=\"40\" height=\"30\">"));
        assert(strstr(o, "<img alt=\"g\">"));
        assert(strstr(o, "src=\"/c.jpeg\">"));          // a percentage is not a size
        free(o);
    }
    printf("layout test passed (%d boxes, %d links)\n", b->nbox, b->nlinks);
    return 0;
}
