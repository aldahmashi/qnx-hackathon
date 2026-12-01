# Top-level build for all QNX programs in apps/.
#
#   source scripts/env.sh        # once per terminal: loads the QNX tools
#   make                         # build every app for QEMU (x86_64)
#   make ARCH=aarch64le          # build for Raspberry Pi instead
#   make deploy                  # copy built programs to the QNX target
#   make run APP=hello           # run one program on the QNX target
#   make clean

ARCH ?= x86_64
APPS := $(notdir $(patsubst %/Makefile,%,$(wildcard apps/*/Makefile)))

.PHONY: all clean deploy run help $(APPS)

all: $(APPS)

$(APPS):
	$(MAKE) -C apps/$@ ARCH=$(ARCH)

clean:
	rm -rf build

deploy: all
	scripts/deploy.sh $(ARCH)

run:
	@test -n "$(APP)" || { echo "Usage: make run APP=<name> [ARGS='...']"; exit 1; }
	scripts/run.sh $(APP) $(ARGS)

help:
	@sed -n '3,9p' Makefile
	@echo "Apps: $(APPS)"
