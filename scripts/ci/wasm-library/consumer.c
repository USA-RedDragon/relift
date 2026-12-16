/** Code that links against the library's exports as imports of module "lib". */
#include <stdint.h>

#define IMPORT(n) __attribute__((import_module("lib"), import_name(n)))

IMPORT("add") uint32_t add(uint32_t a, uint32_t b);
IMPORT("fib") uint32_t fib(uint32_t n);
IMPORT("mulf") double mulf(double a, double b);

__attribute__((export_name("run"))) double run(uint32_t n) { return mulf((double)fib(n), 0.5) + add(n, 1); }
