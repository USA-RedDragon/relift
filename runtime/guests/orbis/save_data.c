#include "orbis_int.h"
#include "hle_handlers.h"
#include "user_service.h"

#include <stdatomic.h>

static atomic_bool initialized;

#define RL_ORBIS_SAVE_DATA_NOT_INITIALIZED UINT32_C(0x809f0001)

static bool save_read(uint64_t addr, void *out, size_t size)
{
    return addr && rl_orbis_guest_accessible(addr, size, RL_VM_R) && rl_orbis_read(addr, out, size);
}

void rl_orbis_save_data_reset(void)
{
    atomic_store(&initialized, false);
}

uint64_t h_sceSaveDataInitialize3(rl_orbis_call *k)
{
    uint8_t options[64], zero[64] = { 0 };
    if (k->a[0] && (!save_read(k->a[0], options, sizeof options) || memcmp(options, zero, sizeof zero)))
        rl_orbis_stop_import_args(k->a, "orbis-save-data", "sceSaveDataInitialize3", "unverified initialization options");
    atomic_store(&initialized, true);
    return 0;
}

static bool save_memory_sample(uint64_t addr, bool set)
{
    const uint64_t fill = UINT64_C(0xcccccccccccccccc);
    const uint64_t high = fill & ~UINT64_C(0xffffffff);
    uint64_t record[8], buffer[4];
    if (!save_read(addr, record, sizeof record) || record[0] != (high | RL_ORBIS_LOCAL_USER_ID) ||
        record[2] || record[3] || record[4] != (high | set) || record[5] != fill ||
        record[6] != fill || record[7] != fill || !save_read(record[1], buffer, sizeof buffer) ||
        buffer[1] != (set ? 0x10u : 0x400u) || buffer[2] || buffer[3])
        return false;
    if (!set)
        return buffer[0] && rl_orbis_guest_accessible(buffer[0], 0x400, RL_VM_W);
    uint8_t bytes[16];
    if (!save_read(buffer[0], bytes, sizeof bytes))
        return false;
    for (size_t i = 0; i < sizeof bytes; ++i)
        if (bytes[i] != i)
            return false;
    return true;
}

uint64_t h_sceSaveDataGetSaveDataMemory2(rl_orbis_call *k)
{
    bool zero = true;
    for (size_t i = 0; i < 6; ++i)
        zero &= k->a[i] == 0;
    if (!atomic_load(&initialized) && (zero || save_memory_sample(k->a[0], false)))
        return RL_ORBIS_SAVE_DATA_NOT_INITIALIZED;
    rl_orbis_stop_import_args(k->a, "orbis-save-data", "sceSaveDataGetSaveDataMemory2", "save memory read ABI is not modeled");
}

uint64_t h_sceSaveDataSetSaveDataMemory2(rl_orbis_call *k)
{
    if (!atomic_load(&initialized) && save_memory_sample(k->a[0], true))
        return RL_ORBIS_SAVE_DATA_NOT_INITIALIZED;
    rl_orbis_stop_import_args(k->a, "orbis-save-data", "sceSaveDataSetSaveDataMemory2", "save memory write ABI is not modeled");
}

uint64_t h_sceSaveDataSetupSaveDataMemory2(rl_orbis_call *k)
{
    const uint64_t sample[8] = { (uint64_t)RL_ORBIS_LOCAL_USER_ID << 32, UINT64_C(0x200000) };
    uint64_t record[8];
    if (!atomic_load(&initialized) && !k->a[1] && save_read(k->a[0], record, sizeof record) && !memcmp(record, sample, sizeof record))
        return RL_ORBIS_SAVE_DATA_NOT_INITIALIZED;
    rl_orbis_stop_import_args(k->a, "orbis-save-data", "sceSaveDataSetupSaveDataMemory2", "save memory setup ABI is not modeled");
}

uint64_t h_sceSaveDataTerminate(rl_orbis_call *k)
{
    if (atomic_load(&initialized))
        rl_orbis_stop_import_args(k->a, "orbis-save-data", "sceSaveDataTerminate", "initialized termination not measured");
    return RL_ORBIS_SAVE_DATA_NOT_INITIALIZED;
}
