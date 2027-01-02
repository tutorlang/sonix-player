#ifndef MUSICSTATS_H
#define MUSICSTATS_H

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

// Listening stats: time listened, plays, tracks, and the most played artists,
// albums, genres and formats, filtered by a remembered period. Read from the
// library when the page is opened; nothing runs while music plays.
extern lv_obj_t *musicstats_screen;

void musicstats_init(gui_config_t *cfg);

#endif /* MUSICSTATS_H */
