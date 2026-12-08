#include <linux/cdev.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/printk.h>
#include <linux/semaphore.h>
#include <linux/types.h>
#include <linux/uaccess.h>

#include <asm/io.h>

#define DEVICE_NAME "button"

#define GPIO_BASE_ADDR 0xFE200000           /* For RPI 4B */
#define GPIO_INTC_NAME "brcm,bcm2711-gpio"  /* For RPI 4B */

#define START_GPIO 19   /* 시작·재잠금 버튼 */
#define ADULT_GPIO 20   /* 어른용 버튼 */

/* read()가 돌려주는 버튼 번호 */
#define BTN_START 1
#define BTN_ADULT 2

#define DEBOUNCE_MS 200
#define BUF_SIZE 16

static int major;
static struct class *cls;

/* Mapped irq num */
static int gpio_virq = -1;

/* Covers GPIO pin 19, 20 */
static volatile uint32_t *gpsel1;   /* GPIO19의 모드 */
static volatile uint32_t *gpsel2;   /* GPIO20의 모드 */
static volatile uint32_t *gpfen0;
static volatile uint32_t *gpeds0;

/* Button event wait queue: 값 = 링 버퍼에 쌓인 눌림 수 */
static struct semaphore my_semaphore;

/*
 * 눌린 버튼 번호를 쌓아 두는 링 버퍼.
 * ring_head는 인터럽트 핸들러만, ring_tail은 read()만 바꾼다.
 */
static uint8_t ring[BUF_SIZE];
static int ring_head;   /* 다음에 넣을 자리 */
static int ring_tail;   /* 다음에 꺼낼 자리 */

/* 버튼별 마지막 인터럽트 시각 (0 = 시작, 1 = 어른용) */
static unsigned long last_irq[2];

static int button_open(struct inode *, struct file *);
static int button_release(struct inode *, struct file *);
static ssize_t button_read(struct file *, char __user *, size_t, loff_t *);

static struct file_operations button_fops = {
    .owner = THIS_MODULE,
    .open = button_open,
    .release = button_release,
    .read = button_read,
};

static int button_open(struct inode *inode, struct file *file) {
    pr_info("Device driver %s is opened.\n", DEVICE_NAME);
    return 0;
}

static int button_release(struct inode *inode, struct file *file) {
    pr_info("Device driver %s is closing.\n", DEVICE_NAME);
    return 0;
}

static ssize_t button_read(struct file *filp, char __user *buff, size_t len, loff_t *off) {
    uint8_t btn;

    if (len < 1)
        return -EINVAL;

    /* wait for irq handler to wake this up */
    if (down_interruptible(&my_semaphore))
        return -ERESTARTSYS;

    /* 링 버퍼에서 가장 먼저 들어온 번호를 꺼낸다 */
    btn = ring[ring_tail];
    ring_tail = (ring_tail + 1) % BUF_SIZE;

    if (copy_to_user(buff, &btn, 1))
        return -EFAULT;

    return 1;
}

/* 버튼 하나의 눌림 처리. idx: 0 = 시작, 1 = 어른용 */
static void button_pressed(int idx, uint8_t btn) {
    unsigned long now = jiffies;
    unsigned long previous = last_irq[idx];
    int next = (ring_head + 1) % BUF_SIZE;

    last_irq[idx] = now;

    /* 직전 인터럽트로부터 0.2초 이내라면 무시 (접점 떨림) */
    if (time_before(now, previous + msecs_to_jiffies(DEBOUNCE_MS)))
        return;

    /* 링 버퍼가 가득 찼으면 버린다 */
    if (next == ring_tail)
        return;

    pr_info("button %d press detected\n", btn);

    /* 번호를 넣고, 세마포어를 올려 read()를 깨운다 */
    ring[ring_head] = btn;
    ring_head = next;
    up(&my_semaphore);
}

static irqreturn_t button_irq_handler(int irq, void *dev) {
    uint32_t events;

    /* GPIO19, GPIO20에서 생긴 이벤트만 본다 */
    events = *gpeds0 & ((0x1 << START_GPIO) | (0x1 << ADULT_GPIO));
    if (!events)
        return IRQ_NONE;    /* 우리 버튼이 아니다 (같은 선을 쓰는 다른 드라이버의 것) */

    /*
     * clear event status to prevent this handler
     * from being called again. bit is cleared by writing a '1'
     * to the relevant bit
     */
    *gpeds0 = events;

    if (events & (0x1 << START_GPIO))
        button_pressed(0, BTN_START);
    if (events & (0x1 << ADULT_GPIO))
        button_pressed(1, BTN_ADULT);

    return IRQ_HANDLED;
}

static int register_handler_gpio(irqreturn_t (*handler)(int, void *), char *handler_name) {
    int ret, virq;
    struct device_node *gpio_node;

    gpio_node = of_find_compatible_node(NULL, NULL, GPIO_INTC_NAME);
    if (!gpio_node) {
        pr_err("failed to find %s node!\n", GPIO_INTC_NAME);
        return -ENODEV;
    }

    virq = of_irq_get(gpio_node, 0);
    if (virq <= 0) {
        pr_err("failed to map GPIO Bank 0 irq\n");
        return -EINVAL;
    } else {
        pr_info("GPIO Bank 0 virq mapped to: %d\n", virq);
    }

    /*
     * IRQF_SHARED: GPIO 0~27은 인터럽트 선 하나를 같이 쓴다.
     * 엔코더 드라이버도 같은 선에 핸들러를 등록하므로 둘 다 이 플래그가 필요하다.
     */
    ret = request_irq(virq, handler, IRQF_SHARED, handler_name, &my_semaphore);
    if (ret) {
        pr_err("Error %d register irq %d\n", ret, virq);
        return -EINVAL;
    }

    return virq;
}

static void unregister_handler_gpio(int virq) {
    /* GPIO IRQ disable */
    free_irq(virq, &my_semaphore);
}

static int __init button_init(void) {
    /* device file creation code */
    major = register_chrdev(0, DEVICE_NAME, &button_fops);
    if (major < 0) {
        pr_info("Registering button device failed with %d\n", major);
        return major;
    }
    pr_info("This device was assigned major number %d\n", major);
    cls = class_create(DEVICE_NAME);

    device_create(cls, NULL, MKDEV(major, 0), NULL, DEVICE_NAME);

    pr_info("Device created on /dev/%s \n", DEVICE_NAME);

    /* gpio remap */
    gpsel1 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x04, 4);
    gpsel2 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x08, 4);
    gpfen0 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x58, 4);
    gpeds0 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x40, 4);

    /* GPIO19, GPIO20 set to INPUT */
    *gpsel1 = (*gpsel1) & ~(0x7 << 27);
    *gpsel2 = (*gpsel2) & ~(0x7 << 0);

    /* GPEDS19, GPEDS20 clear events */
    *gpeds0 = (0x1 << START_GPIO) | (0x1 << ADULT_GPIO);

    /* IRQ wait queue init */
    sema_init(&my_semaphore, 0);
    last_irq[0] = jiffies - msecs_to_jiffies(DEBOUNCE_MS);
    last_irq[1] = last_irq[0];

    /* GPIO IRQ register handler */
    gpio_virq = register_handler_gpio(button_irq_handler, "button_irq");
    if (gpio_virq < 0) {
        pr_err("module cannot be initialized");

        iounmap(gpsel1);
        iounmap(gpsel2);
        iounmap(gpfen0);
        iounmap(gpeds0);

        /* device release code */
        device_destroy(cls, MKDEV(major, 0));
        class_destroy(cls);

        /* unregister the device */
        unregister_chrdev(major, DEVICE_NAME);
        return -EINVAL;
    }

    /* GPFEN19, GPFEN20 set: 하강 에지 감지 시작 */
    *gpfen0 |= (0x1 << START_GPIO) | (0x1 << ADULT_GPIO);

    return 0;
}

static void __exit button_exit(void) {
    /* 하강 에지 감지를 끈다 */
    *gpfen0 &= ~((0x1 << START_GPIO) | (0x1 << ADULT_GPIO));

    /* unregister virq and handler */
    unregister_handler_gpio(gpio_virq);

    /* device release code */
    device_destroy(cls, MKDEV(major, 0));
    class_destroy(cls);

    /* unregister the device */
    unregister_chrdev(major, DEVICE_NAME);

    /* gpio code */
    iounmap(gpsel1);
    iounmap(gpsel2);
    iounmap(gpfen0);
    iounmap(gpeds0);
}

module_init(button_init);
module_exit(button_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Interrupt-based push button driver (GPIO19, GPIO20)");