// SPDX-License-Identifier: GPL-2.0
/*
 * shift595.c - 74HC595 체인 A 드라이버 (거리 LED 8개 + 7세그먼트 2개)
 *
 * 헤더 파일 없이 이 파일 하나로 빌드된다.
 * ioctl 명령 번호는 아래 [4]에 정의했고, 테스트 프로그램(shift595_test.c)에도
 * 똑같은 값을 복사해 두었다. 한쪽을 바꾸면 반드시 다른 쪽도 같이 바꿀 것.
 *
 * =====================================================================
 * [1] 배선
 * =====================================================================
 *
 *   라즈베리파이 4B            74HC595 체인 A
 *   GPIO17 (물리 11) ───────▶ A1 DS (14번 핀)          데이터
 *   GPIO27 (물리 13) ───────▶ A1·A2·A3 SH_CP (11번 핀)  시프트 클럭, 세 칩 공통
 *   GPIO18 (물리 12) ───────▶ A1·A2·A3 ST_CP (12번 핀)  래치 클럭, 세 칩 공통
 *                             A1 Q7'(9) ▶ A2 DS(14)
 *                             A2 Q7'(9) ▶ A3 DS(14)
 *
 *   A1 Q0~Q7 : 220Ω → 거리 LED 1~8 → GND
 *   A2 Q0~Q7 : 7세그 "고른 숫자" a b c d e f g dp (공통 캐소드)
 *   A3 Q0~Q7 : 7세그 "자리 번호" a b c d e f g dp (공통 캐소드)
 *
 * =====================================================================
 * [2] 주소 매핑: 물리 주소 → 커널 가상 주소
 * =====================================================================
 *
 *   BCM2711(라즈베리파이 4B)의 GPIO 레지스터 묶음은 물리 주소 0xFE200000에서 시작한다.
 *   (데이터시트에는 버스 주소 0x7E200000으로 적혀 있고, ARM CPU에서 보면 0xFE200000이다.
 *    라즈베리파이 3B+ 는 0x3F200000.)
 *
 *   커널 코드는 물리 주소를 직접 쓸 수 없어서 ioremap으로 가상 주소에 연결한다.
 *
 *     gpio = ioremap(0xFE200000, 0xB4);
 *
 *   0xB4 바이트(0x00~0xB3)를 한 번에 연결해서, 이후로는 gpio + 오프셋 으로 접근한다.
 *   이 드라이버가 쓰는 레지스터는 아래 4개뿐이다.
 *
 *     이름      오프셋   물리 주소     gpio + ?      하는 일
 *     -------   ------   -----------   -----------   ------------------------------
 *     GPFSEL1   0x04     0xFE200004    gpio + 0x04   GPIO10~19 기능 선택 (입력/출력)
 *     GPFSEL2   0x08     0xFE200008    gpio + 0x08   GPIO20~29 기능 선택
 *     GPSET0    0x1C     0xFE20001C    gpio + 0x1C   1을 쓴 비트의 핀만 HIGH
 *     GPCLR0    0x28     0xFE200028    gpio + 0x28   1을 쓴 비트의 핀만 LOW
 *
 * =====================================================================
 * [3] 핀별 비트 위치
 * =====================================================================
 *
 * (a) GPFSEL: 핀 하나에 3비트. 000 = 입력, 001 = 출력
 *     레지스터 번호 = 핀 / 10,  시작 비트 = (핀 % 10) × 3
 *
 *     핀       레지스터               비트     계산
 *     ------   --------------------   ------   ---------------------
 *     GPIO17   GPFSEL1 (0xFE200004)   23~21    17/10=1, 7×3=21
 *     GPIO18   GPFSEL1 (0xFE200004)   26~24    18/10=1, 8×3=24
 *     GPIO27   GPFSEL2 (0xFE200008)   23~21    27/10=2, 7×3=21
 *
 *     출력으로 바꿀 때는 그 3비트만 지우고 001을 넣는다 (read-modify-write).
 *     같은 레지스터에 다른 모듈의 핀(예: GPFSEL1의 GPIO14·15 잠금 모터)도 들어 있어서
 *     레지스터 전체를 덮어쓰면 안 된다.
 *
 * (b) GPSET0 / GPCLR0: 핀 번호 = 비트 번호
 *
 *     핀       HIGH로                   LOW로
 *     ------   ----------------------   ----------------------
 *     GPIO17   GPSET0에 1<<17 (0x00020000)   GPCLR0에 1<<17
 *     GPIO18   GPSET0에 1<<18 (0x00040000)   GPCLR0에 1<<18
 *     GPIO27   GPSET0에 1<<27 (0x08000000)   GPCLR0에 1<<27
 *
 *     0을 쓴 비트는 아무 영향이 없어서, 다른 핀은 건드리지 않는다.
 *
 * (c) 데이터 바이트 → 칩 → 부품
 *
 *     write(fd, buf, 3)
 *       buf[0] → A1 : bit k = Q(k) = 거리 LED k+1
 *       buf[1] → A2 : bit0=a bit1=b bit2=c bit3=d bit4=e bit5=f bit6=g bit7=dp
 *       buf[2] → A3 : A2와 같은 배치
 *
 *     체인은 먼저 민 바이트가 가장 멀리 가므로 buf[2] → buf[1] → buf[0] 순서로 밀고,
 *     각 바이트는 bit7(MSB)부터 민다. 24번 민 뒤 ST_CP를 한 번 올리면 세 칩이 동시에 바뀐다.
 *
 * =====================================================================
 * [4] 장치 파일과 ioctl
 * =====================================================================
 *
 *   /dev/shift595
 *     write : 정확히 3바이트 (위 [3](c) 순서)
 *     read  : 지금 표시 중인 3바이트
 *     ioctl : 아래 3개
 *
 *   ioctl 번호는 _IO/_IOR 매크로가 만든 32비트 숫자다.
 *     _IO (type, nr)        = (type << 8) | nr
 *     _IOR(type, nr, size)  = (2 << 30) | (size << 16) | (type << 8) | nr
 *
 *     이름               매크로                    실제 숫자
 *     ----------------   -----------------------   ----------
 *     SHIFT595_SET_ALL   _IO (0xBC, 0)             0x0000BC00   24비트 전부 켜기
 *     SHIFT595_CLEAR     _IO (0xBC, 1)             0x0000BC01   24비트 전부 끄기
 *     SHIFT595_GET       _IOR(0xBC, 2, 3바이트)    0x8003BC02   현재 3바이트 읽기
 *
 *   모듈을 올리면 dmesg에 이 세 숫자를 찍는다. 테스트 프로그램의 usage에도 같은 숫자가
 *   나오니, 둘이 다르면 어느 한쪽 정의가 바뀐 것이다.
 *
 * 모듈 파라미터 debug=1 이면 보낼 때마다 세 바이트를 dmesg에 찍는다.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/uaccess.h>
#include <linux/delay.h>
#include <linux/mutex.h>
#include <linux/string.h>
#include <linux/ioctl.h>
#include <linux/version.h>

#define DEVICE_NAME   "shift595"

/* ---- [2] 주소 ---- */
#define GPIO_BASE     0xFE200000      /* BCM2711 GPIO 물리 주소 */
#define GPIO_SIZE     0xB4            /* ioremap할 크기: 0x00~0xB3 */
#define GPFSEL(n)     (0x00 + 4 * (n)) /* GPFSEL0=0x00, GPFSEL1=0x04, GPFSEL2=0x08 ... */
#define GPSET0        0x1C
#define GPCLR0        0x28

/* ---- [1] 핀 ---- */
#define PIN_DS        17              /* 데이터       → GPFSEL1 23~21, SET/CLR bit17 */
#define PIN_SH        27              /* 시프트 클럭  → GPFSEL2 23~21, SET/CLR bit27 */
#define PIN_ST        18              /* 래치 클럭    → GPFSEL1 26~24, SET/CLR bit18 */

/* ---- [4] 데이터 크기와 ioctl 번호 (shift595_test.c와 반드시 같아야 함) ---- */
#define SHIFT595_NBYTES   3
#define SHIFT595_MAGIC    0xBC
#define SHIFT595_SET_ALL  _IO(SHIFT595_MAGIC, 0)                                 /* 0x0000BC00 */
#define SHIFT595_CLEAR    _IO(SHIFT595_MAGIC, 1)                                 /* 0x0000BC01 */
#define SHIFT595_GET      _IOR(SHIFT595_MAGIC, 2, unsigned char[SHIFT595_NBYTES]) /* 0x8003BC02 */

static bool debug;
module_param(debug, bool, 0644);
MODULE_PARM_DESC(debug, "보낸 3바이트를 dmesg에 출력");

static int major;
static struct class *cls;
static struct device *dev;
static void __iomem *gpio;              /* 0xFE200000이 연결된 가상 주소 */
static DEFINE_MUTEX(lock);
static u8 cur[SHIFT595_NBYTES];        /* 지금 래치에 들어 있는 값 */

/* ---------------- GPIO 레지스터 ---------------- */

/*
 * 핀을 출력(001)으로.
 * 예) pin 18 → reg = gpio + 0x04 (GPFSEL1), shift = 24 → 비트 26~24를 001로
 */
static void gpio_set_output(int pin)
{
	void __iomem *reg = gpio + GPFSEL(pin / 10);
	int shift = (pin % 10) * 3;
	u32 v = ioread32(reg);

	v &= ~(7u << shift);   /* 그 핀의 3비트만 000으로 */
	v |= (1u << shift);    /* 001 = 출력 */
	iowrite32(v, reg);
}

/* 핀을 입력(000)으로 되돌린다. 모듈을 내릴 때 사용 */
static void gpio_set_input(int pin)
{
	void __iomem *reg = gpio + GPFSEL(pin / 10);
	int shift = (pin % 10) * 3;

	iowrite32(ioread32(reg) & ~(7u << shift), reg);
}

/* 예) pin_high(17) → 0xFE20001C에 0x00020000 쓰기 → GPIO17만 3.3V */
static inline void pin_high(int pin) { iowrite32(1u << pin, gpio + GPSET0); }
/* 예) pin_low(17)  → 0xFE200028에 0x00020000 쓰기 → GPIO17만 0V */
static inline void pin_low(int pin)  { iowrite32(1u << pin, gpio + GPCLR0); }

/* LOW → HIGH → LOW. 74HC595는 클럭의 상승 에지에서 동작한다 */
static void pulse(int pin)
{
	pin_high(pin);
	udelay(1);
	pin_low(pin);
	udelay(1);
}

/* ---------------- 74HC595 ---------------- */

/*
 * 1바이트를 MSB(bit7)부터 밀어 넣는다.
 * 비트마다: DS(GPIO17)에 값 → SH_CP(GPIO27) 펄스 1번
 * 8번 민 뒤에는 bit7이 Q7, bit0이 Q0 자리에 있다.
 */
static void shift_byte(u8 b)
{
	int i;

	for (i = 7; i >= 0; i--) {
		if (b & (1u << i))
			pin_high(PIN_DS);
		else
			pin_low(PIN_DS);
		udelay(1);
		pulse(PIN_SH);
	}
}

/*
 * 24비트를 A3 → A2 → A1 순서로 민 뒤, ST_CP(GPIO18)를 한 번만 올린다.
 * 래치를 마지막에 한 번만 치기 때문에, 미는 도중의 중간 값은 출력에 나타나지 않는다.
 * 호출하는 쪽에서 lock을 잡고 있어야 한다.
 */
static void show(const u8 *v)
{
	shift_byte(v[2]);   /* A3 자리 번호 (가장 멀리 가야 하니 먼저) */
	shift_byte(v[1]);   /* A2 고른 숫자 */
	shift_byte(v[0]);   /* A1 거리 LED (DS에 바로 붙은 칩이라 마지막) */
	pin_low(PIN_DS);
	pulse(PIN_ST);      /* 래치: 시프트 레지스터 → 출력 Q0~Q7 */

	memcpy(cur, v, SHIFT595_NBYTES);
	if (debug)
		pr_info("%s: A1=0x%02x A2=0x%02x A3=0x%02x\n", DEVICE_NAME, v[0], v[1], v[2]);
}

static void show_fill(u8 val)
{
	u8 v[SHIFT595_NBYTES];

	memset(v, val, sizeof(v));
	show(v);
}

/* ---------------- file_operations ---------------- */

static ssize_t s595_write(struct file *f, const char __user *ubuf, size_t len, loff_t *off)
{
	u8 v[SHIFT595_NBYTES];

	if (len != SHIFT595_NBYTES)
		return -EINVAL;
	if (copy_from_user(v, ubuf, SHIFT595_NBYTES))
		return -EFAULT;

	mutex_lock(&lock);
	show(v);
	mutex_unlock(&lock);
	return len;
}

static ssize_t s595_read(struct file *f, char __user *ubuf, size_t len, loff_t *off)
{
	u8 v[SHIFT595_NBYTES];

	mutex_lock(&lock);
	memcpy(v, cur, sizeof(v));
	mutex_unlock(&lock);
	return simple_read_from_buffer(ubuf, len, off, v, sizeof(v));
}

static long s595_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	u8 v[SHIFT595_NBYTES];

	switch (cmd) {
	case SHIFT595_SET_ALL:              /* 0x0000BC00 */
		mutex_lock(&lock);
		show_fill(0xFF);
		mutex_unlock(&lock);
		return 0;
	case SHIFT595_CLEAR:                /* 0x0000BC01 */
		mutex_lock(&lock);
		show_fill(0x00);
		mutex_unlock(&lock);
		return 0;
	case SHIFT595_GET:                  /* 0x8003BC02, arg = 유저 쪽 3바이트 버퍼 주소 */
		mutex_lock(&lock);
		memcpy(v, cur, sizeof(v));
		mutex_unlock(&lock);
		if (copy_to_user((void __user *)arg, v, sizeof(v)))
			return -EFAULT;
		return 0;
	default:                            /* 모르는 번호는 아무것도 하지 않고 거절 */
		return -ENOTTY;
	}
}

static const struct file_operations s595_fops = {
	.owner          = THIS_MODULE,
	.write          = s595_write,
	.read           = s595_read,
	.unlocked_ioctl = s595_ioctl,
};

/* /dev/shift595 를 sudo 없이 쓸 수 있게 권한 0666 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 2, 0)
static char *s595_devnode(const struct device *d, umode_t *mode)
#else
static char *s595_devnode(struct device *d, umode_t *mode)
#endif
{
	if (mode)
		*mode = 0666;
	return NULL;
}

/* ---------------- init / exit ---------------- */

static int __init s595_init(void)
{
	int ret;

	/* [2] 물리 0xFE200000 ~ 0xFE2000B3 → 가상 주소 gpio */
	gpio = ioremap(GPIO_BASE, GPIO_SIZE);
	if (!gpio)
		return -ENOMEM;

	major = register_chrdev(0, DEVICE_NAME, &s595_fops);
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
	cls->devnode = s595_devnode;

	dev = device_create(cls, NULL, MKDEV(major, 0), NULL, DEVICE_NAME);
	if (IS_ERR(dev)) {
		ret = PTR_ERR(dev);
		goto err_class;
	}

	/* [3](a) GPFSEL1 23~21, GPFSEL1 26~24, GPFSEL2 23~21 → 001 */
	gpio_set_output(PIN_DS);
	gpio_set_output(PIN_SH);
	gpio_set_output(PIN_ST);
	pin_low(PIN_DS);
	pin_low(PIN_SH);
	pin_low(PIN_ST);

	mutex_lock(&lock);
	show_fill(0x00);    /* 전원 켤 때 74HC595에 남아 있던 쓰레기 값 지우기 */
	mutex_unlock(&lock);

	pr_info("%s: /dev/%s ready (major %d)\n", DEVICE_NAME, DEVICE_NAME, major);
	pr_info("%s: ioctl SET_ALL=0x%08x CLEAR=0x%08x GET=0x%08x\n", DEVICE_NAME,
		(unsigned int)SHIFT595_SET_ALL, (unsigned int)SHIFT595_CLEAR,
		(unsigned int)SHIFT595_GET);
	return 0;

err_class:
	class_destroy(cls);
err_chrdev:
	unregister_chrdev(major, DEVICE_NAME);
err_unmap:
	iounmap(gpio);
	return ret;
}

static void __exit s595_exit(void)
{
	mutex_lock(&lock);
	show_fill(0x00);    /* 내릴 때 전부 끄기 */
	mutex_unlock(&lock);

	pin_low(PIN_DS);
	pin_low(PIN_SH);
	pin_low(PIN_ST);
	gpio_set_input(PIN_DS);
	gpio_set_input(PIN_SH);
	gpio_set_input(PIN_ST);

	device_destroy(cls, MKDEV(major, 0));
	class_destroy(cls);
	unregister_chrdev(major, DEVICE_NAME);
	iounmap(gpio);
	pr_info("%s: removed\n", DEVICE_NAME);
}

module_init(s595_init);
module_exit(s595_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("ES-Project-safe");
MODULE_DESCRIPTION("74HC595 chain A: distance LEDs + two 7-segment digits");
