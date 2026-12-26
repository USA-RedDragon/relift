/**
 * @file harness.c
 * @brief Runs an unmodified PokeMini core (with its own FreeBIOS) on a
 * cartridge image and writes every register access, every interrupt flag
 * the hardware raises and every interrupt the CPU takes, with its clock, as
 * a binary trace that check/oracle/pokemini/compare.c replays against
 * relift's devices. With video it also records the CPU's RAM writes, the
 * CPU stall the PRC imposes (honoured as PokeMini's own frame loop does:
 * 32 clocks a step while StallCPU is set), the frame buffer at each frame
 * copy, the panel at each LCD refresh and the LCD controller's display RAM
 * at the end. With sound it also runs PokeMini's direct PWM sound engine
 * (MinxAudio_Sync, piezo filter off) one clock at a time and records each
 * sample it makes: the engine's sample function at each clock its sample
 * counter wraps, which is the value MinxAudio_Sync queues (PokeMini's FIFO
 * reads as full while empty, so it is not read back).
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
 * 'R' the last byte the bus carried before the read. With video: 'M' a CPU
 * write to $1000-$1FFF (address low byte, value, address bits 15-8), 'S'
 * the CPU stalls and 's' it runs again, 'C' a frame copy followed by the
 * $300 bytes of $1000-$12FF, 'F' an LCD refresh followed by the 96 x 64
 * bytes of PokeMini's panel (LCDPixelsA: 0 unlit to 255 lit), and, last,
 * 'L' followed by the 9 x 256 bytes of the display RAM (LCDData). With
 * sound: 'P' a sample, stamped with the clock whose sync made it (low byte,
 * high byte of the signed 16-bit sample, 0).
 *
 * With port it also drives PokeMini's keys and shock sensor from the
 * events gen.py puts in the image at 0x7E00 ("EV", then 6-byte records:
 * clock u32, kind 'K' keys held or 'Q' shock level, value; kind 0 ends),
 * through MinxIO_Keypad as PokeMini's frontends do, before the first
 * instruction that starts at or after each event's clock; and records: 'K'
 * and 'Q' each event as applied (value: keys held or level), 'U' each
 * change of PokeMini's rumble output (value 1 running), 'T' each change of
 * the IR transmitter pin the port registers drive (IO_DIR & IO_DATA bit 1;
 * PokeMini has no infrared model), both after the write that made it, and,
 * last, 'X' followed by the 8192 bytes of PokeMini's EEPROM.
 *
 *     pokemini-trace IMAGE.min CLOCKS TRACE.bin [video|sound|port]
 */
#include "PokeMini.h"

#include <file/file_path.h>
#include <streams/file_stream.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
void pm_hw_refresh(int prcrender);

/** @brief PokeMini's sound engine's sample function (a MinxAudio.c global its header does not declare). */
extern int16_t (*MinxAudio_AudioProcess)(void);

static FILE *trace;
static uint64_t clock_now;
static uint8_t bus_last;
static int video, sound, port, in_cpu;
static int rumble_last, tx_last;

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
    else if (video && in_cpu && addr >= 0x1000u && addr < 0x2000u)
        emit('M', (uint8_t)addr, data, (uint8_t)(addr >> 8));
    bus_last = data;
    pm_hw_write(cpu, addr, data);
    if (!port || addr < 0x2000u || addr >= 0x2100u)
        return;
    int rumble = PokeMini_Rumbling != 0;
    if (rumble != rumble_last)
        emit('U', 0, (uint8_t)rumble, 0);
    rumble_last = rumble;
    int tx = (PMR_IO_DIR & PMR_IO_DATA & 0x02u) != 0;
    if (tx != tx_last)
        emit('T', 0, (uint8_t)tx, 0);
    tx_last = tx;
}

static const uint8_t *events;
static long events_left;
static uint8_t keys_held;

static void apply_events(void)
{
    while (events_left >= 6 && events[4]) {
        uint32_t at = (uint32_t)events[0] | (uint32_t)events[1] << 8 | (uint32_t)events[2] << 16 |
                      (uint32_t)events[3] << 24;
        if (at > clock_now)
            return;
        uint8_t kind = events[4], value = events[5];
        emit((char)kind, 0, value, 0);
        if (kind == 'K') {
            for (int k = 0; k < 8; k++) {
                uint8_t bit = (uint8_t)(1u << k);
                if ((value ^ keys_held) & bit)
                    MinxIO_Keypad((uint8_t)(MINX_KEY_A + k), (value & bit) != 0);
            }
            keys_held = value;
        } else if (kind == 'Q') {
            MinxIO_Keypad(MINX_KEY_SHOCK, value != 0);
        }
        events += 6;
        events_left -= 6;
    }
}

void MinxCPU_OnIRQAct(uint8_t intr)
{
    emit('A', intr, 0, 0);
    if (video && intr == MINX_INTR_03) {
        emit('C', 0, 0, 0);
        fwrite(PM_RAM, 1, 0x300, trace);
    }
    pm_hw_irq_act(intr);
}

void MinxPRC_On72HzRefresh(int prcrender)
{
    pm_hw_refresh(prcrender);
    if (video) {
        emit('F', 0, 0, 0);
        fwrite(LCDPixelsA, 1, 96 * 64, trace);
    }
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

static void step_clock(void)
{
    clock_now++;
    PokeHWCycles = 1;
    MinxTimers_Sync();
    MinxPRC_Sync();
    if (!sound)
        return;
    int32_t before = MinxAudio.AudioCCnt;
    MinxAudio_Sync();
    if (MinxAudio.AudioCCnt < before) {
        int16_t v = MinxAudio_AudioProcess();
        emit('P', (uint8_t)((uint16_t)v & 0xFFu), (uint8_t)((uint16_t)v >> 8), 0);
    }
}

int main(int argc, char **argv)
{
    if (argc != 4 &&
        !(argc == 5 && (!strcmp(argv[4], "video") || !strcmp(argv[4], "sound") || !strcmp(argv[4], "port")))) {
        fprintf(stderr, "usage: pokemini-trace IMAGE.min CLOCKS TRACE.bin [video|sound|port]\n");
        return 2;
    }
    video = argc == 5 && !strcmp(argv[4], "video");
    sound = argc == 5 && !strcmp(argv[4], "sound");
    port = argc == 5 && !strcmp(argv[4], "port");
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
    if (port && size >= 0x7E02 && rom[0x7E00] == 'E' && rom[0x7E01] == 'V') {
        events = rom + 0x7E02;
        events_left = size - 0x7E02;
    }
    rumble_last = PokeMini_Rumbling != 0;
    tx_last = (PMR_IO_DIR & PMR_IO_DATA & 0x02u) != 0;
    if (sound) {
        MinxAudio_ChangeEngine(MINX_AUDIO_DIRECTPWM);
        MinxAudio_ChangeFilter(0);
    }
    int stalled = 0;
    while (clock_now < clocks) {
        if (video && StallCPU) {
            if (!stalled)
                emit('S', 0, 0, 0);
            stalled = 1;
            for (int i = 0; i < StallCycles; i++)
                step_clock();
            continue;
        }
        if (stalled)
            emit('s', 0, 0, 0);
        stalled = 0;
        if (port)
            apply_events();
        if (MinxCPU.Status == MINX_STATUS_IRQ)
            emit('E', (uint8_t)(MinxCPU.IRQ_Vector >> 1), MinxCPU.IRQ_Vector, 0);
        in_cpu = 1;
        int n = MinxCPU_Exec();
        in_cpu = 0;
        for (int i = 0; i < n; i++)
            step_clock();
    }
    if (video) {
        emit('L', 0, 0, 0);
        fwrite(LCDData, 1, 256 * 9, trace);
    }
    if (port) {
        emit('X', 0, 0, 0);
        fwrite(EEPROM, 1, 8192, trace);
    }
    fclose(trace);
    free(rom);
    return 0;
}
