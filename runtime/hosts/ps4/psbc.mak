# Build the native Linux CLI with glibc threads, not the Orbis POSIX shim.
include config.orbis.mak
ARCHFLAGS :=
COMMON := $(filter-out -D_XOPEN_SOURCE=500,$(SHARED_FLAGS)) -D_GNU_SOURCE \
    -DHAVE_SYSCONF=1 -DHAVE_POSIX_MEMALIGN -DHAVE_PTHREAD_SETAFFINITY \
    -DHAVE_TIMESPEC_GET -O1 -ffunction-sections -fdata-sections
CFLAGS = -std=gnu11 $(COMMON) -DBLAKE3_NO_AVX512 -DBLAKE3_NO_AVX2 -DBLAKE3_NO_SSE41 -DBLAKE3_NO_SSE2
CXXFLAGS = -std=c++17 $(COMMON)
LDFLAGS = -lm -lpthread -ldl -Wl,--gc-sections
