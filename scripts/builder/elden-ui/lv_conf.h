/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* LVGL 9.6 configuration tuned for Lenovo Legion Y700 Gen 4 (TB322FC, 1904x3040 -> 3040x1904). */
#ifndef LV_CONF_H
#define LV_CONF_H

#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_XRGB8888
#define LV_USE_STDLIB_MALLOC LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB
#define LV_USE_OS LV_OS_PTHREAD
#define LV_DRAW_SW_DRAW_UNIT_CNT 4
#define LV_DRAW_THREAD_STACK_SIZE (128 * 1024)
#define LV_DEF_REFR_PERIOD 16
#define LV_USE_LOG 0
#define LV_USE_ASSERT_NULL 1
#define LV_USE_ASSERT_MALLOC 1

/* Generous cache so every rendered CJK/Latin glyph stays hot in RAM across screens. */
#define LV_CACHE_DEF_SIZE (16 * 1024 * 1024)
#define LV_IMAGE_HEADER_CACHE_DEF_CNT 64

/* Real FreeType 2 engine for razor-sharp hinted CFF/OTF & TTF CJK rendering. */
#define LV_FONT_MONTSERRAT_14 1
#define LV_USE_FREETYPE 1
#define LV_FREETYPE_USE_LVGL_PORT 0
#define LV_FREETYPE_CACHE_FT_GLYPH_CNT 2048

#define LV_USE_THEME_DEFAULT 0
#define LV_USE_THEME_SIMPLE 0

#ifdef ERHAI_UI_DEVICE
#define LV_USE_LINUX_FBDEV 1
/* Large 960-line partial buffer (renders 1904x3040 in 2-3 fast sweeps; tiny dirty rects stay sub-ms) with zero vsync stall. */
#define LV_LINUX_FBDEV_RENDER_MODE LV_DISPLAY_RENDER_MODE_PARTIAL
#define LV_LINUX_FBDEV_BUFFER_COUNT 2
#define LV_LINUX_FBDEV_BUFFER_SIZE 960
#define LV_LINUX_FBDEV_VSYNC 0
#define LV_USE_EVDEV 1
#endif

#endif
