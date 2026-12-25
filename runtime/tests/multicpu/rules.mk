MULTICPU_TESTS := $(BUILD)/multicpu_tests
MULTICPU_TEST_OBJS := $(call obj,tests/multicpu/test_multicpu.c tests/multicpu/side_z80.c tests/multicpu/side_m68k.c tests/multicpu/side_tlcs900h.c)
TESTS += $(MULTICPU_TESTS)
TEST_RUN += $(MULTICPU_TESTS)
all: $(MULTICPU_TESTS)
test: $(MULTICPU_TESTS)

$(call obj,tests/multicpu/test_multicpu.c): $(BUILD)/obj/%.o: %.c tests/multicpu/side.h $(CORE_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CORE_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(call obj,tests/multicpu/side_z80.c): $(BUILD)/obj/%.o: %.c tests/multicpu/side.h $(Z80_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(Z80_INC) $(CFLAGS) -c $< -o $@
$(call obj,tests/multicpu/side_m68k.c): $(BUILD)/obj/%.o: %.c tests/multicpu/side.h $(M68K_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(M68K_INC) $(CFLAGS) -c $< -o $@
$(call obj,tests/multicpu/side_tlcs900h.c): $(BUILD)/obj/%.o: %.c tests/multicpu/side.h $(TLCS900H_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(TLCS900H_INC) $(CFLAGS) -c $< -o $@
$(MULTICPU_TESTS): $(MULTICPU_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(Z80_OBJS) $(M68K_OBJS) $(TLCS900H_OBJS)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $^ -o $@ $(TEST_LDFLAGS) $(LDLIBS) $(test_wrap_ldlibs) $(TEST_SPIRV_LIBS)

.PHONY: test-multicpu
test-multicpu: $(MULTICPU_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(MULTICPU_TESTS))"

NM ?= nm
CPU_LAYER_LIBS := $(ARM64_LIB) $(SM83_LIB) $(Z80_LIB) $(TLCS900H_LIB) $(M68K_LIB) $(SH_LIB) $(X64_LIB) $(ARM32_LIB) $(MIPS_LIB) $(PPC_LIB) $(SPU_LIB) $(RSP_LIB) $(R3000A_LIB) $(R5900_LIB) $(ALLEGREX_LIB) $(MCS48_LIB) $(F8_LIB) $(MOS6502_LIB) $(S1C88_LIB) $(V810_LIB) $(M6809_LIB) $(W65C816_LIB) $(SPC700_LIB) $(CP1610_LIB)
CPU_LAYER_SHARED := rl_rtcode_[a-z]+|rl_call_guest

.PHONY: test-cpu-symbols
test-cpu-symbols: $(CPU_LAYER_LIBS) $(X86_LIB)
	@for h in cpus/*/include/relift/*/abi.h; do if grep -q 'RL_RUNTIME_API.* rl_dispatch_miss(' $$h && ! grep -q '^#define rl_dispatch_miss rl_' $$h; then echo "$$h: rl_dispatch_miss is not a macro for the layer's own symbol" >&2; exit 1; fi; done
	sh tests/multicpu/symbols.sh $(NM) '$(CPU_LAYER_SHARED)' $(CPU_LAYER_LIBS)
	sh tests/multicpu/symbols.sh $(NM) '$(CPU_LAYER_SHARED)' $(filter-out $(X64_LIB),$(CPU_LAYER_LIBS)) $(X86_LIB)

test: test-cpu-symbols
test-multicpu: test-cpu-symbols
