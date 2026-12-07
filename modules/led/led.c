// SPDX-License-Identifier: GPL-2.0
/*
 * led.c - GPIO로 직접 켜고 끄는 출력 4개 드라이버 (/dev/safe_led)
 *         칸반 "LED / 555 / 모터" 모듈. 초록·노랑 LED, NE555 잠금 표시등, 바람개비 모터.
 *         (잠금용 TT 모터는 별도 드라이버. 여기서 말하는 모터는 바람개비 모터)
 *
 * 헤더 파일 없이 이 파일 하나로 빌드된다.
 * 비트 정의와 ioctl 번호는 아래 [5]에 있고, 테스트 프로그램(led_test.c)에도
 * 똑같은 값을 복사해 두었다. 한쪽을 바꾸면 반드시 다른 쪽도 같이 바꿀 것.
 *
 * =====================================================================
 * [1] 배선
 * =====================================================================
 *
 *   GPIO8  (물리 24) ─ 220Ω ─ 초록 LED ─ GND               bit0
 *   GPIO7  (물리 26) ─ 220Ω ─ 노랑 LED ─ GND               bit1
 *   GPIO2  (물리 3)  ──────── NE555 RESET(4번 핀)          bit2  HIGH = 표시등 깜빡임
 *   GPIO21 (물리 40) ──────── L293D EN1,2(1번 핀)          bit3  HIGH = 바람개비 회전
 *
 *   NE555 : R1 10k, R2 10k, C 22uF 비안정 회로 → 약 2.2Hz로 OUT이 스스로 깜빡인다.
 *           RESET이 LOW면 멈추고 OUT = LOW. 그래서 GPIO2 하나로 "깜빡임 켜기/끄기"만 하면 된다.
 *   L293D : 1A = 3.3V, 2A = GND로 방향 고정. EN1,2가 HIGH일 때만 1Y/2Y로 5V가 나가 모터가 돈다.
 *
 * =====================================================================
 * [2] 주소 매핑: 물리 주소 → 커널 가상 주소
 * =====================================================================
 *
 *   BCM2711(라즈베리파이 4B) GPIO 레지스터 시작 물리 주소 = 0xFE200000
 *   (데이터시트의 버스 주소 0x7E200000을 ARM CPU에서 본 주소. 3B+는 0x3F200000)
 *
 *     gpio = ioremap(0xFE200000, 0xB4);    물리 0xFE200000~0xFE2000B3 → 가상 주소 gpio
 *
 *   이 드라이버가 쓰는 레지스터
 *
 *     이름      오프셋   물리 주소     접근          하는 일
 *     -------   ------   -----------   -----------   ------------------------------
 *     GPFSEL0   0x00     0xFE200000    gpio + 0x00   GPIO0~9   기능 선택 (GPIO2, 7, 8)
 *     GPFSEL2   0x08     0xFE200008    gpio + 0x08   GPIO20~29 기능 선택 (GPIO21)
 *     GPSET0    0x1C     0xFE20001C    gpio + 0x1C   1을 쓴 비트의 핀만 HIGH
 *     GPCLR0    0x28     0xFE200028    gpio + 0x28   1을 쓴 비트의 핀만 LOW
 *
 * =====================================================================
 * [3] 핀별 비트 위치
 * =====================================================================
 *
 * (a) GPFSEL: 핀마다 3비트, 000 = 입력, 001 = 출력
 *     레지스터 번호 = 핀 / 10,  시작 비트 = (핀 % 10) x 3
 *
 *     핀       레지스터               비트     계산
 *     ------   --------------------   ------   ------------------
 *     GPIO2    GPFSEL0 (0xFE200000)   8~6      2/10=0, 2x3=6
 *     GPIO7    GPFSEL0 (0xFE200000)   23~21    7/10=0, 7x3=21
 *     GPIO8    GPFSEL0 (0xFE200000)   26~24    8/10=0, 8x3=24
 *     GPIO21   GPFSEL2 (0xFE200008)   5~3      21/10=2, 1x3=3
 *
 *     그 3비트만 지우고 001을 넣는다 (read-modify-write).
 *     GPFSEL0에는 LCD의 GPIO3, 74HC595 체인 B의 GPIO9 같은 다른 모듈 핀도 같이 있어서
 *     레지스터 전체를 덮어쓰면 다른 모듈이 망가진다.
 *
 * (b) GPSET0 / GPCLR0: 핀 번호 = 비트 번호
 *
 *     핀       쓰는 값                 HIGH: 0xFE20001C에   LOW: 0xFE200028에
 *     ------   ---------------------   ------------------   -----------------
 *     GPIO2    1<<2  = 0x00000004      표시등 깜빡임        표시등 꺼짐
 *     GPIO7    1<<7  = 0x00000080      노랑 켜짐            노랑 꺼짐
 *     GPIO8    1<<8  = 0x00000100      초록 켜짐            초록 꺼짐
 *     GPIO21   1<<21 = 0x00200000      바람개비 회전        바람개비 정지
 *
 *     0을 쓴 비트는 영향이 없어서 다른 모듈의 핀은 그대로다.
 *
 * =====================================================================
 * [4] 마스크 비트 → 핀
 * =====================================================================
 *
 *     비트   값     이름     핀       1이면           0이면
 *     ----   ----   ------   ------   -------------   -----------
 *     bit0   0x01   green    GPIO8    초록 켜짐       꺼짐
 *     bit1   0x02   yellow   GPIO7    노랑 켜짐       꺼짐
 *     bit2   0x04   lamp     GPIO2    표시등 깜빡임   표시등 꺼짐
 *     bit3   0x08   fan      GPIO21   바람개비 회전   정지
 *
 *     예) 0x05 = 0101 → 초록 + 표시등,  0x0C = 1100 → 표시등 + 바람개비
 *
 * =====================================================================
 * [5] 장치 파일과 ioctl
 * =====================================================================
 *
 *   /dev/safe_led
 *     write : 1바이트 마스크. 4비트 전부를 이 값으로 바꾼다
 *     read  : 현재 마스크 1바이트
 *     ioctl : 아래 3개 (일부 비트만 바꾸거나 읽기)
 *
 *   _IOW(type, nr, size) = (1 << 30) | (size << 16) | (type << 8) | nr   유저 → 드라이버
 *   _IOR(type, nr, size) = (2 << 30) | (size << 16) | (type << 8) | nr   드라이버 → 유저
 *
 *     이름             매크로                     실제 숫자    동작
 *     --------------   ------------------------   ----------   ----------------------
 *     LED_SET_BITS     _IOW(0xBD, 0, 1바이트)     0x4001BD00   cur = cur | 인자
 *     LED_CLEAR_BITS   _IOW(0xBD, 1, 1바이트)     0x4001BD01   cur = cur & ~인자
 *     LED_GET          _IOR(0xBD, 2, 1바이트)     0x8001BD02   cur를 유저에게
 *
 *   매직 0xBD는 shift595의 0xBC와 다르게 잡아서, 다른 장치에 잘못 보낸 명령이 걸러진다.
 *   모듈을 올리면 dmesg에 이 번호를 찍는다. led_test를 인자 없이 실행하면 테스트 쪽 번호가 나온다.
 *
 * 모듈 파라미터 init_mask (기본 0x04): 모듈을 올릴 때의 상태.
 * 금고는 잠긴 상태로 시작하므로 잠금 표시등만 깜빡이게 둔다.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/uaccess.h>
#include <linux/mutex.h>
#include <linux/ioctl.h>
#include <linux/version.h>

#define DEVICE_NAME   "safe_led"

/* ---- [2] 주소 ---- */
#define GPIO_BASE     0xFE200000       /* BCM2711 GPIO 물리 주소 */
#define GPIO_SIZE     0xB4             /* ioremap할 크기: 0x00~0xB3 */
#define GPFSEL(n)     (0x00 + 4 * (n)) /* GPFSEL0=0x00, GPFSEL1=0x04, GPFSEL2=0x08 ... */
#define GPSET0        0x1C
#define GPCLR0        0x28

/* ---- [4] 마스크 비트 (led_test.c와 반드시 같아야 함) ---- */
#define LED_BIT_GREEN   0x01
#define LED_BIT_YELLOW  0x02
#define LED_BIT_LAMP    0x04
#define LED_BIT_FAN     0x08
#define LED_ALL_BITS    0x0F

/* ---- [5] ioctl 번호 (led_test.c와 반드시 같아야 함) ---- */
#define LED_MAGIC       0xBD
#define LED_SET_BITS    _IOW(LED_MAGIC, 0, unsigned char)   /* 0x4001BD00 */
#define LED_CLEAR_BITS  _IOW(LED_MAGIC, 1, unsigned char)   /* 0x4001BD01 */
#define LED_GET         _IOR(LED_MAGIC, 2, unsigned char)   /* 0x8001BD02 */

struct out_pin {
	int pin;
	u8 bit;
	const char *name;
};

/* [3], [4] 표를 그대로 옮긴 것: 마스크 비트 하나 ↔ GPIO 핀 하나 */
static const struct out_pin outs[] = {
	{  8, LED_BIT_GREEN,  "green"  },   /* GPFSEL0 26~24, SET/CLR 0x00000100 */
	{  7, LED_BIT_YELLOW, "yellow" },   /* GPFSEL0 23~21, SET/CLR 0x00000080 */
	{  2, LED_BIT_LAMP,   "lamp555" },  /* GPFSEL0 8~6,   SET/CLR 0x00000004 */
	{ 21, LED_BIT_FAN,    "fan"    },   /* GPFSEL2 5~3,   SET/CLR 0x00200000 */
};

static ushort init_mask = LED_BIT_LAMP;
module_param(init_mask, ushort, 0444);
MODULE_PARM_DESC(init_mask, "모듈을 올릴 때 출력 마스크 (기본 0x04 = 잠금 표시등)");

static int major;
static struct class *cls;
static struct device *dev;
static void __iomem *gpio;              /* 0xFE200000이 연결된 가상 주소 */
static DEFINE_MUTEX(lock);
static u8 cur;                         /* 지금 핀에 나가 있는 마스크 */

/* ---------------- GPIO 레지스터 ---------------- */

/*
 * 핀을 출력(001)으로.
 * 예) pin 21 → reg = gpio + 0x08 (GPFSEL2), shift = 3 → 비트 5~3을 001로
 */
static void gpio_set_output(int pin)
{
	void __iomem *reg = gpio + GPFSEL(pin / 10);
	int shift = (pin % 10) * 3;
	u32 v = ioread32(reg);

	v &= ~(7u << shift);   /* 그 핀의 3비트만 지우고 */
	v |= (1u << shift);    /* 001 = 출력 */
	iowrite32(v, reg);
}

/* 예) pin_high(8) → 0xFE20001C에 0x00000100 쓰기 → GPIO8만 3.3V → 초록 켜짐 */
static inline void pin_high(int pin) { iowrite32(1u << pin, gpio + GPSET0); }
/* 예) pin_low(8)  → 0xFE200028에 0x00000100 쓰기 → GPIO8만 0V  → 초록 꺼짐 */
static inline void pin_low(int pin)  { iowrite32(1u << pin, gpio + GPCLR0); }

/*
 * 마스크의 비트마다 해당 핀을 HIGH/LOW로. lock을 잡고 호출
 * 예) apply(0x05)
 *     bit0 초록 1 → GPSET0 0x00000100 → GPIO8  3.3V
 *     bit1 노랑 0 → GPCLR0 0x00000080 → GPIO7  0V
 *     bit2 표시 1 → GPSET0 0x00000004 → GPIO2  3.3V → 555 동작 → 깜빡임
 *     bit3 팬   0 → GPCLR0 0x00200000 → GPIO21 0V   → 모터 정지
 */
static void apply(u8 mask)
{
	int i;

	mask &= LED_ALL_BITS;
	for (i = 0; i < ARRAY_SIZE(outs); i++) {
		if (mask & outs[i].bit)
			pin_high(outs[i].pin);
		else
			pin_low(outs[i].pin);
	}
	cur = mask;
}

/* ---------------- file_operations ---------------- */

static ssize_t led_write(struct file *f, const char __user *ubuf, size_t len, loff_t *off)
{
	u8 v;

	if (len != 1)
		return -EINVAL;
	if (get_user(v, ubuf))
		return -EFAULT;
	if (v & ~LED_ALL_BITS)
		return -EINVAL;

	mutex_lock(&lock);
	apply(v);
	mutex_unlock(&lock);
	return 1;
}

static ssize_t led_read(struct file *f, char __user *ubuf, size_t len, loff_t *off)
{
	u8 v;

	mutex_lock(&lock);
	v = cur;
	mutex_unlock(&lock);
	return simple_read_from_buffer(ubuf, len, off, &v, 1);
}

static long led_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	u8 __user *up = (u8 __user *)arg;
	u8 v;

	switch (cmd) {
	case LED_SET_BITS:      /* 0x4001BD00, arg = 유저 쪽 1바이트 주소 */
	case LED_CLEAR_BITS:    /* 0x4001BD01 */
		if (get_user(v, up))
			return -EFAULT;
		if (v & ~LED_ALL_BITS)
			return -EINVAL;
		mutex_lock(&lock);
		apply(cmd == LED_SET_BITS ? (cur | v) : (cur & ~v));
		mutex_unlock(&lock);
		return 0;
	case LED_GET:           /* 0x8001BD02 */
		mutex_lock(&lock);
		v = cur;
		mutex_unlock(&lock);
		return put_user(v, up) ? -EFAULT : 0;
	default:
		return -ENOTTY;
	}
}

static const struct file_operations led_fops = {
	.owner          = THIS_MODULE,
	.write          = led_write,
	.read           = led_read,
	.unlocked_ioctl = led_ioctl,
};

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 2, 0)
static char *led_devnode(const struct device *d, umode_t *mode)
#else
static char *led_devnode(struct device *d, umode_t *mode)
#endif
{
	if (mode)
		*mode = 0666;
	return NULL;
}

/* ---------------- init / exit ---------------- */

static int __init led_init(void)
{
	int ret, i;

	if (init_mask & ~LED_ALL_BITS)
		return -EINVAL;

	gpio = ioremap(GPIO_BASE, GPIO_SIZE);
	if (!gpio)
		return -ENOMEM;

	major = register_chrdev(0, DEVICE_NAME, &led_fops);
	if (major < 0) {
		ret = major;
		goto err_unmap;
	}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
	cls = class_create(DEVICE_NAME);
#else
	cls = class_create(THIS_MODULE, DEVICE_NAME);
#endif
	if (IS_ERR(cls)) {
		ret = PTR_ERR(cls);
		goto err_chrdev;
	}
	cls->devnode = led_devnode;

	dev = device_create(cls, NULL, MKDEV(major, 0), NULL, DEVICE_NAME);
	if (IS_ERR(dev)) {
		ret = PTR_ERR(dev);
		goto err_class;
	}

	/* 출력으로 바꾸기 전에 값부터 정해 두면, 출력이 되는 순간 엉뚱한 값이 잠깐 나가는 걸 막을 수 있다 */
	mutex_lock(&lock);
	apply((u8)init_mask);
	for (i = 0; i < ARRAY_SIZE(outs); i++)
		gpio_set_output(outs[i].pin);
	mutex_unlock(&lock);

	pr_info("%s: /dev/%s ready (major %d, mask 0x%02x)\n", DEVICE_NAME, DEVICE_NAME, major, cur);
	pr_info("%s: ioctl SET_BITS=0x%08x CLEAR_BITS=0x%08x GET=0x%08x\n", DEVICE_NAME,
		(unsigned int)LED_SET_BITS, (unsigned int)LED_CLEAR_BITS, (unsigned int)LED_GET);
	return 0;

err_class:
	class_destroy(cls);
err_chrdev:
	unregister_chrdev(major, DEVICE_NAME);
err_unmap:
	iounmap(gpio);
	return ret;
}

static void __exit led_exit(void)
{
	/* 전부 LOW로 두고 출력 상태 그대로 둔다.
	 * 입력으로 되돌리면 GPIO2는 보드의 풀업 때문에 HIGH가 되어 표시등이 다시 깜빡이고,
	 * GPIO7·8은 기본 풀업으로 LED가 희미하게 켜질 수 있다. */
	mutex_lock(&lock);
	apply(0);
	mutex_unlock(&lock);

	device_destroy(cls, MKDEV(major, 0));
	class_destroy(cls);
	unregister_chrdev(major, DEVICE_NAME);
	iounmap(gpio);
	pr_info("%s: removed\n", DEVICE_NAME);
}

module_init(led_init);
module_exit(led_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("ES-Project-safe");
MODULE_DESCRIPTION("Direct GPIO outputs: green/yellow LED, NE555 lamp reset, L293D fan enable");