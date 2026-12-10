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

/* 핀 세 개: 0 = CLK, 1 = DT, 2 = SW */
#define NUM_PINS 3
static const int enc_gpio[NUM_PINS] = { CLK_GPIO, DT_GPIO, SW_GPIO };

/* 핀마다 받은 인터럽트 번호. -1 = 아직 없음 */
static int enc_virq[NUM_PINS] = { -1, -1, -1 };

/* Covers GPIO pin 5, 6, 13 */
static volatile uint32_t *gpsel0;   /* GPIO5, GPIO6의 모드 */
static volatile uint32_t *gpsel1;   /* GPIO13의 모드 */
static volatile uint32_t *gplev0;   /* 핀의 현재 값 */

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

/*
 * 핀 하나에 인터럽트 하나. dev에는 enc_gpio[idx]의 주소가 들어 있어서 어느 핀인지 바로 안다.
 * 이벤트 비트(GPEDS) 지우기는 pinctrl 드라이버가 이 핸들러를 부르기 전에 해 준다.
 * GPIO 0~27의 핀 인터럽트는 한 뱅크 핸들러가 차례로 부르므로 이 핸들러끼리 겹쳐 돌지 않는다.
 */
static irqreturn_t encoder_irq_handler(int irq, void *dev) {
    int idx = (const int *)dev - enc_gpio;
    uint32_t levels = *gplev0;   /* 지금 세 핀의 값 */

    if (idx == 2)
        switch_changed((levels >> SW_GPIO) & 0x1);
    else
        rotation_changed((levels >> CLK_GPIO) & 0x1, (levels >> DT_GPIO) & 0x1);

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
 * 타입(양쪽 에지 등)을 주면 pinctrl이 GPREN/GPFEN도 알아서 켜고 끈다.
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
    fwspec.param[1] = type;     /* IRQ_TYPE_EDGE_BOTH 등 */

    virq = irq_create_fwspec_mapping(&fwspec);
    of_node_put(np);

    if (virq <= 0) {
        pr_err("GPIO%d: failed to map irq\n", pin);
        return -EINVAL;
    }
    pr_info("GPIO%d mapped to virq %d\n", pin, virq);
    return virq;
}

static void free_encoder_irqs(void) {
    int i;

    for (i = 0; i < NUM_PINS; i++) {
        if (enc_virq[i] > 0)
            free_irq(enc_virq[i], (void *)&enc_gpio[i]);
        enc_virq[i] = -1;
    }
}

/* 세 핀 모두 상승 에지와 하강 에지를 둘 다 받는다 */
static int request_encoder_irqs(void) {
    static const char *names[NUM_PINS] = { "encoder_clk", "encoder_dt", "encoder_sw" };
    int i, virq, ret;

    for (i = 0; i < NUM_PINS; i++) {
        virq = map_gpio_irq(enc_gpio[i], IRQ_TYPE_EDGE_BOTH);
        if (virq < 0) {
            free_encoder_irqs();
            return virq;
        }

        ret = request_irq(virq, encoder_irq_handler, IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING,
                          names[i], (void *)&enc_gpio[i]);
        if (ret) {
            pr_err("Error %d register irq %d (GPIO%d)\n", ret, virq, enc_gpio[i]);
            free_encoder_irqs();
            return ret;
        }
        enc_virq[i] = virq;
    }
    return 0;
}

static int __init encoder_init(void) {
    int ret;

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

    /* GPIO5, GPIO6, GPIO13 set to INPUT */
    *gpsel0 = (*gpsel0) & ~(0x7 << 15);
    *gpsel0 = (*gpsel0) & ~(0x7 << 18);
    *gpsel1 = (*gpsel1) & ~(0x7 << 9);

    /* IRQ wait queue init */
    sema_init(&my_semaphore, 0);

    /* 지금 축 버튼이 눌려 있는지 읽어 두고, 첫 눌림이 무시되지 않게 시각을 맞춘다 */
    sw_down = !((*gplev0 >> SW_GPIO) & 0x1);
    sw_changed = jiffies - msecs_to_jiffies(SW_DEBOUNCE_MS);

    /* GPIO IRQ register handler (핀마다 하나, 에지 감지는 pinctrl이 켠다) */
    ret = request_encoder_irqs();
    if (ret) {
        pr_err("module cannot be initialized (%d)\n", ret);

        iounmap(gpsel0);
        iounmap(gpsel1);
        iounmap(gplev0);

        /* device release code */
        device_destroy(cls, MKDEV(major, 0));
        class_destroy(cls);

        /* unregister the device */
        unregister_chrdev(major, DEVICE_NAME);
        return ret;
    }

    return 0;
}

static void __exit encoder_exit(void) {
    /* 인터럽트를 돌려준다. 에지 감지는 pinctrl이 끈다 */
    free_encoder_irqs();

    /* device release code */
    device_destroy(cls, MKDEV(major, 0));
    class_destroy(cls);

    /* unregister the device */
    unregister_chrdev(major, DEVICE_NAME);

    /* gpio code */
    iounmap(gpsel0);
    iounmap(gpsel1);
    iounmap(gplev0);
}

module_init(encoder_init);
module_exit(encoder_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Interrupt-based rotary encoder driver (GPIO5, GPIO6, GPIO13)");