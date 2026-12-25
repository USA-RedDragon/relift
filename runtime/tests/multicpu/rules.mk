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
