// Analog joystick as a mouse: two analog axes and one or two push buttons on the free pins.
//   X axis  GPIO 1 (ADC)   Y axis  GPIO 2 (ADC)   button (left click)  GPIO 8   second button (right click)  GPIO 9
// Off by default (floating pins would make the pointer drift); turned on in Settings > Hardware.
#pragma once
#include <stdbool.h>

#define JOY_PIN_X   1
#define JOY_PIN_Y   2
#define JOY_PIN_SW  8      // pressed = connected to GND (internal pull-up)
#define JOY_PIN_SW2 9

typedef struct {
    bool enabled;
    int speed;             // 1..10, 5 = normal
    bool inv_x, inv_y;
} joy_cfg_t;

extern joy_cfg_t joy_cfg;

void joystick_start(void);                  // at boot: starts it if the settings say so
bool joystick_apply(void);                  // after changing joy_cfg: starts or stops it; false if it could not start (see joystick_status)
bool joystick_recalibrate(void);            // centre = where the stick is now (leave it released)
const char *joystick_status(void);          // one line of text for the Settings dialog
bool joystick_running(void);
