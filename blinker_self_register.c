#include <linux/module.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/uaccess.h>
#include <linux/gpio/consumer.h>
#include <linux/device.h>
#include <linux/mutex.h>
#include <linux/timer.h>
#include <linux/jiffies.h>
#include <linux/platform_device.h>
#include <linux/mod_devicetable.h>
#include <linux/of.h>
#include <linux/slab.h>

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Studentas");

#define DEV_COUNT 2

struct led_data_t {
	struct timer_list blink_timer;
	struct gpio_desc *desc;
	bool enable;
	unsigned int interval;
	int state;
	struct mutex lock;
};

static struct led_data_t led_devices[DEV_COUNT];

static dev_t my_dev_id;
static struct cdev my_cdev;
static struct class *my_class;

static char *dev_names[] = { "my_led_green", "my_led_yellow" };

static void blink_timer_callback(struct timer_list *t)
{
	struct led_data_t *led_dat = container_of(t, struct led_data_t, blink_timer); // patikrint dar kart

	led_dat->state = !led_dat->state;
	if (led_dat->desc)
		gpiod_set_value(led_dat->desc, led_dat->state);

	if (led_dat->enable && led_dat->interval > 0) {
		mod_timer(&led_dat->blink_timer, jiffies + msecs_to_jiffies(led_dat->interval));
	}
}

static int led_driver_open(struct inode *inode, struct file *file)
{
	int minor = iminor(inode);
	if (minor >= DEV_COUNT)
		return -ENODEV;

	file->private_data = &led_devices[minor];
	return 0;
}

static ssize_t led_drive_write(struct file *file, const char __user *buf, size_t count, loff_t *ppos)
{
	struct led_data_t *led_dat = (struct led_data_t *)file->private_data;

	char kbuf[16];
	int new_enable		  = 0;
	unsigned int new_interval = 0;
	int items_parsed;

	if (count > 15)
		count = 15;
	if (copy_from_user(kbuf, buf, count))
		return -EFAULT;
	kbuf[count] = '\0';

	items_parsed = sscanf(kbuf, "%d;%u", &new_enable, &new_interval);
	if (items_parsed < 1)
		return -EINVAL;

	if (new_enable != 0 && new_enable != 1) {
		pr_err("Invalid enable value: %d. Must be 0 or 1.\n", new_enable);
		return -EINVAL;
	}

	mutex_lock(&led_dat->lock);

	if (items_parsed == 2) {
		if (new_interval >= 100 && new_interval <= 10000) {
			led_dat->interval = new_interval;
		}
	}

	led_dat->enable = new_enable;

	if (led_dat->enable == 0) {
		timer_delete_sync(&led_dat->blink_timer);
		if (led_dat->desc)
			gpiod_set_value(led_dat->desc, 0);
		led_dat->state = 0;

		mutex_unlock(&led_dat->lock);
		return count;
	}
	if (led_dat->interval > 0) {
		mod_timer(&led_dat->blink_timer, jiffies + msecs_to_jiffies(led_dat->interval));
	} else {
		timer_delete_sync(&led_dat->blink_timer);
		if (led_dat->desc)
			gpiod_set_value(led_dat->desc, 1);
		led_dat->state = 1;
	}
	return count;
}
static ssize_t led_drive_read(struct file *file, char __user *buf, size_t count, loff_t *ppos)
{
	struct led_data_t *led_dat = (struct led_data_t *)file->private_data;
	char kbuf[32];
	int len;

	if (*ppos > 0)
		return 0;

	mutex_lock(&led_dat->lock);
	len = snprintf(kbuf, sizeof(kbuf), "%d;%u\n", led_dat->enable, led_dat->interval);
	mutex_unlock(&led_dat->lock);

	if (count < len)
		return -EINVAL;
	if (copy_to_user(buf, kbuf, len))
		return -EFAULT;

	*ppos += len;
	return len;
}

static struct file_operations fops = {
	.owner = THIS_MODULE,
	.write = led_drive_write,
	.read  = led_drive_read,
	.open  = led_driver_open,
};

static int led_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	int ret, i;

	dev_info(dev, "Probing Dual LED Driver...\n");

	for (i = 0; i < DEV_COUNT; i++) {
		struct led_data_t *led = &led_devices[i];

		mutex_init(&led->lock);
		led->enable   = 0;
		led->interval = 1000;
		led->state    = 0;

		timer_setup(&led->blink_timer, blink_timer_callback, 0);

		char name[10];
		sprintf(name, "blink%d", i + 1);
		led->desc = devm_gpiod_get(dev, name, GPIOD_OUT_LOW);
		if (IS_ERR(led->desc)) {
			if (PTR_ERR(led->desc) == -EPROBE_DEFER)
				dev_warn(dev, "GPIO not ready for %s, deferring probe\n", name);

			dev_warn(dev, "Failed to get GPIO for %s\n", name);
			led->desc = NULL;
		}
	}
	ret = alloc_chrdev_region(&my_dev_id, 0, DEV_COUNT, "my-custom-blinker");
	if (ret < 0)
		return ret;
	cdev_init(&my_cdev, &fops);
	ret = cdev_add(&my_cdev, my_dev_id, DEV_COUNT);
	if (ret < 0) {
		unregister_chrdev_region(my_dev_id, DEV_COUNT);
		return ret;
	}
	my_class = class_create("my_led_class");
	if (IS_ERR(my_class)) {
		cdev_del(&my_cdev);
		unregister_chrdev_region(my_dev_id, DEV_COUNT);
		return PTR_ERR(my_class);
	}
	for (i = 0; i < DEV_COUNT; i++) {
		device_create(my_class, NULL, MKDEV(MAJOR(my_dev_id), i), NULL, dev_names[i]);
	}
	if (led_devices[0].desc) {
		led_devices[0].enable = 1;
		mod_timer(&led_devices[0].blink_timer, jiffies + msecs_to_jiffies(1000));
	}
	if (led_devices[1].desc) {
		led_devices[1].enable	= 1000;
		led_devices[1].interval = 1000;
		mod_timer(&led_devices[1].blink_timer, jiffies + msecs_to_jiffies(1000));
	}
	return 0;
}

static void led_remove(struct platform_device *pdev)
{
	int i;
	for (i = 0; i < DEV_COUNT; i++) {
		timer_delete_sync(&led_devices[i].blink_timer);
		if (led_devices[i].desc)
			gpiod_set_value(led_devices[i].desc, 0);
	}
	for (i = 0; i < DEV_COUNT; i++)
		device_destroy(my_class, MKDEV(MAJOR(my_dev_id), i));

	class_destroy(my_class);
	cdev_del(&my_cdev);
	unregister_chrdev_region(my_dev_id, DEV_COUNT);

	dev_info(&pdev->dev, "Driver removed.\n");
}

static const struct of_device_id my_of_ids[] = { { .compatible = "my-custom-blinker" }, {} };
MODULE_DEVICE_TABLE(of, my_of_ids);

static struct platform_driver my_platform_driver = {
    .probe = led_probe,
    .remove = led_remove,  
    .driver = {
        .name = "my_led_platform_driver",
        .of_match_table = my_of_ids,
    },
};

module_platform_driver(my_platform_driver);