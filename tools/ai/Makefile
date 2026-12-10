# Train the earthquake-vs-road classifier on the host (plain gcc, no ML libraries).
#   make -C tools/ai          -> common/libquakestop/qs_ai_weights.h + evidence/ai_report.txt
ROOT := ../..
LIB  := $(ROOT)/common/libquakestop
OUT  := $(ROOT)/build/host

CFLAGS := -std=gnu11 -Wall -Wextra -O2 -I$(ROOT)/common -I$(LIB)

.PHONY: train synth
train: $(OUT)/train
	$(OUT)/train $(ROOT)

synth: $(OUT)/synth_event

$(OUT)/synth_event: synth_event.c $(LIB)/qs_synth.c $(LIB)/qs_lib.h
	@mkdir -p $(OUT)
	gcc $(CFLAGS) -o $@ synth_event.c $(LIB)/qs_synth.c -lm

$(OUT)/train: train.c $(LIB)/qs_ai_features.c $(LIB)/qs_synth.c $(LIB)/qs_ai_model.c $(LIB)/qs_lib.h
	@mkdir -p $(OUT)
	gcc $(CFLAGS) -o $@ train.c $(LIB)/qs_ai_features.c $(LIB)/qs_synth.c $(LIB)/qs_ai_model.c -lm
