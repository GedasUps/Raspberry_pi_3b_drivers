#include <linux/module.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/gpio.h> // Reikia gpio_request/free
#include <linux/gpio/consumer.h> // Reikia gpiod_*
#include <linux/timer.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/moduleparam.h>
#include <linux/jiffies.h>
MODULE_LICENSE("GPL");
#define IO_OFFSET 512

static struct gpio_desc *led = NULL;
static struct timer_list blink_timer;
static struct kobject *my_led_kobj;

static int led_state = 0;
static int enable_state = 0;
static unsigned int blink_interval_s = 1;

static int default_enable = 1;
static int default_interval = 1;
static int led_gpio = 20 + IO_OFFSET;
module_param(default_enable, int, 0444);
module_param(default_interval, int, 0444);
module_param(led_gpio, int, 0444);

static int setup_gpio_pin(int pin_number)
{
	int ret;

	if (!gpio_is_valid(pin_number)) {
		pr_err("Invalid GPIO: %d\n", pin_number);
		return -ENODEV;
	}

	ret = gpio_request(pin_number, "my-led-driver");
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

static ssize_t enable_show(struct kobject *kobj, struct kobj_attribute *attr,
			   char *buf)
{
	return sprintf(buf, "%d\n", enable_state);
}

static ssize_t enable_store(struct kobject *kobj, struct kobj_attribute *attr,
			    const char *buf, size_t count)
{
	int res;
	res = kstrtoint(buf, 10, &enable_state);
	if (res < 0)
		return res;

	if (enable_state == 1) {
		if (blink_interval_s == 0) {
			timer_delete_sync(&blink_timer);
			if (led)
				gpiod_set_value(led, 1);
			led_state = 1;
		} else {
			mod_timer(&blink_timer,
				  jiffies + msecs_to_jiffies(blink_interval_s *
							     1000));
		}
	} else {
		timer_delete_sync(&blink_timer);
		if (led)
			gpiod_set_value(led, 0);
		led_state = 0;
	}
	return count;
}

static ssize_t interval_show(struct kobject *kobj, struct kobj_attribute *attr,
			     char *buf)
{
	return sprintf(buf, "%u\n", blink_interval_s);
}

static ssize_t interval_store(struct kobject *kobj, struct kobj_attribute *attr,
			      const char *buf, size_t count)
{
	unsigned int new_interval;
	int res;

	res = kstrtouint(buf, 10, &new_interval);
	if (res < 0)
		return res;

	blink_interval_s = new_interval;

	if (enable_state == 1) {
		if (blink_interval_s > 0) {
			mod_timer(&blink_timer,
				  jiffies + msecs_to_jiffies(blink_interval_s *
							     1000));
		} else {
			timer_delete_sync(&blink_timer);
			if (led)
				gpiod_set_value(led, 1);
			led_state = 1;
		}
	}
	return count;
}

static ssize_t gpio_show(struct kobject *kobj, struct kobj_attribute *attr,
			 char *buf)
{
	return sprintf(buf, "%d\n", led_gpio - IO_OFFSET);
}

static ssize_t gpio_store(struct kobject *kobj, struct kobj_attribute *attr,
			  const char *buf, size_t count)
{
	unsigned int input_gpio;
	int ret;
	int old_gpio = led_gpio;

	ret = kstrtouint(buf, 10, &input_gpio);
	if (ret < 0)
		return ret;

	int new_real_gpio = input_gpio + IO_OFFSET;

	if (new_real_gpio == old_gpio)
		return count;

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
		return -EINVAL;
	}

	led_gpio = new_real_gpio;
	pr_info("Switched to GPIO %d (Real: %d)\n", input_gpio, led_gpio);

	if (enable_state == 1) {
		if (blink_interval_s == 0) {
			gpiod_set_value(led, 1);
			led_state = 1;
		} else {
			mod_timer(&blink_timer,
				  jiffies + msecs_to_jiffies(blink_interval_s *
							     1000));
		}
	}

	return count;
}

static struct kobj_attribute enable_attr =
	__ATTR(enable, 0660, enable_show, enable_store);
static struct kobj_attribute interval_attr =
	__ATTR(interval, 0660, interval_show, interval_store);
static struct kobj_attribute gpio_attr =
	__ATTR(gpio, 0660, gpio_show, gpio_store);

static struct attribute *attrs[] = {
	&enable_attr.attr,
	&interval_attr.attr,
	&gpio_attr.attr,
	NULL,
};

static struct attribute_group attr_group = {
	.attrs = attrs,
};

// --- Init ---
static int __init my_init(void)
{
	int status;

	pr_info("My Blinking LED: Initializing...\n");

	status = setup_gpio_pin(led_gpio);
	if (status)
		return status;

	my_led_kobj = kobject_create_and_add("my_led", kernel_kobj);
	if (!my_led_kobj) {
		gpio_free(led_gpio);
		return -ENOMEM;
	}

	status = sysfs_create_group(my_led_kobj, &attr_group);
	if (status) {
		kobject_put(my_led_kobj);
		gpio_free(led_gpio);
		return status;
	}

	timer_setup(&blink_timer, blink_timer_callback, 0);

	enable_state = default_enable;
	blink_interval_s = default_interval;

	if (enable_state) {
		pr_info("Auto-starting blink...\n");
		mod_timer(&blink_timer,
			  jiffies + msecs_to_jiffies(blink_interval_s * 1000));
	}

	return 0;
}

static void __exit my_exit(void)
{
	timer_delete_sync(&blink_timer);
	if (led)
		gpiod_set_value(led, 0);

	if (led)
		gpio_free(led_gpio);

	kobject_put(my_led_kobj);
	pr_info("My Blinking LED: Exited.\n");
}

module_init(my_init);
module_exit(my_exit);