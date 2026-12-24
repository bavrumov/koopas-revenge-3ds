#ifndef BOTTOM_H
#define BOTTOM_H

#include <stdbool.h>
#include <stdint.h>

#include "../game/port.h"

typedef enum { BA_NONE, BA_QUIT } BottomAction;

void bottom_init(void);
/* Between movie frames: remembers presses so none is lost. */
void bottom_input_only(uint32_t down, uint32_t held);
BottomAction bottom_update(uint32_t down, uint32_t held, const GameState *gs);
bool bottom_paused(void);
/* In menus the bottom screen shows the stage: a touch there is the mouse. */
bool bottom_touch_stage(const GameState *gs, float *x, float *y);
void bottom_draw(const GameState *gs, unsigned cpu_ms, float fps);
void bottom_draw_cursor(float x, float y);
void bottom_draw_top_overlay(const GameState *gs);
/* The pause menu's "quit level" holds Esc for a few movie frames. */
bool bottom_take_esc(void);

#endif
