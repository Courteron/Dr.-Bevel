// Enlarged view of a picture from a web page (opened by a click on a thumbnail in the browser).
#pragma once
#include <stdint.h>

// fetch_url: where to load the full picture from (http(s):// or file://). thumb: the small version already decoded
// (RGB222, tw x th), shown enlarged while the picture loads. picture_url / link_url (may be NULL): what the buttons
// "Open picture" and "Open link" pass to nav().
void img_preview_open(const char *fetch_url, const char *title, const uint8_t *thumb, int tw, int th,
                      const char *picture_url, const char *link_url, void (*nav)(const char *url));
void img_preview_close(void);
