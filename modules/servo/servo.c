#include <linux/atomic.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/hrtimer.h>
#include <linux/init.h>
#include <linux/ioctl.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/uaccess.h>
#include <linux/version.h>
#include <asm/io.h>

#define SERVO_MAGIC      0xBF                   /* 부저 0xBE 다음 번호 */
#define SERVO_LOCK       _IO(SERVO_MAGIC, 0)    /* 잠김 각도로 이동 */
#define SERVO_OPEN       _IO(SERVO_MAGIC, 1)    /* 열림 각도로 이동 */
#define SERVO_SET_ANGLE  _IO(SERVO_MAGIC, 2)    /* arg 각도(0~180)로 이동 */
#define SERVO_ANGLE_MAX  180

#define DEVICE_NAME     "servo"

#define GPIO_BASE_ADDR  0xFE200000 
#define GPFSEL1_OFFSET  0x04            /* GPIO 10~19 기능 선택 */
#define GPSET0_OFFSET   0x1C
#define GPCLR0_OFFSET   0x28

#define SERVO_PIN       12   
#define FSEL_SHIFT      ((SERVO_PIN % 10) * 3)

#define PERIOD_US       20000           /* 20ms 주기 = 50Hz */

/* ── 모듈 인자: insmod 할 때 바꿀 수 있는 값 ── */
static int lock_angle = 0;
module_param(lock_angle, int, 0444);
MODULE_PARM_DESC(lock_angle, "빗장이 잠기는 각도 (0~180, 기본 0)");

static int open_angle = 90;
module_param(open_angle, int, 0444);
MODULE_PARM_DESC(open_angle, "빗장이 열리는 각도 (0~180, 기본 90)");

static int min_us = 1000;
module_param(min_us, int, 0444);
MODULE_PARM_DESC(min_us, "0도의 펄스 폭 us (기본 1000)");

static int max_us = 2000;
module_param(max_us, int, 0444);
MODULE_PARM_DESC(max_us, "180도의 펄스 폭 us (기본 2000)");

static int move_ms = 600;
module_param(move_ms, int, 0444);
MODULE_PARM_DESC(move_ms, "한 번 움직일 때 펄스를 보내는 시간 ms (기본 600)");

/* ── 드라이버 상태 ── */
static int major;
static struct class *cls;
static atomic_t already_open = ATOMIC_INIT(0);
static DEFINE_MUTEX(servo_lock);        /* 한 번에 한 동작만 */

static volatile uint32_t *gpfsel1;
static volatile uint32_t *gpset0;
static volatile uint32_t *gpclr0;

static struct hrtimer pwm_timer;
static unsigned int pulse_us;           /* 지금 보내는 펄스 폭 */
static int periods_left;                /* 남은 주기 수 */
static bool pin_high;                   /* 지금 핀이 HIGH인가 */

static inline void pin_set(int high)
{
	if (high)
		*gpset0 = (1 << SERVO_PIN);
	else
		*gpclr0 = (1 << SERVO_PIN);
}

/*
 * 타이머가 울릴 때마다 불리는 함수 (인터럽트 문맥: 잠들면 안 됨)
 *   핀이 LOW였다면 → HIGH로 올리고, 펄스 폭 뒤에 다시 부름
 *   핀이 HIGH였다면 → LOW로 내리고, (20ms − 펄스 폭) 뒤에 다시 부름
 */
static enum hrtimer_restart pwm_timer_cb(struct hrtimer *t)
{
	if (!pin_high) {
		pin_set(1);
		pin_high = true;
		hrtimer_forward_now(t, ns_to_ktime((u64)pulse_us * 1000));
		return HRTIMER_RESTART;
	}

	pin_set(0);
	pin_high = false;
	if (--periods_left <= 0)
		return HRTIMER_NORESTART;           /* 정해진 주기만큼 보냈으면 멈춤 */

	hrtimer_forward_now(t, ns_to_ktime((u64)(PERIOD_US - pulse_us) * 1000));
	return HRTIMER_RESTART;
}

static void pwm_stop(void)
{
	hrtimer_cancel(&pwm_timer);         /* 실행 중인 콜백이 끝날 때까지 기다림 */
	pin_set(0);
	pin_high = false;
}

/* 각도 → 펄스 폭으로 바꿔 move_ms 동안 보내고 멈춤 */
static int servo_move(int angle)
{
	if (angle < 0 || angle > SERVO_ANGLE_MAX)
		return -EINVAL;

	if (mutex_lock_interruptible(&servo_lock))
		return -ERESTARTSYS;

	pwm_stop();
	pulse_us     = min_us + (max_us - min_us) * angle / SERVO_ANGLE_MAX;
	periods_left = (move_ms * 1000 + PERIOD_US - 1) / PERIOD_US;   /* 올림 */
	pin_high     = false;
	hrtimer_start(&pwm_timer, ns_to_ktime(1000), HRTIMER_MODE_REL);

	msleep(move_ms + PERIOD_US / 1000);  /* 마지막 주기가 끝날 때까지 */
	pwm_stop();                          /* 혹시 남아 있으면 확실히 정지 */

	mutex_unlock(&servo_lock);
	pr_info("servo: angle %d (pulse %u us)\n", angle, pulse_us);
	return 0;
}

/* ── open / release ── */
static int servo_open(struct inode *inode, struct file *filp)
{
	if (atomic_cmpxchg(&already_open, 0, 1))
		return -EBUSY;

	if (!try_module_get(THIS_MODULE)) {
		atomic_set(&already_open, 0);
		return -ENODEV;
	}
	return 0;
}

static int servo_release(struct inode *inode, struct file *filp)
{
	atomic_set(&already_open, 0);
	module_put(THIS_MODULE);
	return 0;
}

/* ── write: 각도 ── */
static ssize_t servo_write(struct file *filp, const char __user *buff,
			   size_t len, loff_t *off)
{
	unsigned int angle;
	uint8_t b;
	int ret;

	if (len == 0)
		return 0;

	if (len == 1) {                      /* 1바이트: 값 자체가 각도 */
		if (get_user(b, buff))
			return -EFAULT;
		angle = b;
	} else {                             /* 2바이트 이상: "90\n" 같은 문자열 */
		ret = kstrtouint_from_user(buff, len, 10, &angle);
		if (ret)
			return ret;
	}

	ret = servo_move(angle);
	if (ret)
		return ret;
	return len;
}

/* ── ioctl: 잠금 / 열림 / 각도 ── */
static long servo_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	if (_IOC_TYPE(cmd) != SERVO_MAGIC)
		return -ENOTTY;

	switch (cmd) {
	case SERVO_LOCK:
		return servo_move(lock_angle);
	case SERVO_OPEN:
		return servo_move(open_angle);
	case SERVO_SET_ANGLE:
		if (arg > SERVO_ANGLE_MAX)
			return -EINVAL;
		return servo_move((int)arg);
	default:
		return -ENOTTY;
	}
}

static const struct file_operations servo_fops = {
	.owner          = THIS_MODULE,
	.open           = servo_open,
	.release        = servo_release,
	.write          = servo_write,
	.unlocked_ioctl = servo_ioctl,
};

static void servo_unmap(void)
{
	if (gpfsel1) iounmap(gpfsel1);
	if (gpset0)  iounmap(gpset0);
	if (gpclr0)  iounmap(gpclr0);
	gpfsel1 = gpset0 = gpclr0 = NULL;
}

static bool params_ok(void)
{
	return lock_angle >= 0 && lock_angle <= SERVO_ANGLE_MAX &&
	       open_angle >= 0 && open_angle <= SERVO_ANGLE_MAX &&
	       min_us >= 500 && max_us <= 2500 && min_us < max_us &&
	       move_ms >= 100 && move_ms <= 3000;
}

static int __init servo_init(void)
{
	struct device *dev;

	if (!params_ok()) {
		pr_alert("servo: bad module parameter\n");
		return -EINVAL;
	}

	/* ① 레지스터와 타이머 준비 */
	gpfsel1 = (uint32_t *)ioremap(GPIO_BASE_ADDR + GPFSEL1_OFFSET, 4);
	gpset0  = (uint32_t *)ioremap(GPIO_BASE_ADDR + GPSET0_OFFSET, 4);
	gpclr0  = (uint32_t *)ioremap(GPIO_BASE_ADDR + GPCLR0_OFFSET, 4);
	if (!gpfsel1 || !gpset0 || !gpclr0) {
		pr_alert("servo: ioremap failed\n");
		servo_unmap();
		return -ENOMEM;
	}

	/* GPIO12 → 출력(001). 하드웨어 PWM(ALT0) 대신 일반 출력으로 씀 */
	*gpfsel1 = (*gpfsel1 & ~(0x7 << FSEL_SHIFT)) | (0x1 << FSEL_SHIFT);
	pin_set(0);

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)
	hrtimer_setup(&pwm_timer, pwm_timer_cb, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
#else
	hrtimer_init(&pwm_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	pwm_timer.function = pwm_timer_cb;
#endif

	/* ② /dev/servo 만들기 */
	major = register_chrdev(0, DEVICE_NAME, &servo_fops);
	if (major < 0) {
		servo_unmap();
		return major;
	}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
	cls = class_create(DEVICE_NAME);
#else
	cls = class_create(THIS_MODULE, DEVICE_NAME);
#endif
	if (IS_ERR(cls)) {
		unregister_chrdev(major, DEVICE_NAME);
		servo_unmap();
		return PTR_ERR(cls);
	}

	dev = device_create(cls, NULL, MKDEV(major, 0), NULL, DEVICE_NAME);
	if (IS_ERR(dev)) {
		class_destroy(cls);
		unregister_chrdev(major, DEVICE_NAME);
		servo_unmap();
		return PTR_ERR(dev);
	}

	pr_info("servo: major %d, /dev/%s, GPIO%d, lock %d / open %d deg, %d~%d us\n",
		major, DEVICE_NAME, SERVO_PIN, lock_angle, open_angle, min_us, max_us);
	return 0;
}

static void __exit servo_exit(void)
{
	device_destroy(cls, MKDEV(major, 0));
	class_destroy(cls);
	unregister_chrdev(major, DEVICE_NAME);

	pwm_stop();                         /* 타이머를 멈춘 뒤에야 매핑을 풀 수 있음 */
	servo_unmap();
	pr_info("servo: removed\n");
}

module_init(servo_init);
module_exit(servo_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("SG90 servo latch driver (GPIO12, hrtimer software PWM)");