/** @file libkernel.h
 *  @brief The libkernel functions relift's PS4 host calls (library libkernel).
 *
 *  Written by relift from public documentation: the psdevwiki.com Libkernel export list for
 *  names, and FreeBSD's public mmap(2) and kqueue(2) manuals for the memory and event shapes.
 */
#ifndef RELIFT_PS4_ORBIS_LIBKERNEL_H
#define RELIFT_PS4_ORBIS_LIBKERNEL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ORBIS_OK 0

#define ORBIS_KERNEL_PROT_CPU_READ 0x01
#define ORBIS_KERNEL_PROT_CPU_WRITE 0x02
#define ORBIS_KERNEL_PROT_CPU_RW 0x03
#define ORBIS_KERNEL_PROT_GPU_READ 0x10
#define ORBIS_KERNEL_PROT_GPU_WRITE 0x20
#define ORBIS_KERNEL_PROT_GPU_RW 0x30

#define ORBIS_KERNEL_WB_ONION 0
#define ORBIS_KERNEL_WC_GARLIC 3
#define ORBIS_KERNEL_WB_GARLIC 10

typedef struct OrbisKernelEqueueImpl *OrbisKernelEqueue;
typedef uint32_t OrbisKernelUseconds;
typedef int32_t OrbisKernelModule;

typedef struct OrbisKernelEvent {
    uintptr_t ident;
    int16_t filter;
    uint16_t flags;
    uint32_t fflags;
    int64_t data;
    void *udata;
} OrbisKernelEvent;

typedef struct OrbisKernelModuleInfo {
    size_t size;
    char name[256];
    uint8_t reserved[1024];
} OrbisKernelModuleInfo;

int64_t sceKernelGetDirectMemorySize(void);
int32_t sceKernelAvailableDirectMemorySize(int64_t start, int64_t end, size_t alignment, int64_t *physical_out,
                                           size_t *size_out);
int32_t sceKernelAllocateDirectMemory(int64_t start, int64_t end, size_t length, size_t alignment, int type,
                                      int64_t *physical_out);
int32_t sceKernelMapDirectMemory(void **address, size_t length, int protection, int flags, int64_t start,
                                 size_t alignment);
int32_t sceKernelReleaseDirectMemory(int64_t start, size_t length);
int32_t sceKernelMapNamedFlexibleMemory(void **address, size_t length, int protection, int flags, const char *name);
int32_t sceKernelReserveVirtualRange(void **address, size_t length, int flags, size_t alignment);
int32_t sceKernelMunmap(void *address, size_t length);
int32_t sceKernelUsleep(unsigned microseconds);
int32_t sceKernelIsNeoMode(void);

int32_t sceKernelCreateEqueue(OrbisKernelEqueue *queue, const char *name);
int32_t sceKernelDeleteEqueue(OrbisKernelEqueue queue);
int32_t sceKernelWaitEqueue(OrbisKernelEqueue queue, OrbisKernelEvent *events, int count, int *out_count,
                            OrbisKernelUseconds *timeout);

int32_t sceKernelGetModuleList(OrbisKernelModule *modules, size_t capacity, size_t *count);
int32_t sceKernelGetModuleInfo(OrbisKernelModule module, OrbisKernelModuleInfo *info);
int32_t sceKernelDlsym(OrbisKernelModule module, const char *name, void **address);

#ifdef __cplusplus
}
#endif

#endif
