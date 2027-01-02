/*
 * The NetEase Cloud Music tiles' artwork: the fork's own pictures for the nine
 * tiles of the NetEase home page and the NetEase tile on the Streaming page.
 * 128 x 128 ARGB8888 with their own colours, like the menu artwork in icons.c,
 * so gridpage() draws them untouched by the theme.
 */

#ifndef NETEASEICONS_H
#define NETEASEICONS_H

#include "lvgl/lvgl.h"

extern const lv_image_dsc_t ne_tile_daily;
extern const lv_image_dsc_t ne_tile_charts;
extern const lv_image_dsc_t ne_tile_liked;
extern const lv_image_dsc_t ne_tile_playlists;
extern const lv_image_dsc_t ne_tile_search;
extern const lv_image_dsc_t ne_tile_cloud;
extern const lv_image_dsc_t ne_tile_quality;
extern const lv_image_dsc_t ne_tile_cache;
extern const lv_image_dsc_t ne_tile_account;
extern const lv_image_dsc_t ne_tile_netease;

#endif /* NETEASEICONS_H */
