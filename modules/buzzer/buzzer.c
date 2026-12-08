#include <linux/atomic.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/uaccess.h>
#include <linux/version.h>
#include <asm/io.h>
#include <linux/ioctl.h>

#define BUZZER_MAGIC        0xBE
#define BUZZER_ON           _IO(BUZZER_MAGIC, 0)   /* 계속 울림 */
#define BUZZER_OFF          _IO(BUZZER_MAGIC, 1)   /* 끔 */
#define BUZZER_BEEP         _IO(BUZZER_MAGIC, 2)   /* arg ms 동안 한 번 울림 (1~2000) */
#define BUZZER_PLAY         _IO(BUZZER_MAGIC, 3)   /* arg = 아래 패턴 번호 */
#define BUZZER_BEEP_MAX_MS  2000
#define BUZZER_PAT_SHORT    0   
#define BUZZER_PAT_CORRECT  1   
#define BUZZER_PAT_WRONG    2   
#define BUZZER_PAT_OPEN     3   
#define DEVICE_NAME     "buzzer"

#define GPIO_BASE_ADDR  0xFE200000 
#define GPFSEL0_OFFSET  0x00            /* GPIO 0~9 기능 선택   */
#define GPSET0_OFFSET   0x1C            /* GPIO 0~31 켜기       */
#define GPCLR0_OFFSET   0x28            /* GPIO 0~31 끄기       */

#define BUZZER_PIN      4               /* GPIO4: 4
#define FSEL_SHIFT      ((BUZZER_PIN % 10) * 3)

static int major;
static struct class *cls;
static atomic_t already_open = ATOMIC_INIT(0);   /* 0 = 비어 있음, 1 = 사용 중 */

static volatile uint32_t *gpfsel0;
static volatile uint32_t *gpset0;
static volatile uint32_t *gpclr0;

static const unsigned int pat_short[]   = { 100, 0 };
static const unsigned int pat_correct[] = { 100, 80, 100, 0 };
static const unsigned int pat_wrong[]   = { 600, 0 };
static const unsigned int pat_open[]    = { 100, 70, 100, 70, 100, 70, 400, 200,
                                            100, 70, 600, 0 };

static inline void buzzer_set(int on)
{
	if (on)
		*gpset0 = (1 << BUZZER_PIN);
	else
		*gpclr0 = (1 << BUZZER_PIN);
}

static void buzzer_play(const unsigned int *p)
{
	int on = 1;

	for (; *p != 0; p++, on = !on) {
		buzzer_set(on);
		msleep(*p);
	}
	buzzer_set(0);             
}

static int buzzer_open(struct inode *inode, struct file *filp)
{
	if (atomic_cmpxchg(&already_open, 0, 1))
		return -EBUSY;  

	if (!try_module_get(THIS_MODULE)) {
		atomic_set(&already_open, 0);
		return -ENODEV;
	}
	return 0;
}

static int buzzer_release(struct inode *inode, struct file *filp)
{
	buzzer_set(0);            
	atomic_set(&already_open, 0);
	module_put(THIS_MODULE);
	return 0;
}

static ssize_t buzzer_write(struct file *filp, const char __user *buff,
			    size_t len, loff_t *off)
{
	uint8_t val;

	if (len == 0)
		return 0;
	if (get_user(val, buff) != 0)
		return -EFAULT;

	buzzer_set(!(val == 0 || val == '0'));
	return len;
}

static long buzzer_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	if (_IOC_TYPE(cmd) != BUZZER_MAGIC)
		return -ENOTTY;   

	switch (cmd) {
	case BUZZER_ON:
		buzzer_set(1);
		break;
	case BUZZER_OFF:
		buzzer_set(0);
		break;
	case BUZZER_BEEP:
		if (arg == 0 || arg > BUZZER_BEEP_MAX_MS)
			return -EINVAL;
		buzzer_set(1);
		msleep(arg);
		buzzer_set(0);
		break;
	case BUZZER_PLAY:
		switch (arg) {
		case BUZZER_PAT_SHORT:   buzzer_play(pat_short);   break;
		case BUZZER_PAT_CORRECT: buzzer_play(pat_correct); break;
		case BUZZER_PAT_WRONG:   buzzer_play(pat_wrong);   break;
		case BUZZER_PAT_OPEN:    buzzer_play(pat_open);    break;
		default:                 return -EINVAL;
		}
		break;
	default:
		return -ENOTTY;
	}
	return 0;
}

static const struct file_operations buzzer_fops = {
	.owner          = THIS_MODULE,
	.open           = buzzer_open,
	.release        = buzzer_release,
	.write          = buzzer_write,
	.unlocked_ioctl = buzzer_ioctl,
};

static void buzzer_unmap(void)
{
	if (gpfsel0) iounmap(gpfsel0);
	if (gpset0)  iounmap(gpset0);
	if (gpclr0)  iounmap(gpclr0);
	gpfsel0 = gpset0 = gpclr0 = NULL;
}

static int __init buzzer_init(void)
{
	struct device *dev;

	gpfsel0 = (uint32_t *)ioremap(GPIO_BASE_ADDR + GPFSEL0_OFFSET, 4);
	gpset0  = (uint32_t *)ioremap(GPIO_BASE_ADDR + GPSET0_OFFSET, 4);
	gpclr0  = (uint32_t *)ioremap(GPIO_BASE_ADDR + GPCLR0_OFFSET, 4);
	if (!gpfsel0 || !gpset0 || !gpclr0) {
		pr_alert("buzzer: ioremap failed\n");
		buzzer_unmap();
		return -ENOMEM;
	}

	*gpfsel0 = (*gpfsel0 & ~(0x7 << FSEL_SHIFT)) | (0x1 << FSEL_SHIFT);
	buzzer_set(0);

	major = register_chrdev(0, DEVICE_NAME, &buzzer_fops);
	if (major < 0) {
		pr_alert("buzzer: register_chrdev failed with %d\n", major);
		buzzer_unmap();
		return major;
	}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
	cls = class_create(DEVICE_NAME);
#else
	cls = class_create(THIS_MODULE, DEVICE_NAME);
#endif
	if (IS_ERR(cls)) {
		unregister_chrdev(major, DEVICE_NAME);
		buzzer_unmap();
		return PTR_ERR(cls);
	}

	dev = device_create(cls, NULL, MKDEV(major, 0), NULL, DEVICE_NAME);
	if (IS_ERR(dev)) {
		class_destroy(cls);
		unregister_chrdev(major, DEVICE_NAME);
		buzzer_unmap();
		return PTR_ERR(dev);
	}

	pr_info("buzzer: major %d, /dev/%s, GPIO%d\n", major, DEVICE_NAME, BUZZER_PIN);
	return 0;
}

static void __exit buzzer_exit(void)
{
	device_destroy(cls, MKDEV(major, 0));
	class_destroy(cls);
	unregister_chrdev(major, DEVICE_NAME);

	buzzer_set(0);   
	buzzer_unmap();
	pr_info("buzzer: removed\n");
}

module_init(buzzer_init);
module_exit(buzzer_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Active buzzer driver (GPIO4 via 4N35) for the math puzzle safe");
