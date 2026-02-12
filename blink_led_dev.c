#include <linux/module.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/uaccess.h>
#include <linux/gpio/consumer.h>
#include <linux/device.h>
#include <linux/gpio.h>
#include <linux/mutex.h>

MODULE_LICENSE("GPL");
#define IO_OFFSET 512
#define DEV_COUNT 3

static struct timer_list blink_timer;

static dev_t my_dev_id;
static struct cdev my_cdev;
static struct class *my_class;
static struct gpio_desc *led;
static int led_state = 0;
static int enable_state = 0;
static unsigned int blink_interval_s = 1;
static DEFINE_MUTEX(mutex);
static int led_gpio = 20 + IO_OFFSET;
static char *dev_names[] = { "my_led_enable", "my_led_interval",
			     "my_led_gpio" };

static int setup_gpio_pin(int pin_number)
{
	int ret;

	if (!gpio_is_valid(pin_number)) {
		pr_err("Invalid GPIO: %d\n", pin_number);
		return -ENODEV;
	}

	ret = gpio_request(pin_number, "my-cdev-led");
	if (ret) {
		pr_err("Failed to request GPIO %d (Error %d)\n", pin_number,
		       ret);
		return ret;
	}

	led = gpio_to_desc(pin_number);
	if (!led) {
		pr_err("Failed to get descriptor for GPIO %d\n", pin_number);
		gpio_free(pin_number);
		return -ENODEV;
	}

	ret = gpiod_direction_output(led, 0);
	if (ret) {
		pr_err("Failed to set direction for GPIO %d\n", pin_number);
		gpio_free(pin_number);
		led = NULL;
		return ret;
	}

	return 0;
}
static void blink_timer_callback(struct timer_list *t)
{
	led_state = !led_state;
	if (led)
		gpiod_set_value(led, led_state);

	mod_timer(&blink_timer,
		  jiffies + msecs_to_jiffies(blink_interval_s * 1000));
}

static ssize_t my_write(struct file *file, const char __user *buf, size_t count,
			loff_t *ppos)
{
	pr_info("whats inside %d", count);
	int minor = iminor(file_inode(file));
	int val;
	char kbuf[16];

	if (count > 15)
		count = 15;
	if (copy_from_user(kbuf, buf, count))
		return -EFAULT;
	kbuf[count] = '\0';

	switch (minor) {
	case 0:
		if (sscanf(kbuf, "%d", &val) != 1)
			return -EINVAL;

		enable_state = val;
		mutex_lock(&mutex);
		if (enable_state == 1) {
			if (blink_interval_s == 0) {
				timer_delete_sync(&blink_timer);
				if (led)
					gpiod_set_value(led, 1);
				led_state = 1;
			} else {
				mod_timer(&blink_timer,
					  jiffies + msecs_to_jiffies(
							    blink_interval_s *
							    1000));
			}
		} else {
			timer_delete_sync(&blink_timer);
			if (led)
				gpiod_set_value(led, 0);
			led_state = 0;
		}
		mutex_unlock(&mutex);
		pr_info("Write to ENABLE: %d\n", val);
		break;

	case 1:
		unsigned int new_interval;
		if (sscanf(kbuf, "%u", &new_interval) != 1)
			return -EINVAL;

		mutex_lock(&mutex);
		blink_interval_s = new_interval;

		if (enable_state == 1) {
			if (blink_interval_s > 0) {
				mod_timer(&blink_timer,
					  jiffies + msecs_to_jiffies(
							    blink_interval_s *
							    1000));
			} else {
				timer_delete_sync(&blink_timer);
				if (led)
					gpiod_set_value(led, 1);
				led_state = 1;
			}
		}
		mutex_unlock(&mutex);
		pr_info("Write to INTERVAL: %u\n", new_interval);
		break;

	case 2:
		unsigned int input_gpio;
		int ret;
		int old_gpio = led_gpio;

		if (sscanf(kbuf, "%u", &input_gpio) != 1)
			return -EINVAL;

		int new_real_gpio = input_gpio + IO_OFFSET;

		if (new_real_gpio == old_gpio)
			return count;

		mutex_lock(&mutex);
		timer_delete_sync(&blink_timer);
		if (led)
			gpiod_set_value(led, 0);

		gpio_free(old_gpio);
		led = NULL;

		ret = setup_gpio_pin(new_real_gpio);
		if (ret) {
			pr_err("Failed to switch to GPIO %d. Module disabled.\n",
			       new_real_gpio);
			enable_state = 0;
			mutex_unlock(&mutex);
			return -EINVAL;
		}

		led_gpio = new_real_gpio;
		pr_info("Switched to GPIO %d (Real: %d)\n", input_gpio,
			led_gpio);

		if (enable_state == 1) {
			if (blink_interval_s == 0) {
				gpiod_set_value(led, 1);
				led_state = 1;
			} else {
				mod_timer(&blink_timer,
					  jiffies + msecs_to_jiffies(
							    blink_interval_s *
							    1000));
			}
		}
		mutex_unlock(&mutex);
		pr_info("Write to GPIO: %d\n", input_gpio);
		break;
	}

	return count;
}

static int my_open(struct inode *inode, struct file *file)
{
	pr_info("open Function\n");

	return 0;
}
static int my_close(struct inode *inode, struct file *file)
{
	pr_info("Close Function\n");
	return 0;
}
static ssize_t my_read(struct file *file, char __user *buf, size_t count,
		       loff_t *ppos)
{
	int minor = iminor(file_inode(file));
	char kbuf[16];
	int len;
	int value_to_print = 0;

	if (*ppos > 0) {
		return 0;
	}

	switch (minor) {
	case 0:
		value_to_print = enable_state;
		break;
	case 1:
		value_to_print = blink_interval_s;
		break;
	case 2:
		value_to_print = led_gpio - IO_OFFSET;
		break;
	default:
		return -EINVAL;
	}

	len = snprintf(kbuf, sizeof(kbuf), "%d\n", value_to_print);

	if (count < len) {
		return -EINVAL;
	}

	if (copy_to_user(buf, kbuf, len)) {
		return -EFAULT;
	}

	*ppos += len;

	return len;
}

static struct file_operations fops = { .write = my_write,
				       .open = my_open,
				       .read = my_read,
				       .release = my_close };

static int __init my_init(void)
{
	int ret;

	ret = setup_gpio_pin(led_gpio);
	if (ret)
		return ret;

	ret = alloc_chrdev_region(&my_dev_id, 0, DEV_COUNT, "my_led_driver");
	if (ret < 0) {
		gpio_free(led_gpio);
		return ret;
	}

	cdev_init(&my_cdev, &fops);

	ret = cdev_add(&my_cdev, my_dev_id, DEV_COUNT);
	if (ret < 0) {
		unregister_chrdev_region(my_dev_id, DEV_COUNT);
		gpio_free(led_gpio);
		return ret;
	}

	my_class = class_create("my_led_class");
	if (IS_ERR(my_class)) {
		cdev_del(&my_cdev);
		unregister_chrdev_region(my_dev_id, DEV_COUNT);
		gpio_free(led_gpio);
		return PTR_ERR(my_class);
	}

	for (int i = 0; i < DEV_COUNT; i++) {
		device_create(my_class, NULL, MKDEV(MAJOR(my_dev_id), i), NULL,
			      dev_names[i]);
		pr_info("Device registered: /dev/%s\n", dev_names[i]);
	}

	timer_setup(&blink_timer, blink_timer_callback, 0);

	enable_state = 1;
	blink_interval_s = 1;

	if (enable_state) {
		mod_timer(&blink_timer,
			  jiffies + msecs_to_jiffies(blink_interval_s * 1000));
	} else {
		gpiod_set_value(led, 0);
	}

	pr_info("Device registered: /dev/my_led_*\n");
	return 0;
}

static void __exit my_exit(void)
{
	int i;

	timer_delete_sync(&blink_timer);
	if (led)
		gpiod_set_value(led, 0);
	if (led)
		gpio_free(led_gpio);

	for (i = 0; i < DEV_COUNT; i++) {
		device_destroy(my_class, MKDEV(MAJOR(my_dev_id), i));
	}

	class_destroy(my_class);
	cdev_del(&my_cdev);

	unregister_chrdev_region(my_dev_id, DEV_COUNT);
	pr_info("Device unregistered.\n");
}

module_init(my_init);
module_exit(my_exit);