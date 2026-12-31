#ifndef NETEASEPAGE_H
#define NETEASEPAGE_H

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

// NetEase Cloud Music: search, QR sign-in and play-from-search. The main page
// is the Streaming grid tile; the list and login pages are internal.
extern lv_obj_t *netease_screen;

void neteasepage_init(gui_config_t *cfg);

#endif /* NETEASEPAGE_H */
