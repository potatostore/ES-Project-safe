#include <linux/cdev.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/hrtimer.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/printk.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/uaccess.h>
#include <linux/version.h>

#include <asm/io.h>

#define DEVICE_NAME "matrix"

#define GPIO_BASE_ADDR 0xFE200000   /* For RPI 4B */

/* 74HC595 체인 B: 칩 3개가 한 줄로 이어져 있다 */
#define DS_GPIO 10      /* 데이터 */
#define SH_CP_GPIO 11   /* 시프트 클럭 */
#define ST_CP_GPIO 9    /* 래치 클럭 */

#define NUM_EYES 2
#define NUM_ROWS 8
#define NUM_COLS 8
#define FRAME_BYTES 16   /* 왼쪽 눈 8행 + 오른쪽 눈 8행 */

/* 한 행에 동시에 켤 수 있는 LED 수 (행 핀 하나가 그 행의 전류를 모두 흘리므로) */
#define MAX_LEDS_PER_ROW 4

/* 스캔 한 단계의 길이: 1ms */
#define SCAN_PERIOD_NS 1000000

static int major;
static struct class *cls;

/* Covers GPIO pin 9, 10, 11 */
static volatile uint32_t *gpfsel0;   /* GPIO9의 모드 */
static volatile uint32_t *gpfsel1;   /* GPIO10, GPIO11의 모드 */
static volatile uint32_t *gpset0;
static volatile uint32_t *gpclr0;

/*
 * 배선 순서표. 788BS는 핀 번호와 행·열 번호가 뒤섞여 있어서,
 * 칩의 출력(Q0~Q7)에 행·열이 순서대로 연결되지 않았으면 이 표를 실제 배선대로 고친다.
 */
/* 그림의 행(0 = 맨 위) -> 행 칩의 출력 번호 */
static const uint8_t row_wire[NUM_ROWS] = { 0, 1, 2, 3, 4, 5, 6, 7 };
/* 그림의 열(0 = 맨 왼쪽) -> 열 칩의 출력 번호 */
static const uint8_t col_wire[NUM_COLS] = { 0, 1, 2, 3, 4, 5, 6, 7 };

/*
 * 지금 보여 줄 그림. col_bits[눈][행] = 그 행에서 켤 열(칩의 출력 번호 기준, 1 = 켬)
 * write()가 채우고, 타이머 핸들러가 꺼내 쓴다.
 */
static uint8_t col_bits[NUM_EYES][NUM_ROWS];

/* 스캔 단계 0~15. 0~7 = 왼쪽 눈의 1~8행, 8~15 = 오른쪽 눈의 1~8행 */
static int scan_step;

/* 1ms마다 scan_timer_handler를 부르는 커널 타이머 */
static struct hrtimer scan_timer;

static int matrix_open(struct inode *, struct file *);
static int matrix_release(struct inode *, struct file *);
static ssize_t matrix_write(struct file *, const char __user *, size_t, loff_t *);

static struct file_operations matrix_fops = {
    .owner = THIS_MODULE,
    .open = matrix_open,
    .release = matrix_release,
    .write = matrix_write,
};

static inline void __write_1bit(uint8_t b, int gpio_pin) {
    *gpset0 = (0x1 & b) << gpio_pin;
    *gpclr0 = (0x1 & !b) << gpio_pin;
}

/* 1바이트를 최상위 비트부터 칩에 밀어 넣는다 */
static void shift_byte(uint8_t byteval) {
    int i;

    for (i = 0; i < 8; i++) {
        /* DS에 비트 하나를 싣는다 */
        __write_1bit((0x80 & (byteval << i)) >> 7, DS_GPIO);

        /* SH_CP를 올렸다 내리면 칩이 한 칸 민다 */
        __write_1bit(1, SH_CP_GPIO);
        udelay(1);
        __write_1bit(0, SH_CP_GPIO);
    }
}

/* ST_CP를 올렸다 내리면 밀어 넣은 값이 칩의 출력 핀에 한꺼번에 나온다 */
static void latch(void) {
    __write_1bit(1, ST_CP_GPIO);
    udelay(1);
    __write_1bit(0, ST_CP_GPIO);
}

/*
 * 칩 3개에 값을 내보낸다.
 * rows = 켤 행, left = 왼쪽 눈에서 켤 열, right = 오른쪽 눈에서 켤 열 (1 = 켬)
 */
static void matrix_out(uint8_t rows, uint8_t left, uint8_t right) {
    /*
     * 먼저 보낸 바이트가 가장 먼 칩까지 밀려가므로
     * 오른쪽 눈의 열 -> 왼쪽 눈의 열 -> 행 순서로 보낸다.
     * 열은 LOW일 때 켜지므로 뒤집어서(~) 보낸다.
     */
    shift_byte(~right);
    shift_byte(~left);
    shift_byte(rows);

    /* 24비트를 다 민 뒤에 한 번만 */
    latch();
}

/* 1ms마다 불린다: 한 눈의 한 행만 켜고 다음 단계로 넘어간다 */
static enum hrtimer_restart scan_timer_handler(struct hrtimer *timer) {
    int eye = scan_step / NUM_ROWS;
    int row = scan_step % NUM_ROWS;
    uint8_t row_sel = 0x1 << row_wire[row];

    /* 두 눈이 행을 같이 쓰므로, 한 눈을 켤 때 다른 눈의 열은 전부 끈다 */
    if (eye == 0)
        matrix_out(row_sel, col_bits[0][row], 0x00);
    else
        matrix_out(row_sel, 0x00, col_bits[1][row]);

    scan_step = (scan_step + 1) % (NUM_EYES * NUM_ROWS);

    /* 1ms 뒤에 다시 불리도록 예약한다 */
    hrtimer_forward_now(timer, ktime_set(0, SCAN_PERIOD_NS));
    return HRTIMER_RESTART;
}

static int matrix_open(struct inode *inode, struct file *file) {
    pr_info("Device driver %s is opened.\n", DEVICE_NAME);
    return 0;
}

static int matrix_release(struct inode *inode, struct file *file) {
    pr_info("Device driver %s is closing.\n", DEVICE_NAME);
    return 0;
}

/*
 * 그림 한 장(16바이트)을 받는다.
 * buff[0..7] = 왼쪽 눈의 1~8행, buff[8..15] = 오른쪽 눈의 1~8행
 * 한 바이트에서 맨 위 비트(0x80)가 맨 왼쪽 열이고, 1이면 그 LED를 켠다.
 */
static ssize_t matrix_write(struct file *filp, const char __user *buff, size_t len, loff_t *off) {
    int i, c, count;
    uint8_t frame[FRAME_BYTES];
    uint8_t bits[FRAME_BYTES];

    if (len != FRAME_BYTES)
        return -EINVAL;

    if (copy_from_user(frame, buff, FRAME_BYTES))
        return -EFAULT;

    for (i = 0; i < FRAME_BYTES; i++) {
        count = 0;
        bits[i] = 0;

        for (c = 0; c < NUM_COLS; c++) {
            /* 그림의 c번째 열이 켜져 있으면, 그 열이 연결된 칩 출력 비트를 켠다 */
            if (frame[i] & (0x80 >> c)) {
                bits[i] |= 0x1 << col_wire[c];
                count++;
            }
        }

        /* 한 행에 LED가 너무 많이 켜지는 그림은 받지 않는다 */
        if (count > MAX_LEDS_PER_ROW) {
            pr_err("matrix: row %d has %d LEDs on (max %d)\n", i, count, MAX_LEDS_PER_ROW);
            return -EINVAL;
        }
    }

    /* 검사를 통과한 뒤에 한꺼번에 바꾼다. 타이머 핸들러가 다음 단계부터 새 그림을 쓴다 */
    for (i = 0; i < FRAME_BYTES; i++) {
        col_bits[i / NUM_ROWS][i % NUM_ROWS] = bits[i];
    }

    return len;
}

static int __init matrix_init(void) {
    /* device file creation code */
    major = register_chrdev(0, DEVICE_NAME, &matrix_fops);
    if (major < 0) {
        pr_info("Registering matrix device failed with %d\n", major);
        return major;
    }
    pr_info("This device was assigned major number %d\n", major);
    cls = class_create(DEVICE_NAME);

    device_create(cls, NULL, MKDEV(major, 0), NULL, DEVICE_NAME);

    pr_info("Device created on /dev/%s \n", DEVICE_NAME);

    /* gpio remap */
    gpfsel0 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x00, 4);
    gpfsel1 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x04, 4);
    gpset0 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x1C, 4);
    gpclr0 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x28, 4);

    /* GPIO9, GPIO10, GPIO11 set to OUTPUT, 출력값은 LOW */
    *gpclr0 = (0x1 << ST_CP_GPIO) | (0x1 << DS_GPIO) | (0x1 << SH_CP_GPIO);
    *gpfsel0 = (*gpfsel0 & ~(0x7 << 27)) | (0x1 << 27);
    *gpfsel1 = (*gpfsel1 & ~(0x7 << 0)) | (0x1 << 0);
    *gpfsel1 = (*gpfsel1 & ~(0x7 << 3)) | (0x1 << 3);

    /* 전부 끈 상태로 시작한다 */
    memset(col_bits, 0, sizeof(col_bits));
    scan_step = 0;
    matrix_out(0x00, 0x00, 0x00);

    /* 타이머에 핸들러를 연결한다. 커널 6.15부터 함수 이름이 바뀌었다 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 15, 0)
    hrtimer_setup(&scan_timer, scan_timer_handler, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
#else
    hrtimer_init(&scan_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
    scan_timer.function = scan_timer_handler;
#endif

    /* 1ms 뒤부터 스캔을 시작한다 */
    hrtimer_start(&scan_timer, ktime_set(0, SCAN_PERIOD_NS), HRTIMER_MODE_REL);

    return 0;
}

static void __exit matrix_exit(void) {
    /* 타이머를 먼저 멈춘다. 핸들러가 실행 중이면 끝날 때까지 기다려 준다 */
    hrtimer_cancel(&scan_timer);

    /* LED를 전부 끈다 */
    matrix_out(0x00, 0x00, 0x00);

    /* device release code */
    device_destroy(cls, MKDEV(major, 0));
    class_destroy(cls);

    /* unregister the device */
    unregister_chrdev(major, DEVICE_NAME);

    /* gpio code */
    iounmap(gpfsel0);
    iounmap(gpfsel1);
    iounmap(gpset0);
    iounmap(gpclr0);
}

module_init(matrix_init);
module_exit(matrix_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Two 8x8 dot matrix driver (74HC595 chain, timer scanning)");