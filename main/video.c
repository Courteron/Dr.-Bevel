// Video player and library.
//
// Why a prepared format: the ESP32-S3 has no video decoder and the screen has 64 colours, so a video is converted once on
// a PC (tools/bvv_convert.py) into frames that are already small, 24 fps and RGB222; playing them is a few memcpy/memset
// calls per frame (bvv.c).
//
// How playback stays smooth from a USB stick (the "boost"): io_task, on the system core, reads the file ahead of the player
// in 32 KB chunks into a ring buffer in PSRAM (VIDEO_RING_KB). The ring is addressed by file offset (offset % size), so the
// player never needs to know where the reader is: a frame is playable as soon as fill_end has passed its end. The GUI task
// takes the frames from the ring, decodes them into the picture and paints it. If the drive is too slow the clock stops
// ("buffering") instead of dropping frames, because a delta frame needs the one before it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "wm.h"
#include "apps.h"
#include "os.h"
#include "fsutil.h"
#include "hw.h"
#include "usb_storage.h"
#include "bvv.h"
#include "video.h"

bool settings_save(void);

static const char *TAG = "video";

#define VIDEO_RING_KB   1024        // read-ahead buffer per playing video
#define IO_CHUNK        (32 * 1024)
#define BAR_H           30          // button, slider and time under the picture
#define TICK_MS         10
#define MAX_DECODE_MS   14          // per tick, so the desktop stays responsive when catching up
#define LIB_MAX         96

int video_autoplay = 1;

// ================================================================ the player

typedef struct video {
    window_t *win;
    widget_t *canvas, *btn, *slider, *time;
    char path[300];
    bvv_info_t info;
    uint32_t *index;                // frames + 1 entries
    uint8_t *fb;                    // the picture being shown: w * h bytes
    uint8_t *scratch;               // one frame copied out of the ring
    uint8_t *ring;
    uint32_t ring_size;
    int fd;
    SemaphoreHandle_t mtx;
    bool task_started;
    volatile bool quit, task_done, io_error;
    // shared with io_task (under mtx)
    uint32_t gen;                   // bumped by every seek: a read that started before it is dropped
    uint32_t fill_end;              // file offset up to which the ring holds the file
    uint32_t play_pos;              // file offset of the first byte still needed
    uint32_t file_end;              // where the frames end (the index starts)
    // playback (GUI task only)
    bool playing, loop, fit, buffering, ended, have_frame, failed, usb;
    uint32_t next;                  // next frame to decode
    uint32_t shown;                 // frame in fb
    uint32_t hold;                  // frame wanted while paused
    uint32_t t0;                    // uptime (ms) at which frame 0 is due; moves when the player waits for data
    uint32_t last_tick;
    int32_t pending_seek;           // -1: none
    int timer;
    // user interface
    int ui_state;
    uint32_t ui_ms;
    char time_text[24];
    uint16_t *xmap;
    int xmap_dw, xmap_sw;
} video_t;

static void io_task(void *arg)
{
    video_t *v = arg;
    int64_t fd_pos = -1;
    while (!v->quit) {
        xSemaphoreTake(v->mtx, portMAX_DELAY);
        uint32_t gen = v->gen, pos = v->fill_end, play = v->play_pos;
        xSemaphoreGive(v->mtx);
        uint32_t room = v->ring_size - (pos - play);
        if (pos >= v->file_end || room < 4096) { vTaskDelay(pdMS_TO_TICKS(5)); continue; }
        uint32_t n = IO_CHUNK;
        if (n > room) n = room;
        if (n > v->file_end - pos) n = v->file_end - pos;
        uint32_t off = pos % v->ring_size, n1 = v->ring_size - off;
        if (n1 > n) n1 = n;
        if (fd_pos != (int64_t)pos && lseek(v->fd, (off_t)pos, SEEK_SET) != (off_t)pos) { v->io_error = true; break; }
        ssize_t r = read(v->fd, v->ring + off, n1);
        if (r <= 0) { v->io_error = true; break; }
        uint32_t got = (uint32_t)r;
        fd_pos = (int64_t)pos + r;
        if ((uint32_t)r == n1 && n > n1) {               // the chunk wraps around the end of the ring
            ssize_t r2 = read(v->fd, v->ring, n - n1);
            if (r2 > 0) { got += (uint32_t)r2; fd_pos += r2; }
            else if (r2 < 0) { v->io_error = true; break; }
        }
        xSemaphoreTake(v->mtx, portMAX_DELAY);
        if (v->gen == gen) v->fill_end = pos + got;       // else: a seek happened meanwhile, the bytes are useless
        else fd_pos = -1;
        xSemaphoreGive(v->mtx);
    }
    v->task_done = true;
    vTaskDelete(NULL);
}

static void free_video(video_t *v)
{
    if (v->task_started) {
        v->quit = true;
        for (int i = 0; i < 300 && !v->task_done; i++) vTaskDelay(pdMS_TO_TICKS(10));
        if (!v->task_done) { ESP_LOGW(TAG, "reader task did not stop: buffers are leaked on purpose"); return; }
    }
    if (v->fd >= 0) close(v->fd);
    if (v->mtx) vSemaphoreDelete(v->mtx);
    free(v->index); free(v->fb); free(v->scratch); free(v->ring); free(v->xmap);
    free(v);
}

static bool frame_ready(video_t *v, uint32_t i)
{
    uint32_t end = v->index[i + 1] & BVV_OFFSET_MASK;
    xSemaphoreTake(v->mtx, portMAX_DELAY);
    uint32_t fe = v->fill_end;
    xSemaphoreGive(v->mtx);
    return end <= fe;
}

// Decodes frame v->next (which frame_ready() said is buffered) into the picture.
static int decode_next(video_t *v)
{
    uint32_t i = v->next;
    uint32_t a = v->index[i] & BVV_OFFSET_MASK, b = v->index[i + 1] & BVV_OFFSET_MASK, n = b - a;
    uint32_t off = a % v->ring_size, n1 = v->ring_size - off;
    if (n1 > n) n1 = n;
    memcpy(v->scratch, v->ring + off, n1);
    if (n > n1) memcpy(v->scratch + n1, v->ring, n - n1);
    xSemaphoreTake(v->mtx, portMAX_DELAY);
    v->play_pos = b;                                      // the reader may now reuse these bytes
    xSemaphoreGive(v->mtx);
    int r = bvv_decode(v->scratch, n, v->fb, (size_t)v->info.w * v->info.h, (v->index[i] & BVV_KEY_FLAG) != 0);
    if (r) return r;
    v->shown = i;
    v->next = i + 1;
    v->have_frame = true;
    return 0;
}

// Jump to a frame: restart reading at the key frame before it; the player then decodes quickly up to the frame.
static void do_seek(video_t *v, uint32_t target)
{
    if (target >= v->info.frames) target = v->info.frames - 1;
    uint32_t k = target;
    while (k > 0 && !(v->index[k] & BVV_KEY_FLAG)) k--;
    uint32_t off = v->index[k] & BVV_OFFSET_MASK;
    xSemaphoreTake(v->mtx, portMAX_DELAY);
    v->gen++;
    v->play_pos = v->fill_end = off;
    xSemaphoreGive(v->mtx);
    uint32_t now = os_uptime_ms();
    v->next = k;
    v->hold = target;
    v->t0 = now - bvv_frame_ms(&v->info, target);
    v->last_tick = now;
    v->ended = false;
    v->pending_seek = -1;
}

static void seek_rel(video_t *v, int32_t ms)
{
    int64_t cur = bvv_frame_ms(&v->info, v->shown), t = cur + ms;
    if (t < 0) t = 0;
    uint32_t f = (uint32_t)((uint64_t)t * v->info.fps_num / (1000ull * v->info.fps_den));
    do_seek(v, f);
}

static void toggle_play(video_t *v)
{
    uint32_t now = os_uptime_ms();
    if (v->ended) { do_seek(v, 0); v->playing = true; return; }
    v->playing = !v->playing;
    if (v->playing) v->t0 = now - bvv_frame_ms(&v->info, v->have_frame ? v->shown : 0);
    else v->hold = v->have_frame ? v->shown : 0;
    v->last_tick = now;
}

static void fmt_time(char *b, int n, uint32_t ms)
{
    uint32_t s = ms / 1000;
    if (s >= 3600) snprintf(b, n, "%u:%02u:%02u", (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
    else snprintf(b, n, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
}

static void refresh_ui(video_t *v, uint32_t now, bool force)
{
    int st = v->ended ? 3 : v->buffering ? 2 : v->playing ? 0 : 1;
    if (force || st != v->ui_state) {
        v->ui_state = st;
        ui_set_text(v->btn, st == 3 ? "Replay" : v->playing ? "Pause" : "Play");
        char t[120];
        snprintf(t, sizeof(t), "%s%s - Video Player", fs_basename(v->path), st == 2 ? " (buffering...)" : st == 1 ? " (paused)" : st == 3 ? " (end)" : "");
        wm_set_title(v->win, t);
    }
    if (force || now - v->ui_ms >= 250) {
        v->ui_ms = now;
        char a[12], b[12], t[28];
        fmt_time(a, sizeof(a), bvv_frame_ms(&v->info, v->have_frame ? v->shown : 0));
        fmt_time(b, sizeof(b), bvv_frame_ms(&v->info, v->info.frames));
        snprintf(t, sizeof(t), "%s / %s", a, b);
        if (strcmp(t, v->time_text)) { strcpy(v->time_text, t); ui_set_text(v->time, t); }
        if (!input_buttons()) {                           // not while the slider is being dragged
            int pos = v->info.frames > 1 ? (int)((uint64_t)v->shown * 1000 / (v->info.frames - 1)) : 0;
            if (pos != ui_slider_get(v->slider)) ui_slider_set(v->slider, pos);
        }
    }
}

static void fail_video(video_t *v, const char *msg)
{
    v->failed = true;
    timer_del(v->timer);
    v->timer = 0;
    window_t *w = v->win;
    msgbox(w, "Video Player", msg, MB_ERROR, MB_OK);
    if (wm_valid(w)) wm_close(w);
}

static void tick(void *arg)
{
    video_t *v = arg;
    if (v->failed) return;
    const bvv_info_t *in = &v->info;
    uint32_t now = os_uptime_ms();
    uint32_t dt = now - v->last_tick;
    v->last_tick = now;

    if (v->io_error || (v->usb && !usb_storage_mounted())) { fail_video(v, "The drive stopped answering (was it unplugged?)."); return; }
    if (v->pending_seek >= 0) { do_seek(v, (uint32_t)v->pending_seek); now = os_uptime_ms(); }

    uint32_t want;
    if (v->playing) {
        int32_t el = (int32_t)(now - v->t0);
        want = el <= 0 ? 0 : (uint32_t)((uint64_t)el * in->fps_num / (1000ull * in->fps_den));
    } else want = v->hold;
    if (want >= in->frames) want = in->frames - 1;

    bool changed = false, stalled = false;
    uint32_t started = now;
    while (v->next <= want) {
        if (!frame_ready(v, v->next)) { stalled = true; break; }
        if (decode_next(v)) { fail_video(v, "This video is damaged: a frame could not be decoded."); return; }
        changed = true;
        if (os_uptime_ms() - started > MAX_DECODE_MS) break;
    }
    if (v->playing && stalled) v->t0 += dt;               // the clock waits for the drive
    v->buffering = stalled;

    if (v->playing && v->next >= in->frames) {
        if (v->loop) { do_seek(v, 0); }
        else { v->playing = false; v->ended = true; v->hold = in->frames - 1; }
    }
    if (changed) ui_invalidate(v->canvas);
    refresh_ui(v, now, false);
}

// ---- painting: the picture is centred and enlarged to fit the window (nearest neighbour, whole multiples when they fit)

static void picture_size(video_t *v, int cw, int ch, int *dw, int *dh)
{
    int sw = v->info.w, sh = v->info.h;
    if (!v->fit && sw <= cw && sh <= ch) { *dw = sw; *dh = sh; return; }
    int w, h;
    if ((long)cw * sh <= (long)ch * sw) { w = cw; h = sh * cw / sw; } else { h = ch; w = sw * ch / sh; }
    int z = cw / sw < ch / sh ? cw / sw : ch / sh;
    if (z >= 1 && sw * z * 10 >= w * 9) { w = sw * z; h = sh * z; }   // a whole multiple within 10% of the best fit looks sharper
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    *dw = w; *dh = h;
}

static void canvas_paint(widget_t *w, gfx_t *g)
{
    video_t *v = w->win->user;
    int cw = w->r.w, ch = w->r.h, sw = v->info.w, sh = v->info.h, dw, dh;
    picture_size(v, cw, ch, &dw, &dh);
    int ox = (cw - dw) / 2, oy = (ch - dh) / 2;
    if (oy > 0) { gfx_fill(g, 0, 0, cw, oy, C_BLACK); gfx_fill(g, 0, oy + dh, cw, ch - oy - dh, C_BLACK); }
    if (ox > 0) { gfx_fill(g, 0, oy, ox, dh, C_BLACK); gfx_fill(g, ox + dw, oy, cw - ox - dw, dh, C_BLACK); }
    if (!v->have_frame) { gfx_fill(g, ox, oy, dw, dh, C_BLACK); return; }
    if (dw == sw && dh == sh) { gfx_blit(g, ox, oy, sw, sh, v->fb, sw); return; }
    if (v->xmap_dw != dw || v->xmap_sw != sw) {
        uint16_t *m = realloc(v->xmap, dw * sizeof(uint16_t));
        if (!m) return;
        v->xmap = m;
        for (int i = 0; i < dw; i++) m[i] = (uint16_t)(i * sw / dw);
        v->xmap_dw = dw; v->xmap_sw = sw;
    }
    int y0 = g->cy0 - g->oy - oy, y1 = g->cy1 - 1 - g->oy - oy;
    int x0 = g->cx0 - g->ox - ox, x1 = g->cx1 - 1 - g->ox - ox;
    if (y0 < 0) y0 = 0;
    if (x0 < 0) x0 = 0;
    if (y1 >= dh) y1 = dh - 1;
    if (x1 >= dw) x1 = dw - 1;
    if (x1 < x0 || y1 < y0) return;
    int n = x1 - x0 + 1;
    uint8_t line[VGA_W];
    if (n > VGA_W) n = VGA_W;
    int last = -1;
    for (int y = y0; y <= y1; y++) {
        int sy = (int)((long)y * sh / dh);
        if (sy != last) {
            const uint8_t *s = v->fb + (size_t)sy * sw;
            for (int i = 0; i < n; i++) line[i] = s[v->xmap[x0 + i]];
            last = sy;
        }
        gfx_blit(g, ox + x0, oy + y, n, 1, line, n);
    }
}

static void toggle_max(video_t *v) { wm_maximize(v->win, !(v->win->flags & WIN_MAXIMIZED)); }

static bool canvas_key(widget_t *w, const event_t *e)
{
    video_t *v = w->win->user;
    if (!e->down) return false;
    switch (e->key) {
    case K_SPACE: toggle_play(v); break;
    case K_LEFT:  seek_rel(v, -5000); break;
    case K_RIGHT: seek_rel(v, 5000); break;
    case K_DOWN:  seek_rel(v, -30000); break;
    case K_UP:    seek_rel(v, 30000); break;
    case K_HOME:  do_seek(v, 0); break;
    case K_F:     toggle_max(v); break;
    case K_Z:     v->fit = !v->fit; ui_invalidate(v->canvas); break;
    case K_L:     v->loop = !v->loop; break;
    case K_ESC:   wm_close(w->win); return true;
    default: return false;
    }
    refresh_ui(v, os_uptime_ms(), true);
    return true;
}

static void canvas_mouse(widget_t *w, int type, int x, int y, int btn, int clicks)
{
    video_t *v = w->win->user;
    if (type == EV_MOUSE_DOWN && btn == BTN_LEFT) {
        toggle_play(v);                                   // a double click toggles twice (no change) and then goes full screen
        if (clicks == 2) toggle_max(v);
        refresh_ui(v, os_uptime_ms(), true);
    }
}
static const canvas_ops_t canvas_ops = {canvas_paint, canvas_key, canvas_mouse};

static void btn_click(widget_t *b, int code)
{
    video_t *v = b->win->user;
    toggle_play(v);
    refresh_ui(v, os_uptime_ms(), true);
    ui_focus(v->canvas);
}

static void slider_change(widget_t *s, int code)
{
    video_t *v = s->win->user;
    if (code == UI_CHANGE && v->info.frames > 1) v->pending_seek = (int32_t)((uint64_t)ui_slider_get(s) * (v->info.frames - 1) / 1000);
}

static void win_layout(window_t *w)
{
    video_t *v = w->user;
    int cw = wm_client_w(w), ch = wm_client_h(w);
    ui_set_rect(v->canvas, 0, 0, cw, ch - BAR_H);
    ui_set_rect(v->btn, 4, ch - BAR_H + 4, 64, 22);
    ui_set_rect(v->slider, 74, ch - BAR_H + 3, cw - 74 - 108, 24);
    ui_set_rect(v->time, cw - 100, ch - BAR_H + 8, 96, 14);
}

static void win_destroy(window_t *w)
{
    video_t *v = w->user;
    if (v->timer) timer_del(v->timer);
    free_video(v);
}

static void play_file(const char *path)
{
    const char *err = NULL;
    video_t *v = calloc(1, sizeof(video_t));
    if (!v) return;
    v->fd = -1;
    v->pending_seek = -1;
    v->fit = true;
    strlcpy(v->path, path, sizeof(v->path));
    v->usb = !strncmp(path, USB_ROOT "/", strlen(USB_ROOT) + 1);
    wm_busy(true);
    if (v->usb && !usb_storage_mounted()) { err = "The USB drive is no longer mounted."; goto fail; }
    v->fd = open(path, O_RDONLY);
    if (v->fd < 0) { err = "The file could not be opened."; goto fail; }
    struct stat st;
    if (fstat(v->fd, &st) != 0 || st.st_size < BVV_HEADER_SIZE + 8) { err = "The file is empty or too small."; goto fail; }
    if ((uint64_t)st.st_size >= BVV_KEY_FLAG) { err = "The file is larger than 2 GB."; goto fail; }
    uint8_t hdr[BVV_HEADER_SIZE];
    if (read(v->fd, hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr) || bvv_parse_header(hdr, sizeof(hdr), &v->info) != BVV_OK) {
        err = "This is not a Bevel video (.bvv). Videos must be prepared on a PC first: see docs/VIDEO.md.";
        goto fail;
    }
    const bvv_info_t *in = &v->info;
    if (in->w > VGA_W || in->h > VGA_H) { err = "This video is bigger than the screen."; goto fail; }
    size_t nbytes = (size_t)(in->frames + 1) * 4;
    v->index = heap_caps_malloc(nbytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!v->index) { err = "Not enough memory for the frame index."; goto fail; }
    if (lseek(v->fd, (off_t)in->index_off, SEEK_SET) != (off_t)in->index_off) { err = "The index could not be read."; goto fail; }
    size_t got = 0;
    while (got < nbytes) {
        size_t want = nbytes - got > 16384 ? 16384 : nbytes - got;
        ssize_t k = read(v->fd, (uint8_t *)v->index + got, want);
        if (k <= 0) break;
        got += (size_t)k;
    }
    if (got != nbytes) { err = "The file is cut short (incomplete copy?)."; goto fail; }
    if (bvv_check_index(in, v->index, (uint64_t)st.st_size) != BVV_OK) { err = "The frame index is damaged."; goto fail; }

    size_t npix = (size_t)in->w * in->h;
    uint32_t ring = VIDEO_RING_KB * 1024;
    if (ring < in->max_frame * 2 + IO_CHUNK) ring = (in->max_frame * 2 + IO_CHUNK + 4095) & ~4095u;
    if (ring > 3u * 1024 * 1024) { err = "The frames of this video are too big for the buffer."; goto fail; }
    v->ring_size = ring;
    v->fb = heap_caps_calloc(1, npix, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    v->scratch = heap_caps_malloc(in->max_frame, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    v->ring = heap_caps_malloc(ring, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    v->mtx = xSemaphoreCreateMutex();
    if (!v->fb || !v->scratch || !v->ring || !v->mtx) { err = "Not enough memory to play this video."; goto fail; }
    v->file_end = in->index_off;
    v->play_pos = v->fill_end = v->index[0] & BVV_OFFSET_MASK;
    if (xTaskCreatePinnedToCore(io_task, "vid_io", 3072, v, 3, NULL, SYS_CORE) != pdPASS) { err = "Could not start the reader task."; goto fail; }
    v->task_started = true;

    int max_cw = SCR_W - 2 * BORDER_W - 8, max_ch = DESK_H - TITLE_H - 2 * BORDER_W - 8;
    int cw = in->w < 300 ? 300 : in->w, ch = in->h + BAR_H;
    if (cw > max_cw) cw = max_cw;
    if (ch > max_ch) ch = max_ch;
    window_t *w = wm_create(fs_basename(path), cw, ch, WIN_RESIZABLE);
    w->icon = &icon16_image;
    w->user = v;
    w->min_w = 300; w->min_h = 150;
    v->win = w;
    v->canvas = ui_canvas(w, 0, 0, cw, ch - BAR_H, &canvas_ops, true);
    v->btn = ui_button(w, 4, ch - BAR_H + 4, 64, 22, "Pause", btn_click);
    v->slider = ui_slider(w, 74, ch - BAR_H + 3, cw - 74 - 108, 0, 1000, 0);
    v->slider->on_action = slider_change;
    v->time = ui_label(w, cw - 100, ch - BAR_H + 8, 96, 14, "0:00");
    w->on_resize = win_layout;
    w->on_destroy = win_destroy;
    v->ui_state = -1;
    v->playing = true;
    v->t0 = v->last_tick = os_uptime_ms();
    v->timer = timer_add(TICK_MS, true, tick, v);
    wm_show(w);
    ui_focus(v->canvas);
    refresh_ui(v, v->t0, true);
    wm_busy(false);
    return;
fail:
    wm_busy(false);
    free_video(v);
    msgbox(NULL, "Video Player", err, MB_ERROR, MB_OK);
}

// ================================================================ finding videos

typedef struct { char path[200]; char name[64]; uint32_t size; uint8_t ready; uint8_t where; } vitem_t;   // where: 0 drive, 1 USB, 2 SD

static const struct { const char *dir; uint8_t where; } s_scan[] = {
    {USB_ROOT, 1}, {USB_ROOT "/Videos", 1}, {USB_ROOT "/Video", 1}, {USB_ROOT "/Movies", 1},
    {SD_ROOT, 2}, {SD_ROOT "/Videos", 2}, {DISK_ROOT "/Videos", 0}, {DISK_ROOT, 0},
};

static const char *const s_where_name[] = {"Drive", "USB drive", "SD card"};

bool video_is_source_ext(const char *x)
{
    static const char *const e[] = {"mp4", "m4v", "mov", "mkv", "avi", "webm", "mpg", "mpeg", "wmv", "flv"};
    for (size_t i = 0; i < sizeof(e) / sizeof(e[0]); i++) if (!strcasecmp(x, e[i])) return true;
    return false;
}

static bool sibling_bvv(const char *dir, const char *name, char *out, int n)
{
    char stem[72];
    strlcpy(stem, name, sizeof(stem));
    char *dot = strrchr(stem, '.');
    if (dot) *dot = 0;
    snprintf(out, n, "%s/%s.bvv", dir, stem);
    return fs_exists(out);
}

// Fills out[] with the .bvv files (ready) and the source videos without a prepared copy (not ready). only_where < 0: every drive.
static int scan_videos(vitem_t *out, int max, int only_where)
{
    int n = 0;
    for (size_t d = 0; d < sizeof(s_scan) / sizeof(s_scan[0]) && n < max; d++) {
        if (only_where >= 0 && s_scan[d].where != only_where) continue;
        fs_entry_t *list;
        int cnt = fs_list(s_scan[d].dir, &list);
        if (cnt < 0) continue;
        for (int i = 0; i < cnt && n < max; i++) {
            const fs_entry_t *e = &list[i];
            if (e->is_dir) continue;
            const char *x = fs_ext(e->name);
            bool ready = !strcasecmp(x, "bvv");
            char sib[300];
            if (!ready && (!video_is_source_ext(x) || sibling_bvv(s_scan[d].dir, e->name, sib, sizeof(sib)))) continue;
            vitem_t *it = &out[n++];
            fs_join(it->path, sizeof(it->path), s_scan[d].dir, e->name);
            strlcpy(it->name, e->name, sizeof(it->name));
            it->size = e->size;
            it->ready = ready;
            it->where = s_scan[d].where;
        }
        free(list);
    }
    return n;
}

static void prepare_help(window_t *owner, const char *name)
{
    char t[420];
    snprintf(t, sizeof(t),
             "%s%sBevel OS plays prepared videos (.bvv). It cannot decode MP4 itself, so each video is prepared once on a PC:\n\n"
             "python tools\\bvv_convert.py E:\\\n(E: = this USB drive) or drop the drive or the file on tools\\prepare_videos.bat.\n\n"
             "NAME.bvv appears beside each MP4. Plug the drive back in and open it here.",
             name ? name : "", name ? " has to be prepared first.\n\n" : "");
    msgbox(owner, "Prepare videos", t, MB_INFO, MB_OK);
}

void video_open_source(window_t *owner, const char *path)
{
    char dir[300], sib[320];
    strlcpy(dir, path, sizeof(dir));
    char *sl = strrchr(dir, '/');
    if (sl) *sl = 0;
    if (sibling_bvv(dir, fs_basename(path), sib, sizeof(sib))) { play_file(sib); return; }
    prepare_help(owner, fs_basename(path));
}

// ================================================================ the library window

typedef struct { window_t *win; widget_t *list, *status, *chk; vitem_t *items; int n; } lib_t;
static lib_t *s_lib;

static void lib_get(widget_t *lv, int i, lv_item_t *it)
{
    lib_t *l = lv->win->user;
    static char size[24];
    const vitem_t *x = &l->items[i];
    it->text = x->name;
    it->icon = &icon16_image;
    os_fmt_size(size, sizeof(size), x->size);
    it->col[0] = size;
    it->col[1] = x->ready ? "Ready" : "Needs preparing";
    it->col[2] = s_where_name[x->where];
}

static void lib_rescan(lib_t *l)
{
    l->n = scan_videos(l->items, LIB_MAX, -1);
    ui_listview_set_count(l->list, l->n);
    char t[100];
    if (l->n) {
        int ready = 0;
        for (int i = 0; i < l->n; i++) ready += l->items[i].ready;
        snprintf(t, sizeof(t), "%d video%s: %d ready, %d to prepare", l->n, l->n == 1 ? "" : "s", ready, l->n - ready);
    } else snprintf(t, sizeof(t), "No videos found. Put .bvv files on a USB drive (or in /disk/Videos).");
    ui_set_text(l->status, t);
}

static void lib_open(lib_t *l)
{
    int i = ui_listview_sel(l->list);
    if (i < 0 || i >= l->n) return;
    if (l->items[i].ready) play_file(l->items[i].path);
    else prepare_help(l->win, l->items[i].name);
}

static void lib_list_action(widget_t *w, int code) { if (code == UI_ACTIVATE) lib_open(w->win->user); }
static void lib_play(widget_t *b, int code) { lib_open(b->win->user); }
static void lib_rescan_btn(widget_t *b, int code) { lib_rescan(b->win->user); }
static void lib_help(widget_t *b, int code) { prepare_help(b->win, NULL); }
static void lib_close(widget_t *b, int code) { wm_close(b->win); }

static void lib_chk(widget_t *c, int code)
{
    if (code != UI_CHANGE) return;
    video_autoplay = ui_checked(c);
    if (!settings_save()) msgbox(c->win, "Videos", "The setting is in use but could not be saved to the drive.", MB_WARN, MB_OK);
}

static void lib_destroy(window_t *w)
{
    lib_t *l = w->user;
    free(l->items);
    free(l);
    s_lib = NULL;
}

static void lib_window(void)
{
    if (s_lib) { wm_activate(s_lib->win); return; }
    lib_t *l = calloc(1, sizeof(lib_t));
    l->items = heap_caps_malloc(sizeof(vitem_t) * LIB_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!l->items) { free(l); return; }
    window_t *w = wm_create("Video Library", 440, 256, 0);
    w->icon = &icon16_image;
    w->user = l;
    w->on_destroy = lib_destroy;
    l->win = w;
    s_lib = l;
    l->list = ui_listview(w, 8, 8, 424, 168, lib_get);
    static const char *const titles[] = {"Name", "Size", "Status", "Where"};
    static const int widths[] = {170, 70, 100, 80};
    ui_listview_columns(l->list, 4, titles, widths);
    l->list->on_action = lib_list_action;
    l->status = ui_label(w, 8, 182, 424, 14, "");
    l->chk = ui_checkbox(w, 8, 200, 424, "Offer to open this when a USB drive with videos is plugged in", video_autoplay != 0);
    l->chk->on_action = lib_chk;
    widget_t *b = ui_button(w, 8, 226, 70, 24, "&Play", lib_play);
    w->def_btn = b;
    ui_button(w, 84, 226, 70, 24, "&Rescan", lib_rescan_btn);
    ui_button(w, 160, 226, 120, 24, "&How to prepare...", lib_help);
    ui_button(w, 362, 226, 70, 24, "&Close", lib_close);
    lib_rescan(l);
    if (l->n) ui_listview_select(l->list, 0);
    wm_show(w);
}

void app_video(const char *arg)
{
    if (!arg || !arg[0]) { lib_window(); return; }
    if (video_is_source_ext(fs_ext(arg))) { video_open_source(NULL, arg); return; }
    play_file(arg);
}

// ================================================================ plug-in watcher ("AutoPlay")

static void watch_tick(void *arg)
{
    static bool was_mounted, busy;
    bool m = usb_storage_mounted();
    if (m == was_mounted) return;
    was_mounted = m;
    if (!m || !video_autoplay || busy) return;
    busy = true;
    vitem_t *it = heap_caps_malloc(sizeof(vitem_t) * LIB_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (it) {
        int n = scan_videos(it, LIB_MAX, 1), ready = 0;
        for (int i = 0; i < n; i++) ready += it[i].ready;
        free(it);
        if (n > 0) {
            char t[160];
            snprintf(t, sizeof(t), "The USB drive has %d video%s: %d ready to play, %d to prepare on a PC.\nOpen the Video Library?",
                     n, n == 1 ? "" : "s", ready, n - ready);
            if (msgbox(NULL, "USB drive", t, MB_ASK, MB_YESNO) == ID_YES) lib_window();
        }
    }
    busy = false;
}

void video_init(void) { timer_add(1000, true, watch_tick, NULL); }
