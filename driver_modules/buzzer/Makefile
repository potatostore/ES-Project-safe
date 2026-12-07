CC = $(CROSS_COMPILE)gcc
LD = $(CROSS_COMPILE)ld
KDIR = /home/yeop/linux
PWD = $(CURDIR)

obj-m = Buzzer.o

all:
        make -C $(KDIR) M=$(PWD) modules

clean:
        make -C $(KDIR) M=$(PWD) clean