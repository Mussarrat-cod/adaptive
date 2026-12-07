obj-m += adaptive_sched.o

KDIR ?= /lib/modules/$(shell uname -r)/build
CC_USER ?= gcc

.PHONY: all module tools clean

all: module tools

module:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules

tools: lat hog

lat: lat.c
	$(CC_USER) -O2 -Wall -o $@ $<

hog: hog.c
	$(CC_USER) -O2 -Wall -o $@ $<

clean:
	-$(MAKE) -C $(KDIR) M=$(CURDIR) clean
	rm -f lat hog
