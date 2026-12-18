
#include <stdio.h>
#include <string.h>
#include "bevel.h"

/* ---------- WIDGETS ---------- */

int inside(int px, int py, int x, int y, int w, int h)
{
    return px >= x && px < x + w &&
           py >= y && py < y + h;
}

/* Bouton : retourne 1 lorsqu'il est cliqué */
int button(
    const bevel_api_t *os,
    int x, int y, int w, int h,
    const char *label,
    bv_event_t *e,
    int *pressed)
{
    int clicked = 0;

    if (e != NULL) {
        int hover = inside(e->x, e->y, x, y, w, h);

        if (e->type == BV_MOUSE_DOWN && hover)
            *pressed = 1;

        if (e->type == BV_MOUSE_UP) {
            clicked = (*pressed && hover);
            *pressed = 0;
        }
    }

    os->bevel(x, y, w, h, !(*pressed));

    int tw = os->text_width(label, BV_FONT_UI);
    os->text(x + (w - tw) / 2,
             y + (h - 8) / 2,
             label, BV_FONT_UI, BV_RGB(0, 0, 0));

    return clicked;
}

/* Champ texte : retourne 1 quand Entrée est pressée */
int input_box(
    const bevel_api_t *os,
    int x, int y, int w, int h,
    char *buffer, int capacity,
    bv_event_t *e,
    int *focused)
{
    int submitted = 0;

    if (e != NULL) {
        if (e->type == BV_MOUSE_DOWN)
            *focused = inside(e->x, e->y, x, y, w, h);

        if (*focused && e->type == BV_KEY_DOWN) {
            int len = strlen(buffer);

            if (e->key == 0x2A) {
                if (len > 0)
                    buffer[len - 1] = '\0';
            }
            else if (e->key == BV_K_ENTER) {
                submitted = 1;
            }
            else if (e->ch >= 32 && e->ch <= 126 &&
                     len < capacity - 1) {
                buffer[len] = e->ch;
                buffer[len + 1] = '\0';
            }
        }
    }

    os->fill(x, y, w, h, BV_RGB(3, 3, 3));
    os->frame(x, y, w, h,
              *focused ? BV_RGB(0, 3, 3) : BV_RGB(1, 1, 1));

    os->text(x + 4, y + (h - 8) / 2,
             buffer, BV_FONT_UI, BV_RGB(0, 0, 0));

    return submitted;
}

/* ---------- APPLICATION ---------- */

int app_main(const bevel_api_t *os, const char *arg)
{
    if (os->version < 2) return 1;
    if (os->win_open("Wikipedia", 300, 200) != 0) return 1;

    char ssid[34] = {0};
    char ip[20] = {0};
    char search[100] = "";

    int button_pressed = 0;
    int input_focused = 0;

    int status = os->net_status(
        ssid, sizeof(ssid),
        ip, sizeof(ip)
    );

    for (;;) {
        bv_event_t e;

        if (os->event(&e, 30)) {
            if (e.type == BV_CLOSE)
                return 0;

            if (e.type == BV_KEY_DOWN && e.key == BV_K_ESC)
                return 0;

            /* Traitement du champ */
            if (input_box(os, 10, 70, 280, 25,
                          search, sizeof(search),
                          &e, &input_focused)) {
                os->log(search);
            }

            /* Traitement du bouton */
            if (button(os, 10, 110, 120, 30,
                       "Rechercher", &e, &button_pressed)) {
                os->flush();
		os->text(10, 60, strcat("Searching for : ", search), BV_FONT_UI, BV_RGB(3, 3, 3));
            }
        }

        /* Affichage */
        os->clear(BV_RGB(2, 2, 2));

        if (status == BV_NET_CONNECTED) {
            os->text(10, 5, "Connecte", BV_FONT_UI,
                     BV_RGB(0, 3, 1));
            os->text(10, 25, ssid, BV_FONT_UI,
                     BV_RGB(3, 3, 3));
            os->text(10, 45, ip, BV_FONT_UI,
                     BV_RGB(3, 3, 3));
        }
        else {
            os->text(10, 5, "Pas de connexion",
                     BV_FONT_UI, BV_RGB(3, 0, 0));
        }

        os->text(10, 60, "Recherche Wikipedia :",
                 BV_FONT_UI, BV_RGB(3, 3, 3));

        input_box(os, 10, 70, 280, 25,
                  search, sizeof(search), NULL, &input_focused);

        button(os, 10, 110, 120, 30,
               "Rechercher", NULL, &button_pressed);

        os->flush();
    }
}
