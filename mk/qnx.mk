# Shared build rules for every QNX program in apps/.
#
# An app's Makefile only needs:
#     include ../../mk/qnx.mk
# Optional, before the include:
#     LDLIBS  += -lsomething     # extra libraries
#     CFLAGS  += -DSOMETHING      # extra C flags (CXXFLAGS for C++)
#
# Sources: every *.c / *.cpp in the app folder and in its src/ subfolder.
# Output:  build/<arch>/bin/<app-name>

ROOT   := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
ARCH   ?= x86_64
APP    ?= $(notdir $(CURDIR))

ifeq ($(ARCH),x86_64)
  VARIANT := gcc_ntox86_64
else ifeq ($(ARCH),aarch64le)
  VARIANT := gcc_ntoaarch64le
else
  $(error Unsupported ARCH=$(ARCH). Use x86_64 (QEMU) or aarch64le (Raspberry Pi))
endif

ifeq ($(QNX_HOST),)
  $(error QNX tools not loaded. Run:  source scripts/env.sh)
endif

CC  := qcc -V$(VARIANT)
CXX := q++ -V$(VARIANT)

COMMON_FLAGS := -Wall -Wextra -O2 -g -MMD -MP -I$(ROOT)/include -I$(ROOT)/common
CFLAGS   += -std=gnu11 $(COMMON_FLAGS)
CXXFLAGS += -std=gnu++17 $(COMMON_FLAGS)

BUILD  := $(ROOT)/build/$(ARCH)
OBJDIR := $(BUILD)/obj/$(APP)
BIN    := $(BUILD)/bin/$(APP)

SRCS_C   := $(wildcard *.c src/*.c)
SRCS_CXX := $(wildcard *.cpp src/*.cpp)
OBJS     := $(SRCS_C:%.c=$(OBJDIR)/%.o) $(SRCS_CXX:%.cpp=$(OBJDIR)/%.o)

# Link with q++ if there is any C++ source, otherwise with qcc.
LINK := $(if $(SRCS_CXX),$(CXX),$(CC))

.PHONY: all clean
all: $(BIN)

$(BIN): $(OBJS)
	@mkdir -p $(dir $@)
	$(LINK) -o $@ $^ $(LDFLAGS) $(LDLIBS)
	@echo "Built $@ ($(ARCH))"

$(OBJDIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(OBJDIR)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

clean:
	rm -rf $(OBJDIR) $(BIN)

-include $(OBJS:.o=.d)
