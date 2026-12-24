/* port.h: what the 3DS port adds around the movie — the top screen's view,
 * game state for the bottom screen, saves, and menu navigation. Shared by the
 * 3DS build and the Mac host build. */
#ifndef PORT_H
#define PORT_H

#include <stdio.h>

#include "../runtime/flash.h"

#define TOP_W 400
#define TOP_H 240
#define VIEW_SCALE 0.6f

typedef struct {
    FlMatrix view;          /* stage -> top screen pixels */
    bool widescreen;        /* in a level: show the level beyond the stage's sides */
    float clip_x0, clip_y0, clip_x1, clip_y1;   /* otherwise: the stage on screen */
} PortView;

typedef enum {
    SCENE_BOOT, SCENE_TITLE, SCENE_FILES, SCENE_MAP, SCENE_LEVEL, SCENE_CLEAR,
    SCENE_GAMEOVER, SCENE_STORY, SCENE_CREDITS, SCENE_OTHER
} Scene;

typedef struct {
    Scene scene;
    int root_frame;
    const char *label;      /* nearest root label at or before the frame */
    int lives, coins, babies;
    const char *shell;      /* "unshelled", "green", "red", "blue" */
    int levels;             /* progress */
    const char *level_name;
    float progress;         /* 0..1 through the level, -1 unknown */
    bool music;
    int nbuttons;           /* the movie's buttons on screen (in a level: a dialog is up) */
} GameState;

void port_init(void);
void port_top_view(PortView *pv);
void port_set_top_filter(bool on);
void port_state(GameState *gs);
void port_debug_dump(FILE *f);
/* The movie's buttons on the stage (centres, stage px); returns how many. */
int port_buttons(float *xy, int max);
/* Moves (x, y) to the nearest button in a direction: 0 left, 1 right, 2 up, 3 down. */
void port_snap(int dir, float *x, float *y);

#endif
