# Makefile cho sbpipe.ko (danh sach object nam trong file Kbuild)
#   make                    -> ban dung
#   make W=1                -> bat them canh bao cua kbuild
#   make SBPIPE_BUG=1       -> ban bo lock (chi de kiem chung bo test)
#   make SBPIPE_BUG=2       -> ban ngu khi giu lock (chi de kiem chung bo test)
KDIR ?= /lib/modules/$(shell uname -r)/build
SBPIPE_BUG ?= 0

# Dung dung compiler da build kernel (Ubuntu: x86_64-linux-gnu-gcc), neu khong
# kbuild in "warning: the compiler differs from the one used to build the kernel"
KCC := $(shell sed -n 's/^CONFIG_CC_VERSION_TEXT="\{0,1\}\([^ "]*\) .*/\1/p' \
	"$(KDIR)/include/config/auto.conf" 2>/dev/null)
ifneq ($(KCC),)
ifneq ($(shell command -v $(KCC) 2>/dev/null),)
KMAKE_CC := CC=$(KCC)
endif
endif

.PHONY: all clean
all:
	$(MAKE) -C "$(KDIR)" M="$(CURDIR)" $(KMAKE_CC) SBPIPE_BUG=$(SBPIPE_BUG) modules

clean:
	$(MAKE) -C "$(KDIR)" M="$(CURDIR)" clean
