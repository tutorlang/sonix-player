#ifndef BIT24PAGE_H
#define BIT24PAGE_H

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

// 24bit.net: search the site's catalogue, pick a quality and download the
// track to the card (Music/24bit). The screen is the Streaming grid tile.
extern lv_obj_t *bit24_screen;

void bit24page_init(gui_config_t *cfg);

#endif /* BIT24PAGE_H */
