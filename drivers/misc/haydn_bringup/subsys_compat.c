// SPDX-License-Identifier: GPL-2.0-only
/*
 * haydn: msm-5.4 /sys/bus/msm_subsys compatibility.
 *
 * The lahaina 5.4 vendor userspace (libmdmdetect, used by RIL, netmgrd and
 * the data daemons) looks for the internal modem under
 * /sys/bus/msm_subsys/devices/subsysN/name. 6.1 runs the DSPs through
 * remoteproc and has no such bus, so the lookup fails ("Failed to open SSR
 * root dir") and mobile data never comes up. Provide the bus with one
 * device per subsystem and the read-only attributes the 5.4 userspace reads.
 */
#include <linux/device.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>

static const char * const haydn_subsys[] = { "modem", "adsp", "slpi", "cdsp" };

struct haydn_subsys_dev {
	struct device dev;
	const char *name;
};

static struct bus_type msm_subsys_bus = {
	.name = "msm_subsys",
};

static ssize_t name_show(struct device *dev, struct device_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%s\n",
			  container_of(dev, struct haydn_subsys_dev, dev)->name);
}
static DEVICE_ATTR_RO(name);

static ssize_t state_show(struct device *dev, struct device_attribute *a, char *buf)
{
	return sysfs_emit(buf, "ONLINE\n");
}
static DEVICE_ATTR_RO(state);

static ssize_t crash_count_show(struct device *dev, struct device_attribute *a, char *buf)
{
	return sysfs_emit(buf, "0\n");
}
static DEVICE_ATTR_RO(crash_count);

static ssize_t restart_level_show(struct device *dev, struct device_attribute *a, char *buf)
{
	return sysfs_emit(buf, "RELATED\n");
}
static DEVICE_ATTR_RO(restart_level);

static ssize_t firmware_name_show(struct device *dev, struct device_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%s\n",
			  container_of(dev, struct haydn_subsys_dev, dev)->name);
}
static DEVICE_ATTR_RO(firmware_name);

static struct attribute *haydn_subsys_attrs[] = {
	&dev_attr_name.attr,
	&dev_attr_state.attr,
	&dev_attr_crash_count.attr,
	&dev_attr_restart_level.attr,
	&dev_attr_firmware_name.attr,
	NULL,
};
ATTRIBUTE_GROUPS(haydn_subsys);

static void haydn_subsys_release(struct device *dev)
{
	kfree(container_of(dev, struct haydn_subsys_dev, dev));
}

/*
 * msm-5.4 sensors_ssc created /sys/kernel/boot_slpi/boot (the vendor init
 * writes 1 to it); on 6.1 the SLPI boots on probe, so the write is a no-op.
 */
static ssize_t boot_store(struct kobject *k, struct kobj_attribute *a,
			  const char *buf, size_t n)
{
	return n;
}
static ssize_t boot_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return sysfs_emit(buf, "1\n");
}
static struct kobj_attribute boot_attr = __ATTR(boot, 0664, boot_show, boot_store);

static int __init haydn_subsys_compat_init(void)
{
	struct kobject *slpi;
	int i, ret;

	slpi = kobject_create_and_add("boot_slpi", kernel_kobj);
	if (slpi && sysfs_create_file(slpi, &boot_attr.attr))
		pr_err("haydn-subsys: boot_slpi attr failed\n");

	ret = bus_register(&msm_subsys_bus);
	if (ret)
		return ret;

	for (i = 0; i < ARRAY_SIZE(haydn_subsys); i++) {
		struct haydn_subsys_dev *s = kzalloc(sizeof(*s), GFP_KERNEL);

		if (!s)
			return -ENOMEM;
		s->name = haydn_subsys[i];
		s->dev.bus = &msm_subsys_bus;
		s->dev.groups = haydn_subsys_groups;
		s->dev.release = haydn_subsys_release;
		dev_set_name(&s->dev, "subsys%d", i);
		ret = device_register(&s->dev);
		if (ret) {
			put_device(&s->dev);
			pr_err("haydn-subsys: %s: %d\n", haydn_subsys[i], ret);
		}
	}
	return 0;
}
late_initcall(haydn_subsys_compat_init);
MODULE_LICENSE("GPL");
