/**
 * @file harness.c
 * @brief Runs an unmodified PokeMini core (with its own FreeBIOS) on a
 * cartridge image and writes every register access, every interrupt flag
 * the hardware raises and every interrupt the CPU takes, with its clock, as
 * a binary trace that check/oracle/pokemini/compare.c replays against
 * relift's devices.
 *
 * The core runs one instruction at a time (MinxCPU_Exec), then its timers
 * and PRC one clock at a time, so no event is late by PokeMini's sync batch.
 * A register access is stamped with the clock its instruction starts at
 * (when PokeMini's devices were last synced), a raised flag with the clock
 * its sync step ends at.
 *
 * Record: 8 bytes, little endian: clock (u32), kind ('R' read, 'W' write,
 * 'A' flag raised, 'E' interrupt taken), register or source number, value
 * (read or written byte; 0 for 'A'; the vector address for 'E'), and for
 * 'R' the last byte the bus carried before the read.
 *
 *     pokemini-trace IMAGE.min CLOCKS TRACE.bin
 */
#include "PokeMini.h"

#include <file/file_path.h>
#include <streams/file_stream.h>

#include <stdio.h>
#include <stdlib.h>

/** @brief The harness gives the core no files: BIOS, EEPROM and state files are never opened. */
RFILE *filestream_open(const char *path, unsigned mode, unsigned hints)
{
    (void)path;
    (void)mode;
    (void)hints;
    return NULL;
}

/** @brief Never reached: no stream is ever open. */
int64_t filestream_read(RFILE *stream, void *data, int64_t len)
{
    (void)stream;
    (void)data;
    (void)len;
    return -1;
}

/** @brief Never reached: no stream is ever open. */
int64_t filestream_write(RFILE *stream, const void *data, int64_t len)
{
    (void)stream;
    (void)data;
    (void)len;
    return -1;
}

/** @brief Never reached: no stream is ever open. */
int filestream_close(RFILE *stream)
{
    (void)stream;
    return -1;
}

/** @brief No path exists for the core. */
bool path_is_valid(const char *path)
{
    (void)path;
    return false;
}

uint8_t pm_hw_read(int cpu, uint32_t addr);
void pm_hw_write(int cpu, uint32_t addr, uint8_t data);
void pm_hw_irq_act(uint8_t intr);

static FILE *trace;
static uint64_t clock_now;
static uint8_t bus_last;

static void emit(char kind, uint8_t reg, uint8_t value, uint8_t extra)
{
    uint8_t r[8] = {(uint8_t)clock_now, (uint8_t)(clock_now >> 8), (uint8_t)(clock_now >> 16),
                    (uint8_t)(clock_now >> 24), (uint8_t)kind, reg, value, extra};
    fwrite(r, 1, sizeof r, trace);
}

uint8_t MinxCPU_OnRead(int cpu, uint32_t addr)
{
    uint8_t v = pm_hw_read(cpu, addr);
    if (addr >= 0x2000u && addr < 0x2100u)
        emit('R', (uint8_t)addr, v, bus_last);
    bus_last = v;
    return v;
}

void MinxCPU_OnWrite(int cpu, uint32_t addr, uint8_t data)
{
    if (addr >= 0x2000u && addr < 0x2100u)
        emit('W', (uint8_t)addr, data, 0);
    bus_last = data;
    pm_hw_write(cpu, addr, data);
}

void MinxCPU_OnIRQAct(uint8_t intr)
{
    emit('A', intr, 0, 0);
    pm_hw_irq_act(intr);
}

static long load(const char *path, uint8_t **out)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    *out = malloc((size_t)n);
    if (!*out || fread(*out, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        return -1;
    }
    fclose(f);
    return n;
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: pokemini-trace IMAGE.min CLOCKS TRACE.bin\n");
        return 2;
    }
    uint8_t *rom = NULL;
    long size = load(argv[1], &rom);
    uint64_t clocks = strtoull(argv[2], NULL, 0);
    if (size <= 0) {
        fprintf(stderr, "cannot read %s\n", argv[1]);
        return 1;
    }
    trace = fopen(argv[3], "wb");
    if (!trace)
        return 1;
    CommandLineInit();
    CommandLine.updatertc = 0;
    CommandLine.forcefreebios = 1;
    if (!PokeMini_Create(0, 4096) || !PokeMini_NewMIN((uint32_t)size))
        return 1;
    memcpy(PM_ROM, rom, (size_t)size);
    PokeMini_Reset(1);
    while (clock_now < clocks) {
        if (MinxCPU.Status == MINX_STATUS_IRQ)
            emit('E', (uint8_t)(MinxCPU.IRQ_Vector >> 1), MinxCPU.IRQ_Vector, 0);
        int n = MinxCPU_Exec();
        for (int i = 0; i < n; i++) {
            clock_now++;
            PokeHWCycles = 1;
            MinxTimers_Sync();
            MinxPRC_Sync();
        }
    }
    fclose(trace);
    free(rom);
    return 0;
}
