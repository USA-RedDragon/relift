#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/../../../.."
root=$1
title=$2
shift 2
make -s -C runtime -j3 -f Makefile -f - BUILD="$root/build" TEAK="$root" TITLE="$title" SOURCES="$*" "$root/build/nds_run_tests" <<'MAKE'
$(NDSR_TESTS): $(BUILD)/teak.o $(BUILD)/image.o $(BUILD)/obj/guests/nds/tests/ndst.o
$(BUILD)/teak.o: ../guests/nds/stage/tests/teak.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS_BASE) $(NDSR_INC) $(RUNNER_INC) $(CFLAGS) -DTITLE_$(TITLE) -Iguests/nds/tests -c $< -o $@
$(BUILD)/image.o:
	@mkdir -p $(BUILD)
	cd "$(TEAK)" && $(CC) $(TARGET_FLAGS) $(CPU_FLAGS) -D_GNU_SOURCE -std=c11 $(addprefix -I$(CURDIR)/,$(patsubst -I%,%,$(filter -I%,$(NDSR_INC)))) -Dmain=teak_entry -Drl_nds_main=teak_start -r -nostdlib $(SOURCES) -o $@
MAKE
"$root/build/nds_run_tests"
