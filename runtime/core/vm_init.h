#pragma once

#include "core.h"

int rl_vm_init_alloc(rl_vm *vm, uint64_t lo, uint64_t size, uint64_t host_page, void *(*allocate)(size_t, size_t));
