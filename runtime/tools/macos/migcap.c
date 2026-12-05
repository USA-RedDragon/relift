#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdint.h>

extern mach_msg_return_t mach_msg2_internal(void *data, uint64_t option64, uint64_t bits_and_send_size,
                                            uint64_t remote_and_local, uint64_t voucher_and_id, uint64_t desc_and_rcv_name,
                                            uint64_t rcv_size_and_priority, uint64_t timeout);
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Sends the MIG request host_info(host, flavor) by hand with mach_msg and prints the raw reply bytes the kernel
 * delivers, trailer included, for the macOS guest's kernel port answers. */
static mach_port_t g_last_port;

static void cap(const char *what, mach_port_t dest, int id, const void *body, size_t body_len)
{
    union {
        mach_msg_header_t h;
        uint8_t b[1024];
    } m;
    memset(&m, 0, sizeof m);
    mach_port_t reply = mig_get_reply_port();
    m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE);
    m.h.msgh_size = (mach_msg_size_t)(sizeof(mach_msg_header_t) + body_len);
    m.h.msgh_remote_port = dest;
    m.h.msgh_local_port = reply;
    m.h.msgh_id = id;
    memcpy(m.b + sizeof(mach_msg_header_t), body, body_len);
    kern_return_t kr = mach_msg2_internal(&m.h, 0x200000003ull, (uint64_t)m.h.msgh_size << 32 | m.h.msgh_bits,
                                          (uint64_t)m.h.msgh_local_port << 32 | m.h.msgh_remote_port,
                                          (uint64_t)(uint32_t)m.h.msgh_id << 32 | m.h.msgh_voucher_port,
                                          (uint64_t)reply << 32, (uint64_t)sizeof m, 0);
    printf("%s id %d kr 0x%x reply bits 0x%x size %u remote 0x%x local 0x%x(reply 0x%x) id %d\n", what, id, kr,
           m.h.msgh_bits, m.h.msgh_size, m.h.msgh_remote_port, m.h.msgh_local_port, reply, m.h.msgh_id);
    if (m.h.msgh_bits & MACH_MSGH_BITS_COMPLEX)
        memcpy(&g_last_port, m.b + 28, 4);
    size_t n = m.h.msgh_size + 16;
    for (size_t i = 0; i < n && i < sizeof m; i++)
        printf("%s%02x", i % 16 ? "" : "\n  ", m.b[i]);
    printf("\n");
}

int main(void)
{
    struct {
        NDR_record_t ndr;
        int flavor;
        mach_msg_type_number_t cnt;
    } req = { NDR_record, HOST_PRIORITY_INFO, HOST_PRIORITY_INFO_COUNT };
    cap("host_info(HOST_PRIORITY_INFO)", mach_host_self(), 200, &req, sizeof req);
    for (int clock = 0; clock < 3; clock++) {
        struct {
            NDR_record_t ndr;
            int clock_id;
        } q = { NDR_record, clock };
        char name[64];
        snprintf(name, sizeof name, "host_get_clock_service(%d)", clock);
        cap(name, mach_host_self(), 206, &q, sizeof q);
        printf("clock port 0x%x\n", g_last_port);
        struct {
            NDR_record_t ndr;
            int flavor;
            mach_msg_type_number_t cnt;
        } at = { NDR_record, 1, 1 };
        snprintf(name, sizeof name, "clock_get_attributes(%d, CLOCK_GET_TIME_RES)", clock);
        cap(name, g_last_port, 1001, &at, sizeof at);
        snprintf(name, sizeof name, "clock_get_time(%d)", clock);
        cap(name, g_last_port, 1000, NULL, 0);
    }
    {
        union {
            mach_msg_header_t h;
            uint8_t b[1024];
        } m;
        memset(&m, 0, sizeof m);
        mach_port_t reply = mig_get_reply_port();
        struct {
            mach_msg_body_t body;
            mach_msg_port_descriptor_t new_port;
            NDR_record_t ndr;
            exception_mask_t mask;
            exception_behavior_t behavior;
            thread_state_flavor_t flavor;
        } *q = (void *)(m.b + sizeof(mach_msg_header_t));
        q->body.msgh_descriptor_count = 1;
        q->new_port.name = MACH_PORT_NULL;
        q->new_port.disposition = MACH_MSG_TYPE_COPY_SEND;
        q->new_port.type = MACH_MSG_PORT_DESCRIPTOR;
        q->ndr = NDR_record;
        q->mask = EXC_MASK_CRASH;
        q->behavior = EXCEPTION_DEFAULT;
        q->flavor = THREAD_STATE_NONE;
        m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE) | MACH_MSGH_BITS_COMPLEX;
        m.h.msgh_size = (mach_msg_size_t)(sizeof(mach_msg_header_t) + sizeof *q);
        m.h.msgh_remote_port = mach_task_self();
        m.h.msgh_local_port = reply;
        m.h.msgh_id = 3418;
        printf("task_swap_exception_ports raw request size %u\n", m.h.msgh_size);
        kern_return_t kr = mach_msg2_internal(&m.h, 0x200000003ull, (uint64_t)m.h.msgh_size << 32 | m.h.msgh_bits,
                                              (uint64_t)m.h.msgh_local_port << 32 | m.h.msgh_remote_port,
                                              (uint64_t)(uint32_t)m.h.msgh_id << 32, (uint64_t)reply << 32 | 1,
                                              (uint64_t)sizeof m, 0);
        printf("task_swap_exception_ports raw kr 0x%x reply bits 0x%x size %u id %d\n", kr, m.h.msgh_bits, m.h.msgh_size,
               m.h.msgh_id);
        for (size_t i = 0; i < m.h.msgh_size + 16 && i < sizeof m; i++)
            printf("%s%02x", i % 16 ? "" : "\n  ", m.b[i]);
        printf("\n");
    }
    {
        struct {
            NDR_record_t ndr;
            int policy;
            int value;
        } q = { NDR_record, 0, 1 };
        cap("semaphore_create raw (SYNC_POLICY_FIFO, 1)", mach_task_self(), 3418, &q, sizeof q);
        printf("semaphore port 0x%x\n", g_last_port);
    }
    {
        union {
            mach_msg_header_t h;
            uint8_t b[1024];
        } m;
        memset(&m, 0, sizeof m);
        mach_port_t reply = mig_get_reply_port();
        struct __attribute__((packed)) {
            mach_msg_body_t body;
            mach_msg_port_descriptor_t object;
            NDR_record_t ndr;
            uint64_t address, size, mask;
            int flags;
            uint64_t offset;
            int copy, cur, max, inherit;
        } *q = (void *)(m.b + sizeof(mach_msg_header_t));
        q->body.msgh_descriptor_count = 1;
        q->object.name = MACH_PORT_NULL;
        q->object.disposition = MACH_MSG_TYPE_COPY_SEND;
        q->object.type = MACH_MSG_PORT_DESCRIPTOR;
        q->ndr = NDR_record;
        q->address = 0;
        q->size = 0x100000;
        q->mask = 0xfffff;
        q->flags = 1;
        q->cur = 3;
        q->max = 7;
        q->inherit = 1;
        m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE) | MACH_MSGH_BITS_COMPLEX;
        m.h.msgh_size = (mach_msg_size_t)(sizeof(mach_msg_header_t) + sizeof *q);
        m.h.msgh_remote_port = mach_task_self();
        m.h.msgh_local_port = reply;
        m.h.msgh_id = 4811;
        printf("mach_vm_map raw request size %u\n", m.h.msgh_size);
        kern_return_t kr = mach_msg2_internal(&m.h, 0x200000003ull, (uint64_t)m.h.msgh_size << 32 | m.h.msgh_bits,
                                              (uint64_t)m.h.msgh_local_port << 32 | m.h.msgh_remote_port,
                                              (uint64_t)(uint32_t)m.h.msgh_id << 32, (uint64_t)reply << 32 | 1,
                                              (uint64_t)sizeof m, 0);
        printf("mach_vm_map raw kr 0x%x reply bits 0x%x size %u id %d\n", kr, m.h.msgh_bits, m.h.msgh_size, m.h.msgh_id);
        for (size_t i = 0; i < m.h.msgh_size + 16 && i < sizeof m; i++)
            printf("%s%02x", i % 16 ? "" : "\n  ", m.b[i]);
        printf("\n");
        uint64_t at = 0;
        kern_return_t k2 = mach_vm_map(mach_task_self(), &at, 0x100000, 0xfffff, 1, MACH_PORT_NULL, 0, 0, 3, 7, 1);
        printf("mach_vm_map() kr %d at 0x%llx aligned %d\n", k2, (unsigned long long)at, (int)((at & 0xfffff) == 0));
    }
    {
        struct {
            NDR_record_t ndr;
            int flavor;
            mach_msg_type_number_t cnt;
        } q = { NDR_record, TASK_AUDIT_TOKEN, TASK_AUDIT_TOKEN_COUNT };
        cap("task_info audit raw", mach_task_self(), 3405, &q, sizeof q);
        printf("pid %d uid %d euid %d gid %d egid %d\n", getpid(), getuid(), geteuid(), getgid(), getegid());
        mach_port_t dbg = MACH_PORT_NULL;
        kern_return_t g = task_get_special_port(mach_task_self(), TASK_DEBUG_CONTROL_PORT, &dbg);
        kern_return_t k = task_set_special_port(mach_task_self(), TASK_DEBUG_CONTROL_PORT, dbg);
        printf("task_set_special_port(debug control, its own) get 0x%x set 0x%x\n", g, k);
        mach_port_t fresh = MACH_PORT_NULL;
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &fresh);
        k = task_set_special_port(mach_task_self(), TASK_DEBUG_CONTROL_PORT, fresh);
        printf("task_set_special_port(debug control, fresh port, make send) 0x%x\n", k);
    }
    return 0;
}
