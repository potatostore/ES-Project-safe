#include <linux/cdev.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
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

/* 버튼 두 개: 0 = 시작, 1 = 어른용 */
static const int btn_gpio[2] = { START_GPIO, ADULT_GPIO };
static const uint8_t btn_code[2] = { BTN_START, BTN_ADULT };

/* 핀마다 받은 인터럽트 번호. -1 = 아직 없음 */
static int btn_virq[2] = { -1, -1 };

/* Covers GPIO pin 19, 20 */
static volatile uint32_t *gpsel1;   /* GPIO19의 모드 */
static volatile uint32_t *gpsel2;   /* GPIO20의 모드 */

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

/*
 * 핀 하나에 인터럽트 하나. dev에는 btn_code[idx]의 주소가 들어 있어서 어느 버튼인지 바로 안다.
 * 이벤트 비트(GPEDS) 지우기는 pinctrl 드라이버가 이 핸들러를 부르기 전에 해 준다.
 */
static irqreturn_t button_irq_handler(int irq, void *dev) {
    int idx = (const uint8_t *)dev - btn_code;

    button_pressed(idx, btn_code[idx]);
    return IRQ_HANDLED;
}

/*
 * GPIO 핀 하나의 인터럽트 번호를 받는다.
 *
 * 예전 방식(of_irq_get(gpio 노드, 0) = GPIO 0~27이 같이 쓰는 뱅크 인터럽트)은
 * pinctrl-bcm2835 드라이버가 체인 핸들러로 이미 쓰고 있어서 request_irq가 -EINVAL을 돌려준다.
 * (insmod의 "Invalid parameters"가 이것)
 * 그래서 pinctrl이 핀마다 나눠 주는 인터럽트를 받는다.
 * 디바이스 트리에서 interrupts = <핀번호 타입>으로 쓰는 것과 같은 방법이다.
 * 타입(하강 에지 등)을 주면 pinctrl이 GPFEN/GPREN도 알아서 켜고 끈다.
 */
static int map_gpio_irq(int pin, unsigned int type) {
    struct device_node *np;
    struct irq_fwspec fwspec = { 0 };
    int virq;

    np = of_find_compatible_node(NULL, NULL, GPIO_INTC_NAME);
    if (!np) {
        pr_err("failed to find %s node!\n", GPIO_INTC_NAME);
        return -ENODEV;
    }

    fwspec.fwnode = of_fwnode_handle(np);
    fwspec.param_count = 2;
    fwspec.param[0] = pin;      /* GPIO 번호 */
    fwspec.param[1] = type;     /* IRQ_TYPE_EDGE_FALLING 등 */

    virq = irq_create_fwspec_mapping(&fwspec);
    of_node_put(np);

    if (virq <= 0) {
        pr_err("GPIO%d: failed to map irq\n", pin);
        return -EINVAL;
    }
    pr_info("GPIO%d mapped to virq %d\n", pin, virq);
    return virq;
}

static void free_button_irqs(void) {
    int i;

    for (i = 0; i < 2; i++) {
        if (btn_virq[i] > 0)
            free_irq(btn_virq[i], (void *)&btn_code[i]);
        btn_virq[i] = -1;
    }
}

/* 두 버튼 모두 하강 에지(눌림)에서 인터럽트를 받는다 */
static int request_button_irqs(void) {
    static const char *names[2] = { "button_start", "button_adult" };
    int i, virq, ret;

    for (i = 0; i < 2; i++) {
        virq = map_gpio_irq(btn_gpio[i], IRQ_TYPE_EDGE_FALLING);
        if (virq < 0) {
            free_button_irqs();
            return virq;
        }

        ret = request_irq(virq, button_irq_handler, IRQF_TRIGGER_FALLING, names[i], (void *)&btn_code[i]);
        if (ret) {
            pr_err("Error %d register irq %d (GPIO%d)\n", ret, virq, btn_gpio[i]);
            free_button_irqs();
            return ret;
        }
        btn_virq[i] = virq;
    }
    return 0;
}

static int __init button_init(void) {
    int ret;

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

    /* GPIO19, GPIO20 set to INPUT */
    *gpsel1 = (*gpsel1) & ~(0x7 << 27);
    *gpsel2 = (*gpsel2) & ~(0x7 << 0);

    /* IRQ wait queue init */
    sema_init(&my_semaphore, 0);
    last_irq[0] = jiffies - msecs_to_jiffies(DEBOUNCE_MS);
    last_irq[1] = last_irq[0];

    /* GPIO IRQ register handler (핀마다 하나, 에지 감지는 pinctrl이 켠다) */
    ret = request_button_irqs();
    if (ret) {
        pr_err("module cannot be initialized (%d)\n", ret);

        iounmap(gpsel1);
        iounmap(gpsel2);

        /* device release code */
        device_destroy(cls, MKDEV(major, 0));
        class_destroy(cls);

        /* unregister the device */
        unregister_chrdev(major, DEVICE_NAME);
        return ret;
    }

    return 0;
}

static void __exit button_exit(void) {
    /* 인터럽트를 돌려준다. 에지 감지는 pinctrl이 끈다 */
    free_button_irqs();

    /* device release code */
    device_destroy(cls, MKDEV(major, 0));
    class_destroy(cls);

    /* unregister the device */
    unregister_chrdev(major, DEVICE_NAME);

    /* gpio code */
    iounmap(gpsel1);
    iounmap(gpsel2);
}

module_init(button_init);
module_exit(button_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Interrupt-based push button driver (GPIO19, GPIO20)");