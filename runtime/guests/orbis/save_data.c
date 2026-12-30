#include "orbis_int.h"
#include "hle_handlers.h"
#include "user_service.h"
#include "save_journal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static atomic_bool initialized;

#define SAVE_TX_CAPACITY 16

static pthread_mutex_t tx_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    uint32_t id;
    void *workspace;
} transactions[SAVE_TX_CAPACITY];
static uint32_t next_tx_id;

#define RL_ORBIS_SAVE_DATA_NOT_INITIALIZED UINT32_C(0x809f0001)

static bool save_read(uint64_t addr, void *out, size_t size)
{
    return addr && rl_orbis_guest_accessible(addr, size, RL_VM_R) && rl_orbis_read(addr, out, size);
}

static int save_compare_names(const void *a, const void *b)
{
    return strcmp(a, b);
}

static bool save_search_results(const char *name, const uint8_t *out, uint64_t a, uint64_t b,
                                bool by_name, uint32_t order)
{
    char slots[RL_ORBIS_SAVE_LIST_MAX][32] = {0};
    bool list = by_name && !rl_ld64(out, 24) && !rl_ld64(out, 32) && rl_orbis_local_control(name);
    int count = rl_orbis_save_directory_list(list ? slots : NULL);
    if (count == -2)
        rl_orbis_stop("orbis-save-data", "%s: damaged or unreadable save directory metadata", name);
    if (count < 0)
        return false;
    uint32_t hits = (uint32_t)count, cap = rl_ld32(out, 16), used = hits < cap ? hits : cap;
    if (used) {
        uint64_t dst = rl_ld64(out, 8);
        size_t size = used * sizeof slots[0];
        if ((dst <= a ? a - dst < size : dst - a < 64) || (dst <= b ? b - dst < size : dst - b < 56) ||
            !rl_orbis_guest_accessible(dst, size, RL_VM_W))
            return false;
        qsort(slots, hits, sizeof slots[0], save_compare_names);
        if (order) {
            for (uint32_t i = 0; i < hits / 2; ++i) {
                char tmp[32];
                memcpy(tmp, slots[i], sizeof tmp);
                memcpy(slots[i], slots[hits - 1 - i], sizeof tmp);
                memcpy(slots[hits - 1 - i], tmp, sizeof tmp);
            }
        }
        if (!rl_orbis_write(dst, slots, size))
            return false;
    }
    uint8_t counts[8];
    rl_st32(counts, 0, hits);
    rl_st32(counts, 4, used);
    return rl_orbis_write(b, counts, 4) && rl_orbis_write(b + 20, counts + 4, 4);
}

uint64_t h_sceSaveDataDirNameSearch(rl_orbis_call *k)
{
    const char *name = "sceSaveDataDirNameSearch";
    uint8_t cond[64], out[56], zero[32] = {0};
    uint64_t a = k->a[0], b = k->a[1];
    if (!save_read(a, cond, sizeof cond) || !save_read(b, out, sizeof out) ||
        !rl_orbis_guest_accessible(b, sizeof out, RL_VM_W) || (a <= b ? b - a < sizeof cond : a - b < sizeof out))
        rl_orbis_stop("orbis-save-data", "%s: unavailable records", name);
    bool init = atomic_load(&initialized), local = rl_ld32(cond, 0) == RL_ORBIS_LOCAL_USER_ID;
    bool title = rl_ld64(cond, 8) != 0, filter = rl_ld64(cond, 16) != 0, names = rl_ld64(out, 8) != 0;
    bool spare = rl_ld32(cond, 4) || memcmp(cond + 32, zero, 32) || rl_ld32(out, 4) || memcmp(out + 40, zero, 16);
    uint32_t key = rl_ld32(cond, 24), order = rl_ld32(cond, 28), cap = rl_ld32(out, 16);
    uint8_t pattern[32];
    if (!init || !local || title || spare || (cap && !names) ||
        (filter && (!save_read(rl_ld64(cond, 16), pattern, sizeof pattern) || !memchr(pattern, 0, sizeof pattern))) ||
        (key > 3 && key != 5) || order > 1 || !save_search_results(name, out, a, b, !filter && !key, order))
        rl_orbis_stop("orbis-save-data", "%s: init=%d local=%d title=%d filter=%d key=%u order=%u cap=%u names=%d params=%d infos=%d spare=%d counts=%u/%u",
                      name, init, local, title, filter, key, order, cap, names, rl_ld64(out, 24) != 0, rl_ld64(out, 32) != 0, spare, rl_ld32(out, 0), rl_ld32(out, 20));
    return 0;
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

#include "save_memory.inc"

void rl_orbis_save_data_reset(void)
{
    pthread_mutex_lock(&tx_lock);
    atomic_store(&initialized, false);
    for (unsigned i = 0; i < SAVE_TX_CAPACITY; ++i) {
        free(transactions[i].workspace);
        transactions[i].workspace = NULL;
        transactions[i].id = 0;
    }
    next_tx_id = 0;
    pthread_mutex_unlock(&tx_lock);
    memory_event_reset();
}

uint64_t h_sceSaveDataCreateTransactionResource(rl_orbis_call *k)
{
    static atomic_bool warned;
    const char *name = "sceSaveDataCreateTransactionResource";
    const uint32_t size = (uint32_t)k->a[0];
    if (!rl_orbis_local_control(name) || (size && size != 0xc0000))
        rl_orbis_stop_import_args(k->a, "orbis-save-data", name, "unverified transaction resource size");
    uint32_t id = 0;
    pthread_mutex_lock(&tx_lock);
    if (atomic_load(&initialized) && next_tx_id < INT32_MAX) {
        for (unsigned i = 0; i < SAVE_TX_CAPACITY; ++i) {
            if (transactions[i].id)
                continue;
            void *workspace = size ? calloc(1, size) : NULL;
            if (!size || workspace) {
                id = transactions[i].id = ++next_tx_id;
                transactions[i].workspace = workspace;
            }
            break;
        }
    }
    pthread_mutex_unlock(&tx_lock);
    if (!id)
        rl_orbis_stop_import_args(k->a, "orbis-save-data", name, "no transaction resource available");
    if (!atomic_exchange(&warned, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: inferred local workspace and handle; no save mounted or committed", name);
    return id;
}

uint64_t h_sceSaveDataDeleteTransactionResource(rl_orbis_call *k)
{
    static atomic_bool warned;
    const char *name = "sceSaveDataDeleteTransactionResource";
    const uint32_t id = (uint32_t)k->a[0];
    if (!rl_orbis_local_control(name) || !id)
        rl_orbis_stop_import_args(k->a, "orbis-save-data", name, "unverified transaction resource ID");
    bool deleted = false;
    pthread_mutex_lock(&tx_lock);
    if (atomic_load(&initialized)) {
        for (unsigned i = 0; i < SAVE_TX_CAPACITY; ++i) {
            if (transactions[i].id != id)
                continue;
            free(transactions[i].workspace);
            transactions[i].workspace = NULL;
            transactions[i].id = 0;
            deleted = true;
            break;
        }
    }
    pthread_mutex_unlock(&tx_lock);
    if (!deleted)
        rl_orbis_stop_import_args(k->a, "orbis-save-data", name, "unknown transaction resource ID");
    if (!atomic_exchange(&warned, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: inferred local handle deletion; no save mounted or committed", name);
    return 0;
}

uint64_t h_sceSaveDataGetEventResult(rl_orbis_call *k)
{
    const char *name = "sceSaveDataGetEventResult";
    if (!atomic_load(&initialized) || !memory_assumed(name))
        rl_orbis_stop_import_args(k->a, "orbis-save-data", name, "save memory event ABI is not modeled");
    if (k->a[0])
        rl_orbis_stop_import_args(k->a, "orbis-save-data", name, "non-NULL event filter is not modeled");
    uint64_t output = k->a[1];
    if (!output || !rl_orbis_guest_accessible(output, MEMORY_EVENT_BYTES, RL_VM_W))
        rl_orbis_stop_import_args(k->a, "orbis-save-data", name, "unmapped event output");

    pthread_mutex_lock(&memory_lock);
    bool empty = memory_event_count == 0;
    bool copied = empty || rl_orbis_write(output, memory_events[memory_event_head], MEMORY_EVENT_BYTES);
    if (!empty && copied) {
        memory_event_head = (memory_event_head + 1) % MEMORY_EVENT_CAPACITY;
        --memory_event_count;
    }
    pthread_mutex_unlock(&memory_lock);
    if (!copied)
        rl_orbis_stop_import_args(k->a, "orbis-save-data", name, "unmapped event output");
    return empty ? UINT32_C(0x809f0008) : 0;
}

uint64_t h_sceSaveDataGetSaveDataMemory2(rl_orbis_call *k)
{
    bool zero = true;
    for (size_t i = 0; i < 6; ++i)
        zero &= k->a[i] == 0;
    if (!atomic_load(&initialized) && (zero || save_memory_sample(k->a[0], false)))
        return RL_ORBIS_SAVE_DATA_NOT_INITIALIZED;
    const char *name = "sceSaveDataGetSaveDataMemory2";
    if (atomic_load(&initialized) && memory_assumed(name))
        return memory_call(k, name, MEMORY_GET);
    rl_orbis_stop_import_args(k->a, "orbis-save-data", name, "save memory read ABI is not modeled");
}

uint64_t h_sceSaveDataSetSaveDataMemory2(rl_orbis_call *k)
{
    if (!atomic_load(&initialized) && save_memory_sample(k->a[0], true))
        return RL_ORBIS_SAVE_DATA_NOT_INITIALIZED;
    const char *name = "sceSaveDataSetSaveDataMemory2";
    if (atomic_load(&initialized) && memory_assumed(name))
        return memory_call(k, name, MEMORY_SET);
    rl_orbis_stop_import_args(k->a, "orbis-save-data", name, "save memory write ABI is not modeled");
}

uint64_t h_sceSaveDataSetupSaveDataMemory2(rl_orbis_call *k)
{
    const uint64_t sample[8] = { (uint64_t)RL_ORBIS_LOCAL_USER_ID << 32, UINT64_C(0x200000) };
    uint64_t record[8];
    if (!atomic_load(&initialized) && !k->a[1] && save_read(k->a[0], record, sizeof record) && !memcmp(record, sample, sizeof record))
        return RL_ORBIS_SAVE_DATA_NOT_INITIALIZED;
    const char *name = "sceSaveDataSetupSaveDataMemory2";
    if (atomic_load(&initialized) && memory_assumed(name))
        return memory_call(k, name, MEMORY_SETUP);
    rl_orbis_stop_import_args(k->a, "orbis-save-data", name, "save memory setup ABI is not modeled");
}

uint64_t h_sceSaveDataSyncSaveDataMemory(rl_orbis_call *k)
{
    const char *name = "sceSaveDataSyncSaveDataMemory";
    if (atomic_load(&initialized) && memory_assumed(name))
        return memory_call(k, name, MEMORY_SYNC);
    rl_orbis_stop_import_args(k->a, "orbis-save-data", name, "save memory sync ABI is not modeled");
}

uint64_t h_sceSaveDataTerminate(rl_orbis_call *k)
{
    if (atomic_load(&initialized))
        rl_orbis_stop_import_args(k->a, "orbis-save-data", "sceSaveDataTerminate", "initialized termination not measured");
    return RL_ORBIS_SAVE_DATA_NOT_INITIALIZED;
}
