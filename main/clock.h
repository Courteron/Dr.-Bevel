// The clock: time zone and network time (SNTP). Without a battery-backed chip the time starts unset at every power-up and is
// taken from the network as soon as Wi-Fi is up; until then the taskbar shows the uptime.
#pragma once
#include <stdbool.h>

int clock_zone_count(void);
const char *clock_zone_name(int i);
int clock_zone(void);
void clock_set_zone(int i);              // applies the zone (the system keeps UTC, localtime() uses the zone)
bool clock_valid(void);                  // the time has been set (by the network)
void clock_ntp_enable(bool on);          // ask a time server whenever Wi-Fi is up
bool clock_ntp_enabled(void);
void clock_net_up(void);                 // Wi-Fi got an address: start the time request if it is enabled
const char *clock_status(void);          // one line for the Clock dialog
void clock_format(char *buf, int n, bool seconds);   // local time, "14:03" or "14:03:27"; "--:--" when not set
