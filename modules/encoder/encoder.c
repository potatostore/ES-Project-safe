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

#define DEVICE_NAME "encoder"

#define GPIO_BASE_ADDR 0xFE200000           /* For RPI 4B */
#define GPIO_INTC_NAME "brcm,bcm2711-gpio"  /* For RPI 4B */

#define CLK_GPIO 5    /* 회전 신호 CLK */
#define DT_GPIO 6     /* 회전 신호 DT */
#define SW_GPIO 13    /* 축을 누르는 버튼 */

/* read()가 돌려주는 이벤트 번호 */
#define ENC_CW 1      /* 시계 방향으로 한 칸 (+1) */
#define ENC_CCW 2     /* 반시계 방향으로 한 칸 (-1) */
#define ENC_PUSH 3    /* 축을 누름 */

#define SW_DEBOUNCE_MS 50
#define BUF_SIZE 64

/* CLK, DT 중 하나만 LOW일 때 어느 쪽이 LOW인지 */
#define ROT_NONE 0
#define ROT_CLK_LOW 1
#define ROT_DT_LOW 2

static int major;
static struct class *cls;

/* Mapped irq num */
static int gpio_virq = -1;

/* Covers GPIO pin 5, 6, 13 */
static volatile uint32_t *gpsel0;   /* GPIO5, GPIO6의 모드 */
static volatile uint32_t *gpsel1;   /* GPIO13의 모드 */
static volatile uint32_t *gplev0;   /* 핀의 현재 값 */
static volatile uint32_t *gpeds0;
static volatile uint32_t *gpren0;   /* 상승 에지 감지 */
static volatile uint32_t *gpfen0;   /* 하강 에지 감지 */

/* Encoder event wait queue: 값 = 링 버퍼에 쌓인 이벤트 수 */
static struct semaphore my_semaphore;

/*
 * 이벤트 번호를 쌓아 두는 링 버퍼.
 * ring_head는 인터럽트 핸들러만, ring_tail은 read()만 바꾼다.
 */
static uint8_t ring[BUF_SIZE];
static int ring_head;   /* 다음에 넣을 자리 */
static int ring_tail;   /* 다음에 꺼낼 자리 */

/*
 * 회전 상태. 가만히 있을 때는 CLK, DT 둘 다 HIGH이고,
 * 한 칸 돌리면 한쪽이 먼저 LOW -> 둘 다 LOW -> 다른 쪽만 LOW -> 둘 다 HIGH 순서로 바뀐다.
 */
static int rot_first;   /* 돌리기 시작할 때 먼저 LOW가 된 쪽 */
static int rot_last;    /* 가장 최근에 혼자 LOW였던 쪽 */
static int rot_mid;     /* 둘 다 LOW인 지점을 지났으면 1 */

/* 축 버튼 상태 */
static int sw_down;                 /* 눌려 있으면 1 */
static unsigned long sw_changed;    /* 상태가 마지막으로 바뀐 시각 */

static int encoder_open(struct inode *, struct file *);
static int encoder_release(struct inode *, struct file *);
static ssize_t encoder_read(struct file *, char __user *, size_t, loff_t *);

static struct file_operations encoder_fops = {
    .owner = THIS_MODULE,
    .open = encoder_open,
    .release = encoder_release,
    .read = encoder_read,
};

static int encoder_open(struct inode *inode, struct file *file) {
    pr_info("Device driver %s is opened.\n", DEVICE_NAME);
    return 0;
}

static int encoder_release(struct inode *inode, struct file *file) {
    pr_info("Device driver %s is closing.\n", DEVICE_NAME);
    return 0;
}

static ssize_t encoder_read(struct file *filp, char __user *buff, size_t len, loff_t *off) {
    uint8_t ev;

    if (len < 1)
        return -EINVAL;

    /* wait for irq handler to wake this up */
    if (down_interruptible(&my_semaphore))
        return -ERESTARTSYS;

    /* 링 버퍼에서 가장 먼저 들어온 이벤트를 꺼낸다 */
    ev = ring[ring_tail];
    ring_tail = (ring_tail + 1) % BUF_SIZE;

    if (copy_to_user(buff, &ev, 1))
        return -EFAULT;

    return 1;
}

/* 이벤트 하나를 링 버퍼에 넣고, 세마포어를 올려 read()를 깨운다 */
static void put_event(uint8_t ev) {
    int next = (ring_head + 1) % BUF_SIZE;

    /* 링 버퍼가 가득 찼으면 버린다 */
    if (next == ring_tail)
        return;

    ring[ring_head] = ev;
    ring_head = next;
    up(&my_semaphore);
}

/* CLK, DT의 지금 값을 보고, 한 칸을 끝까지 돌렸으면 이벤트를 만든다 */
static void rotation_changed(int clk, int dt) {
    int low;

    if (clk && dt) {
        /*
         * 둘 다 HIGH: 쉬는 자리로 돌아왔다.
         * 가운데(둘 다 LOW)를 지났고, 들어간 쪽과 나온 쪽이 다르면 한 칸을 다 돌린 것이다.
         * 들어간 쪽과 나온 쪽이 같으면 돌리다 만 것이라 세지 않는다.
         */
        if (rot_mid && rot_first != ROT_NONE && rot_first != rot_last) {
            if (rot_first == ROT_CLK_LOW)
                put_event(ENC_CW);
            else
                put_event(ENC_CCW);
        }

        rot_first = ROT_NONE;
        rot_last = ROT_NONE;
        rot_mid = 0;
    } else if (!clk && !dt) {
        /* 둘 다 LOW: 한 칸의 가운데 */
        rot_mid = 1;
    } else {
        /* 한쪽만 LOW */
        low = clk ? ROT_DT_LOW : ROT_CLK_LOW;

        /* 쉬는 자리에서 막 벗어난 것이면 어느 쪽이 먼저였는지 적어 둔다 */
        if (rot_first == ROT_NONE && !rot_mid)
            rot_first = low;

        rot_last = low;
    }
}

/* SW의 지금 값을 보고, 새로 눌린 것이면 이벤트를 만든다. sw: 1 = HIGH, 0 = LOW(눌림) */
static void switch_changed(int sw) {
    unsigned long now = jiffies;
    int down = !sw;

    /* 눌림/안 눌림 상태가 그대로면 할 일이 없다 */
    if (down == sw_down)
        return;

    /*
     * 안 눌림 -> 눌림으로 바뀌었을 때만 센다.
     * 직전 변화에서 0.05초가 안 지났으면 접점 떨림이라 세지 않는다.
     */
    if (down && !time_before(now, sw_changed + msecs_to_jiffies(SW_DEBOUNCE_MS)))
        put_event(ENC_PUSH);

    sw_down = down;
    sw_changed = now;
}

static irqreturn_t encoder_irq_handler(int irq, void *dev) {
    uint32_t events, levels;

    /* GPIO5, GPIO6, GPIO13에서 생긴 이벤트만 본다 */
    events = *gpeds0 & ((0x1 << CLK_GPIO) | (0x1 << DT_GPIO) | (0x1 << SW_GPIO));
    if (!events)
        return IRQ_NONE;    /* 우리 핀이 아니다 (같은 선을 쓰는 다른 드라이버의 것) */

    /*
     * clear event status to prevent this handler
     * from being called again. bit is cleared by writing a '1'
     * to the relevant bit
     */
    *gpeds0 = events;

    /* 이벤트를 지운 다음에 핀 값을 읽는다. 그 뒤에 또 바뀌면 핸들러가 다시 불린다 */
    levels = *gplev0;

    if (events & ((0x1 << CLK_GPIO) | (0x1 << DT_GPIO)))
        rotation_changed((levels >> CLK_GPIO) & 0x1, (levels >> DT_GPIO) & 0x1);
    if (events & (0x1 << SW_GPIO))
        switch_changed((levels >> SW_GPIO) & 0x1);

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
     * 버튼 드라이버도 같은 선에 핸들러를 등록하므로 둘 다 이 플래그가 필요하다.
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

static int __init encoder_init(void) {
    /* device file creation code */
    major = register_chrdev(0, DEVICE_NAME, &encoder_fops);
    if (major < 0) {
        pr_info("Registering encoder device failed with %d\n", major);
        return major;
    }
    pr_info("This device was assigned major number %d\n", major);
    cls = class_create(DEVICE_NAME);

    device_create(cls, NULL, MKDEV(major, 0), NULL, DEVICE_NAME);

    pr_info("Device created on /dev/%s \n", DEVICE_NAME);

    /* gpio remap */
    gpsel0 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x00, 4);
    gpsel1 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x04, 4);
    gplev0 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x34, 4);
    gpeds0 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x40, 4);
    gpren0 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x4C, 4);
    gpfen0 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x58, 4);

    /* GPIO5, GPIO6, GPIO13 set to INPUT */
    *gpsel0 = (*gpsel0) & ~(0x7 << 15);
    *gpsel0 = (*gpsel0) & ~(0x7 << 18);
    *gpsel1 = (*gpsel1) & ~(0x7 << 9);

    /* GPEDS5, GPEDS6, GPEDS13 clear events */
    *gpeds0 = (0x1 << CLK_GPIO) | (0x1 << DT_GPIO) | (0x1 << SW_GPIO);

    /* IRQ wait queue init */
    sema_init(&my_semaphore, 0);

    /* 지금 축 버튼이 눌려 있는지 읽어 두고, 첫 눌림이 무시되지 않게 시각을 맞춘다 */
    sw_down = !((*gplev0 >> SW_GPIO) & 0x1);
    sw_changed = jiffies - msecs_to_jiffies(SW_DEBOUNCE_MS);

    /* GPIO IRQ register handler */
    gpio_virq = register_handler_gpio(encoder_irq_handler, "encoder_irq");
    if (gpio_virq < 0) {
        pr_err("module cannot be initialized");

        iounmap(gpsel0);
        iounmap(gpsel1);
        iounmap(gplev0);
        iounmap(gpeds0);
        iounmap(gpren0);
        iounmap(gpfen0);

        /* device release code */
        device_destroy(cls, MKDEV(major, 0));
        class_destroy(cls);

        /* unregister the device */
        unregister_chrdev(major, DEVICE_NAME);
        return -EINVAL;
    }

    /* 세 핀 모두 상승 에지와 하강 에지를 둘 다 감지한다 */
    *gpren0 |= (0x1 << CLK_GPIO) | (0x1 << DT_GPIO) | (0x1 << SW_GPIO);
    *gpfen0 |= (0x1 << CLK_GPIO) | (0x1 << DT_GPIO) | (0x1 << SW_GPIO);

    return 0;
}

static void __exit encoder_exit(void) {
    /* 에지 감지를 끈다 */
    *gpren0 &= ~((0x1 << CLK_GPIO) | (0x1 << DT_GPIO) | (0x1 << SW_GPIO));
    *gpfen0 &= ~((0x1 << CLK_GPIO) | (0x1 << DT_GPIO) | (0x1 << SW_GPIO));

    /* unregister virq and handler */
    unregister_handler_gpio(gpio_virq);

    /* device release code */
    device_destroy(cls, MKDEV(major, 0));
    class_destroy(cls);

    /* unregister the device */
    unregister_chrdev(major, DEVICE_NAME);

    /* gpio code */
    iounmap(gpsel0);
    iounmap(gpsel1);
    iounmap(gplev0);
    iounmap(gpeds0);
    iounmap(gpren0);
    iounmap(gpfen0);
}

module_init(encoder_init);
module_exit(encoder_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Interrupt-based rotary encoder driver (GPIO5, GPIO6, GPIO13)");