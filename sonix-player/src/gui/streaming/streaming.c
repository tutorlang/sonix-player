#include "streaming.h"

#include "lvgl/lvgl.h"

#include "src/gui/shell/gridpage.h"
#include "src/gui/shell/icons.h"
#include "src/gui/streaming/podcastpage.h"
#include "src/gui/streaming/radiopage.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/streaming/bit24page.h"
#include "src/gui/streaming/neteasepage.h"

lv_obj_t *streaming_screen;

void streaming_init(gui_config_t *cfg) {
	neteasepage_init(cfg);
	bit24page_init(cfg);
	podcastpage_init(cfg);

	const grid_entry_t entries[] = {
		{"网易云音乐", &icon_menu_streaming, &netease_screen, NULL},
		{"24bit", &icon_menu_streaming, &bit24_screen, NULL},
		{"radio", &icon_menu_radio, &radiopage_screen, NULL},
		{"podcasts", &icon_menu_podcast, &podcast_screen, NULL},
	};

	// Two columns and three rows of tile, exactly like Music and Wireless, so a
	// tile here is the same size as a tile there.
	gridpage_build(streaming_screen, cfg, entries, (int)(sizeof(entries) / sizeof(entries[0])), 2, 3, true);

	settingsrow_title(streaming_screen, cfg, "streaming");
}
