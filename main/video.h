// Video player and video library (prepared .bvv files; see bvv.h and docs/VIDEO.md).
#pragma once
#include <stdbool.h>
#include "wm.h"

extern int video_autoplay;                  // 1: offer to open the Video Library when a USB drive with videos is plugged in

void video_init(void);                      // GUI task, after wm_init(): starts the plug-in watcher
void app_video(const char *arg);            // NULL: the library; a .bvv path: plays it (an MP4 path: see video_open_source)
bool video_is_source_ext(const char *ext);  // mp4, mkv, avi...: a video that still has to be prepared on a PC
// A source video (MP4...) was opened: plays the prepared NAME.bvv beside it, or explains how to prepare it.
void video_open_source(window_t *owner, const char *path);
