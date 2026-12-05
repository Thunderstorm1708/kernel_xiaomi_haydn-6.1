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
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>

/*
 * Same sysfs paths as msm-5.4 lahaina: the vendor SELinux policy labels
 * /sys/devices/platform/soc/<pil node>/subsysN/name vendor_sysfs_ssr only for
 * those exact paths (netmgrd, port-bridge, per_mgr and gnss were denied
 * reading the name under /sys/devices/subsysN, so mobile data stayed down).
 * Indices picked from the ones the policy lists for each node.
 */
static const struct {
	const char *name;
	const char *parent;
	int index;
} haydn_subsys[] = {
	{ "modem", "4080000.qcom,mss", 3 },
	{ "adsp", "17300000.qcom,lpass", 0 },
	{ "slpi", "5c00000.qcom,ssc", 4 },
	{ "cdsp", "98900000.qcom,turing", 1 },
};

/*
 * msm-5.4 /dev/subsys_<name>: the peripheral manager (pm-service) only
 * lists a peripheral whose node it can open ("PerMgrSrv: No such
 * peripheral modem" -> QCRIL and the data stack never register for the
 * modem). open() was a power-up vote (subsystem_get), release() the drop;
 * remoteproc keeps the DSPs up on 6.1, so both are no-ops here.
 */
static int haydn_subsys_open(struct inode *inode, struct file *file)
{
	return 0;
}

static int haydn_subsys_release_fd(struct inode *inode, struct file *file)
{
	return 0;
}

static const struct file_operations haydn_subsys_fops = {
	.owner = THIS_MODULE,
	.open = haydn_subsys_open,
	.release = haydn_subsys_release_fd,
	.llseek = noop_llseek,
};

static struct miscdevice haydn_subsys_misc[4];

static void haydn_parent_release(struct device *dev)
{
	kfree(dev);
}

static struct device *haydn_soc_dev(void)
{
	struct device_node *np = of_find_node_by_path("/soc");
	struct platform_device *pdev;

	if (!np)
		return NULL;
	pdev = of_find_device_by_node(np);
	of_node_put(np);
	return pdev ? &pdev->dev : NULL;
}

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
/* vendor init writes "related"; remoteproc recovery is configured elsewhere */
static ssize_t restart_level_store(struct device *dev, struct device_attribute *a,
				   const char *buf, size_t n)
{
	return n;
}
static DEVICE_ATTR_RW(restart_level);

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
	struct device *soc;
	int i, ret;

	slpi = kobject_create_and_add("boot_slpi", kernel_kobj);
	if (slpi && sysfs_create_file(slpi, &boot_attr.attr))
		pr_err("haydn-subsys: boot_slpi attr failed\n");

	ret = bus_register(&msm_subsys_bus);
	if (ret)
		return ret;

	soc = haydn_soc_dev();
	if (!soc)
		pr_err("haydn-subsys: no /soc device, using /sys/devices\n");

	for (i = 0; i < ARRAY_SIZE(haydn_subsys); i++) {
		struct haydn_subsys_dev *s;
		struct device *parent = NULL;

		if (soc) {
			parent = kzalloc(sizeof(*parent), GFP_KERNEL);
			if (!parent)
				return -ENOMEM;
			parent->parent = soc;
			parent->release = haydn_parent_release;
			dev_set_name(parent, "%s", haydn_subsys[i].parent);
			ret = device_register(parent);
			if (ret) {
				put_device(parent);
				parent = NULL;
				pr_err("haydn-subsys: %s parent: %d\n",
				       haydn_subsys[i].parent, ret);
			}
		}

		s = kzalloc(sizeof(*s), GFP_KERNEL);
		if (!s)
			return -ENOMEM;
		s->name = haydn_subsys[i].name;
		s->dev.bus = &msm_subsys_bus;
		s->dev.parent = parent;
		s->dev.groups = haydn_subsys_groups;
		s->dev.release = haydn_subsys_release;
		dev_set_name(&s->dev, "subsys%d", haydn_subsys[i].index);
		ret = device_register(&s->dev);
		if (ret) {
			put_device(&s->dev);
			pr_err("haydn-subsys: %s: %d\n", haydn_subsys[i].name, ret);
		}

		haydn_subsys_misc[i].minor = MISC_DYNAMIC_MINOR;
		haydn_subsys_misc[i].name = kasprintf(GFP_KERNEL, "subsys_%s",
						      haydn_subsys[i].name);
		haydn_subsys_misc[i].fops = &haydn_subsys_fops;
		if (haydn_subsys_misc[i].name &&
		    misc_register(&haydn_subsys_misc[i]))
			pr_err("haydn-subsys: /dev/%s failed\n",
			       haydn_subsys_misc[i].name);
	}
	return 0;
}
late_initcall(haydn_subsys_compat_init);
MODULE_LICENSE("GPL");
