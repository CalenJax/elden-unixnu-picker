/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ELDEN_UI_H
#define ELDEN_UI_H

#include "lvgl.h"
#include "cJSON.h"

int ui_init(lv_display_t *disp, const char *font_path, int english);
void ui_show(cJSON *msg);
void ui_send(cJSON *msg);
int ui_locate(const char *label, lv_point_t *pt);
void ui_flip_180(void);

#endif
