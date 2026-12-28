#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/../../../.."
root=$(mktemp -d "${TMPDIR:-/tmp}/rl-teak.XXXXXXXX")
trap 'rm -rf "$root"' EXIT
export RELIFT_NDS_TEAK_FIXTURE=$root/out
cargo test --locked -p relift-nds-stage compile_an_embedded_mailbox_program_once_for_reset
make -C runtime -f Makefile -f - BUILD="$root/build" TEAK="$root/out" "$root/build/nds_tests" <<'MAKE'
$(NDS_TESTS): $(BUILD)/teak.o $(BUILD)/image.o
$(BUILD)/teak.o: ../guests/nds/stage/tests/teak.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS_BASE) $(NDS_INC) $(RUNNER_INC) $(CFLAGS) -Iguests/nds/tests -c $< -o $@
$(BUILD)/image.o:
	@mkdir -p $(BUILD)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) -D_GNU_SOURCE -std=c11 $(NDS_INC) -r -nostdlib $(TEAK)/teak_0/*.c $(TEAK)/teak_images.c -o $@
MAKE
"$root/build/nds_tests"
