CC = $(CROSS_COMPILE)gcc
LD = $(CROSS_COMPILE)ld
KDIR := /home/acb/linux

obj-m := encoder.o

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean