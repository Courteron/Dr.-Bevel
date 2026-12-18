// FTP server: reach the files of the board from a PC over Wi-Fi (FileZilla, the Windows Explorer, `ftp`, WinSCP...).
// One client at a time, passive mode (PASV / EPSV), binary transfers, UTF-8 names. The login is a user name and a password
// that must be set: there is no anonymous access. FTP is not encrypted: use it on a network you trust.
// The virtual root "/" holds one folder per mounted volume (disk, usb, sd); nothing outside them can be reached.
#pragma once
#include <stdbool.h>

typedef struct { const char *name; const char *path; } ftpd_vol_t;

extern char ftpd_user[33], ftpd_pass[33];
extern int ftpd_autostart;               // start when Wi-Fi comes up (settings.ini: ftp=1)

void ftpd_set_volumes(const ftpd_vol_t *vols, int n);   // default: disk, usb, sd of the system
bool ftpd_start(int port);               // false: no password set, already running, or the task could not start
void ftpd_stop(void);                    // returns when the server has stopped
bool ftpd_running(void);
int  ftpd_port(void);
const char *ftpd_status(void);           // one line: "Not running", "Listening on port 21", "Client connected"...
void ftpd_net_up(void);                  // Wi-Fi got an address: start the server if it is set to start automatically

void app_ftp(const char *arg);           // the "FTP Server" window (app_ftp.c)
