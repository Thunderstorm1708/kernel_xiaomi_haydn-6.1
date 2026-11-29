/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (c) 2020, The Linux Foundation. All rights reserved.
 * Copyright (C) 2020 XiaoMi, Inc.
 */

#ifndef _MI_DSI_DISPLAY_H_
#define _MI_DSI_DISPLAY_H_

#include "dsi_display.h"

int mi_get_disp_id(struct dsi_display *display);

/* /sys/class/mi_display/disp-DSI-<id>/dynamic_fps */
void mi_dsi_display_sysfs_init(struct dsi_display *display);
void mi_dsi_display_sysfs_deinit(struct dsi_display *display);
void mi_dsi_display_notify_fps(struct dsi_display *display, int fps);

#endif /*_MI_DSI_DISPLAY_H_*/
