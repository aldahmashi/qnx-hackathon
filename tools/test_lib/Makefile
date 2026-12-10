# Host unit tests for common/libquakestop (plain gcc on Ubuntu, no QNX tools needed).
#   make -C tools/test_lib
ROOT := ../..
LIB  := $(ROOT)/common/libquakestop
OUT  := $(ROOT)/build/host

CFLAGS := -std=gnu11 -Wall -Wextra -O2 -g -I$(ROOT)/common -I$(LIB)

.PHONY: test clean
test: $(OUT)/test_core
	$(OUT)/test_core

$(OUT)/test_core: test_core.c $(wildcard $(LIB)/*.c) $(wildcard $(LIB)/*.h) $(ROOT)/common/quakestop.h
	@mkdir -p $(OUT)
	gcc $(CFLAGS) -o $@ test_core.c $(wildcard $(LIB)/*.c) -lm

clean:
	rm -f $(OUT)/test_core
