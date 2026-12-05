// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2020, The Linux Foundation. All rights reserved.
 * Copyright (C) 2020 XiaoMi, Inc.
 */

#include <linux/device.h>
#include <linux/err.h>
#include <linux/mutex.h>
#include <drm/mi_disp_notifier.h>

#include "mi_dsi_display.h"

int mi_get_disp_id(struct dsi_display *display)
{
	if (!strncmp(display->display_type, "primary", 7))
		return DSI_PRIMARY;
	else
		return DSI_SECONDARY;
}

/*
 * dynamic_fps node (LineageOS 6cad98602f9b, Arian). One "mi_display"
 * class shared by all DSI displays.
 */
static struct class *mi_display_class;
static int mi_display_class_users;
static DEFINE_MUTEX(mi_display_class_lock);

static ssize_t dynamic_fps_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct dsi_display *display = dev_get_drvdata(dev);
	u32 fps = 0;
	int rc;

	if (!display) {
		DSI_ERR("Invalid display\n");
		return -EINVAL;
	}

	rc = dsi_display_get_fps(display, &fps);
	if (rc)
		return scnprintf(buf, PAGE_SIZE, "%s\n", "null");

	return scnprintf(buf, PAGE_SIZE, "%u\n", fps);
}
static DEVICE_ATTR_RO(dynamic_fps);

static struct attribute *mi_display_attrs[] = {
	&dev_attr_dynamic_fps.attr,
	NULL,
};
ATTRIBUTE_GROUPS(mi_display);

void mi_dsi_display_sysfs_init(struct dsi_display *display)
{
	int disp_id = mi_get_disp_id(display);
	struct device *dev;

	if (!IS_ERR_OR_NULL(display->mi_dev))
		return;

	mutex_lock(&mi_display_class_lock);
	if (!mi_display_class) {
		mi_display_class = class_create(THIS_MODULE, "mi_display");
		if (IS_ERR(mi_display_class)) {
			DSI_ERR("mi_display class_create failed, rc=%ld\n",
				PTR_ERR(mi_display_class));
			mi_display_class = NULL;
			mutex_unlock(&mi_display_class_lock);
			return;
		}
	}
	mi_display_class_users++;
	mutex_unlock(&mi_display_class_lock);

	dev = device_create_with_groups(mi_display_class, &display->pdev->dev,
			0, display, mi_display_groups, "disp-DSI-%d", disp_id);
	if (IS_ERR(dev)) {
		DSI_ERR("device_create_with_groups failed for disp-DSI-%d, rc=%ld\n",
			disp_id, PTR_ERR(dev));
		dev = NULL;
	}
	display->mi_dev = dev;
}

void mi_dsi_display_sysfs_deinit(struct dsi_display *display)
{
	if (display->mi_dev) {
		device_unregister(display->mi_dev);
		display->mi_dev = NULL;
	} else {
		return;
	}

	mutex_lock(&mi_display_class_lock);
	if (mi_display_class && !--mi_display_class_users) {
		class_destroy(mi_display_class);
		mi_display_class = NULL;
	}
	mutex_unlock(&mi_display_class_lock);
}

/* LineageOS f0cadc6680e9 (Arian): notify on fps change events */
void mi_dsi_display_notify_fps(struct dsi_display *display, int fps)
{
	struct mi_disp_notifier notify_data;

	notify_data.data = &fps;
	notify_data.disp_id = mi_get_disp_id(display);
	mi_disp_notifier_call_chain(MI_DISP_FPS_CHANGE_EVENT, &notify_data);

	if (display->mi_dev)
		sysfs_notify(&display->mi_dev->kobj, NULL, "dynamic_fps");
}
