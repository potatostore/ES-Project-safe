#include <linux/cdev.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/printk.h>
#include <linux/semaphore.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/uaccess.h>

#include <asm/io.h>

#define DEVICE_NAME "lcd"

#define GPIO_BASE_ADDR 0xFE200000   /* For RPI 4B */

/* 두 LCD가 같이 쓰는 핀 */
#define RS_GPIO 16
#define D4_GPIO 25
#define D5_GPIO 24
#define D6_GPIO 23
#define D7_GPIO 26

/* LCD마다 따로 있는 Enable 핀 */
#define E1_GPIO 22   /* lcd0 */
#define E2_GPIO 3    /* lcd1 */

#define LCD_COUNT 2

#define LCD_MAGIC 0xBD
#define LCD_CLEAR _IO(LCD_MAGIC, 0)

static int major;
static struct class *cls;

/*
 * Covers GPIO
 * E2(3), RS(16), E1(22), D6(23), D5(24), D4(25), D7(26)
 */
static volatile uint32_t *gpfsel0;
static volatile uint32_t *gpfsel1;
static volatile uint32_t *gpfsel2;
static volatile uint32_t *gpset0;
static volatile uint32_t *gpclr0;

/* minor 번호(0, 1)로 그 LCD의 Enable 핀을 찾는 표 */
static const int e_gpio[LCD_COUNT] = { E1_GPIO, E2_GPIO };

/*
 * 두 LCD가 RS와 데이터 핀을 같이 쓰므로, 한 번에 한 곳만 쓰게 막는 자물쇠.
 * 숫자 1로 시작하는 세마포어 = 한 번에 하나만 통과
 */
static struct semaphore lcd_semaphore;

static int lcd_open(struct inode *, struct file *);
static int lcd_release(struct inode *, struct file *);
static ssize_t lcd_write(struct file *, const char __user *, size_t, loff_t *);
static long lcd_ioctl(struct file *, unsigned int, unsigned long);

static struct file_operations lcd_fops = {
    .owner = THIS_MODULE,
    .open = lcd_open,
    .release = lcd_release,
    .write = lcd_write,
    .unlocked_ioctl = lcd_ioctl,
};

static inline void __write_1bit(uint8_t b, int gpio_pin) {
    *gpset0 = (0x1 & b) << gpio_pin;
    *gpclr0 = (0x1 & !b) << gpio_pin;
}

/* d의 아래 4비트를 데이터 핀에 올리고, e_pin에 연결된 LCD에만 Enable 신호를 준다 */
static void __write_low_4bits(uint8_t d, int e_pin) {
    /* Enable set */
    __write_1bit(1, e_pin);
    udelay(1);

    /* Clear high 4bits */
    d = 0x0F & d;

    __write_1bit(0x1 & d, D4_GPIO);
    __write_1bit(0x1 & (d >> 1), D5_GPIO);
    __write_1bit(0x1 & (d >> 2), D6_GPIO);
    __write_1bit(0x1 & (d >> 3), D7_GPIO);

    udelay(1);

    /* Enable clear: 이 순간 LCD가 데이터 핀의 값을 읽어 간다 */
    __write_1bit(0, e_pin);

    udelay(100);
}

static void send_cmd(uint8_t cmd, int e_pin) {
    /* RS: Register select 0(Instruction) */
    __write_1bit(0, RS_GPIO);

    /* IR7-4 */
    __write_low_4bits(cmd >> 4, e_pin);

    /* IR3-0 */
    __write_low_4bits(cmd, e_pin);
}

static void send_data(uint8_t data, int e_pin) {
    /* RS: Register select 1(Data) */
    __write_1bit(1, RS_GPIO);

    /* DR7-4 */
    __write_low_4bits(data >> 4, e_pin);

    /* DR3-0 */
    __write_low_4bits(data, e_pin);
}

static int lcd_open(struct inode *inode, struct file *file) {
    /* /dev/lcd0, /dev/lcd1 말고 다른 minor 번호는 받지 않는다 */
    if (iminor(inode) >= LCD_COUNT)
        return -ENODEV;

    pr_info("Device driver %s%d is opened.\n", DEVICE_NAME, iminor(inode));
    return 0;
}

static int lcd_release(struct inode *inode, struct file *file) {
    pr_info("Device driver %s%d is closing.\n", DEVICE_NAME, iminor(inode));
    return 0;
}

static ssize_t lcd_write(struct file *filp, const char __user *buff, size_t len, loff_t *off) {
    int i;
    size_t len_to_copy;

    /* 어느 LCD인지: minor 0 -> E1, minor 1 -> E2 */
    int e_pin = e_gpio[iminor(file_inode(filp))];

    /* upper, lower 16 chars */
    uint8_t sbuf[32];

    /* 빈칸으로 채워 두면 짧은 글자를 써도 나머지 자리가 지워진다 */
    memset(sbuf, ' ', sizeof(sbuf));

    len_to_copy = min(sizeof(sbuf), len);
    if (copy_from_user(sbuf, buff, len_to_copy))
        return -EFAULT;

    /* 다른 쪽 LCD에 쓰는 중이면 끝날 때까지 기다린다 */
    if (down_interruptible(&lcd_semaphore))
        return -ERESTARTSYS;

    /* Cursor to pos 0x00 IR(1000 0000) */
    send_cmd(0x80, e_pin);
    msleep(1);

    /* Write upper 16 chars */
    for (i = 0; i < 16; i++) {
        send_data(sbuf[i], e_pin);
    }

    /* Cursor to pos 0x40 IR(1100 0000) */
    send_cmd(0xC0, e_pin);
    msleep(1);

    /* Write lower 16 chars */
    for (i = 16; i < 32; i++) {
        send_data(sbuf[i], e_pin);
    }

    up(&lcd_semaphore);

    return len;
}

static long lcd_ioctl(struct file *filp, unsigned int cmd, unsigned long data) {
    int e_pin = e_gpio[iminor(file_inode(filp))];

    switch (cmd) {
        case LCD_CLEAR:
            if (down_interruptible(&lcd_semaphore))
                return -ERESTARTSYS;

            /* Clear display IR(0000 0001) */
            send_cmd(0x01, e_pin);
            msleep(2);

            up(&lcd_semaphore);
            break;
        default:
            return -EINVAL;
    }

    return 0;
}

/* e_pin에 연결된 LCD 하나를 초기화한다 */
static void __lcd_init(int e_pin) {
    msleep(10);

    /* function set: force 8bits mode by sending high 4bits 0011 */
    send_cmd(0x03, e_pin);
    msleep(10);

    /* function set: switch to 4bits mode by sending 0010 */
    send_cmd(0x02, e_pin);
    msleep(10);

    /* function set: 4bits mode, 2lines, 5x8 */
    send_cmd(0x28, e_pin);

    /* display control: display on, cursor off, blink off */
    send_cmd(0x0C, e_pin);

    /* entry mode set: increment cursor, no display shift */
    send_cmd(0x06, e_pin);

    /* clear display */
    send_cmd(0x01, e_pin);
    msleep(2);

    /* return home */
    send_cmd(0x02, e_pin);
    msleep(2);
}

static int __init lcd_init(void) {
    int i;

    /* GPIO address mapping */
    gpfsel0 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x00, 4);
    gpfsel1 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x04, 4);
    gpfsel2 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x08, 4);
    gpset0 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x1C, 4);
    gpclr0 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x28, 4);

    /* 출력으로 바꾸기 전에 핀의 출력값을 LOW로 맞춰 둔다 */
    *gpclr0 = (0x1 << E1_GPIO) | (0x1 << E2_GPIO) | (0x1 << RS_GPIO);
    *gpclr0 = (0x1 << D4_GPIO) | (0x1 << D5_GPIO) | (0x1 << D6_GPIO) | (0x1 << D7_GPIO);

    /* FSEL set to OUTPUT(001): E2(3), RS(16), E1(22), D6(23), D5(24), D4(25), D7(26) */
    *gpfsel0 = (*gpfsel0 & ~(0x7 << 9)) | (0x1 << 9);
    *gpfsel1 = (*gpfsel1 & ~(0x7 << 18)) | (0x1 << 18);
    *gpfsel2 = (*gpfsel2 & ~(0x7 << 6)) | (0x1 << 6);
    *gpfsel2 = (*gpfsel2 & ~(0x7 << 9)) | (0x1 << 9);
    *gpfsel2 = (*gpfsel2 & ~(0x7 << 12)) | (0x1 << 12);
    *gpfsel2 = (*gpfsel2 & ~(0x7 << 15)) | (0x1 << 15);
    *gpfsel2 = (*gpfsel2 & ~(0x7 << 18)) | (0x1 << 18);

    /* 자물쇠 준비: 숫자 1에서 시작 */
    sema_init(&lcd_semaphore, 1);

    /* 두 LCD를 차례로 초기화한다 */
    for (i = 0; i < LCD_COUNT; i++) {
        __lcd_init(e_gpio[i]);
    }

    /* device file creation code */
    major = register_chrdev(0, DEVICE_NAME, &lcd_fops);
    if (major < 0) {
        pr_info("Registering lcd device failed with %d\n", major);

        iounmap(gpfsel0);
        iounmap(gpfsel1);
        iounmap(gpfsel2);
        iounmap(gpset0);
        iounmap(gpclr0);
        return major;
    }
    pr_info("This device was assigned major number %d\n", major);

    cls = class_create(DEVICE_NAME);

    /* minor 0 -> /dev/lcd0, minor 1 -> /dev/lcd1 */
    for (i = 0; i < LCD_COUNT; i++) {
        device_create(cls, NULL, MKDEV(major, i), NULL, "%s%d", DEVICE_NAME, i);
        pr_info("Device created on /dev/%s%d \n", DEVICE_NAME, i);
    }

    return 0;
}

static void __exit lcd_exit(void) {
    int i;

    /* device release code */
    for (i = 0; i < LCD_COUNT; i++) {
        device_destroy(cls, MKDEV(major, i));
    }
    class_destroy(cls);

    /* unregister the device */
    unregister_chrdev(major, DEVICE_NAME);

    /* gpio code */
    iounmap(gpfsel0);
    iounmap(gpfsel1);
    iounmap(gpfsel2);
    iounmap(gpset0);
    iounmap(gpclr0);
}

module_init(lcd_init);
module_exit(lcd_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("HD44780 character LCD driver for two LCDs (4-bit mode)");