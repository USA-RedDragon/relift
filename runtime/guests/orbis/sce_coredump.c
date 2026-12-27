#include "orbis_int.h"
#include "hle_handlers.h"

static pthread_mutex_t registration_lock = PTHREAD_MUTEX_INITIALIZER;
static struct coredump_registration {
    uint64_t handler, stack_size, argument;
} registration;

static bool executable_handler(uint64_t address)
{
    const rl_orbis_image *image = rl_orbis_staged_image(address);
    if (!image || !rl_orbis_guest_accessible(address, 1, RL_VM_X))
        return false;
    for (size_t i = 0; i < image->segment_count; i++) {
        const rl_orbis_image_segment *segment = &image->segments[i];
        if (address >= segment->addr && address - segment->addr < segment->size && (segment->prot & RL_ORBIS_PROT_EXEC))
            return true;
    }
    return false;
}

/** @brief Record registration only. Relift writes its own crash report and does not invoke the guest handler.
 * PS5 firmware 11.60 payload measured success at stack size 0x10000 and the duplicate error:
 * https://github.com/boykopovar/AnyPS5/pull/19905#issuecomment-6873850343
 * The same-export libSceCoredump binding and lower bound 0x4000 are inferred, not measured.
 */
uint64_t h_sceCoredumpRegisterCoredumpHandler(rl_orbis_call *call)
{
    pthread_mutex_lock(&registration_lock);
    if (registration.handler) {
        pthread_mutex_unlock(&registration_lock);
        return UINT32_C(0x81180002);
    }
    const uint64_t handler = call->a[0], stack_size = call->a[1];
    if (!handler || stack_size < 0x4000 || stack_size >= 0x20000000 || !executable_handler(handler)) {
        pthread_mutex_unlock(&registration_lock);
        rl_orbis_stop_import_args(call->a, "orbis-coredump", "sceCoredumpRegisterCoredumpHandler", "unsupported registration");
    }
    registration = (struct coredump_registration){ handler, stack_size, call->a[2] };
    pthread_mutex_unlock(&registration_lock);
    return 0;
}

void rl_orbis_coredump_reset(void)
{
    pthread_mutex_lock(&registration_lock);
    registration = (struct coredump_registration){ 0 };
    pthread_mutex_unlock(&registration_lock);
}
