// The clock (see clock.h). Zones are POSIX TZ strings, so daylight saving needs no table of dates.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <sys/time.h>
#include "clock.h"
#ifndef CLOCK_HOST
#include "esp_log.h"
#include "esp_sntp.h"
static const char *TAG = "clock";
#endif

static const struct { const char *name, *tz; } s_zones[] = {
    {"UTC", "UTC0"},
    {"London, Lisbon", "GMT0BST,M3.5.0/1,M10.5.0"},
    {"Zurich, Paris, Berlin, Rome", "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Athens, Helsinki, Kyiv", "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Istanbul, Moscow", "<+03>-3"},
    {"Dubai", "<+04>-4"},
    {"India", "IST-5:30"},
    {"Bangkok, Jakarta", "<+07>-7"},
    {"China, Singapore", "CST-8"},
    {"Japan, Korea", "JST-9"},
    {"Sydney", "AEST-10AEDT,M10.1.0,M4.1.0/3"},
    {"Auckland", "NZST-12NZDT,M9.5.0,M4.1.0/3"},
    {"Hawaii", "HST10"},
    {"US Pacific", "PST8PDT,M3.2.0,M11.1.0"},
    {"US Mountain", "MST7MDT,M3.2.0,M11.1.0"},
    {"US Central", "CST6CDT,M3.2.0,M11.1.0"},
    {"US Eastern", "EST5EDT,M3.2.0,M11.1.0"},
    {"Sao Paulo, Buenos Aires", "<-03>3"},
};
#define NZONES ((int)(sizeof(s_zones) / sizeof(s_zones[0])))
#ifdef CLOCK_HOST
time_t clock_test_now;                                       // the test sets "now" (a normal user may not set the PC clock)
static time_t now_s(void) { return clock_test_now; }
#else
static time_t now_s(void) { return time(NULL); }
#endif
static int s_zone = -1;
static bool s_ntp = true, s_net, s_synced;

int clock_zone_count(void) { return NZONES; }
const char *clock_zone_name(int i) { return i >= 0 && i < NZONES ? s_zones[i].name : ""; }

void clock_set_zone(int i)
{
    if (i < 0 || i >= NZONES) i = 2;
    s_zone = i;
    setenv("TZ", s_zones[i].tz, 1);
    tzset();
}

int clock_zone(void) { if (s_zone < 0) clock_set_zone(2); return s_zone; }     // default: Zurich, Paris, Berlin

bool clock_valid(void) { return now_s() > 1704067200; }     // after 2024-01-01: something has set the time

#ifndef CLOCK_HOST
static void synced_cb(struct timeval *tv)
{
    (void)tv;
    s_synced = true;
    ESP_LOGI(TAG, "time set from the network");
}

static void ntp_start(void)
{
    if (esp_sntp_enabled()) return;
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");            // one server: lwIP is built with a single SNTP slot
    sntp_set_time_sync_notification_cb(synced_cb);
    esp_sntp_init();
}
static void ntp_stop(void) { if (esp_sntp_enabled()) esp_sntp_stop(); }
#else
static void ntp_start(void) { s_synced = true; }
static void ntp_stop(void) {}
#endif

void clock_ntp_enable(bool on)
{
    s_ntp = on;
    if (!s_net) return;
    if (on) ntp_start(); else ntp_stop();
}
bool clock_ntp_enabled(void) { return s_ntp; }

void clock_net_up(void)
{
    s_net = true;
    if (s_ntp) ntp_start();
}

const char *clock_status(void)
{
    if (s_synced && clock_valid()) return s_ntp ? "Set from the network." : "Set from the network (updates are off).";
    if (!s_ntp) return clock_valid() ? "Updates are off." : "Not set: network time is off.";
    return s_net ? "Asking the time server..." : "Waiting for Wi-Fi (open Network).";
}

void clock_format(char *buf, int n, bool seconds)
{
    if (s_zone < 0) clock_set_zone(2);
    if (!clock_valid()) { snprintf(buf, n, seconds ? "--:--:--" : "--:--"); return; }
    time_t t = now_s();
    struct tm tm;
    localtime_r(&t, &tm);
    if (seconds) snprintf(buf, n, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
    else snprintf(buf, n, "%02d:%02d", tm.tm_hour, tm.tm_min);
}
