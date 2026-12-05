#include <mach/mach.h>
#include <stdint.h>

extern mach_msg_return_t mach_msg2_internal(void *data, uint64_t option64, uint64_t bits_and_send_size,
                                            uint64_t remote_and_local, uint64_t voucher_and_id, uint64_t desc_and_rcv_name,
                                            uint64_t rcv_size_and_priority, uint64_t timeout);
#include <stdio.h>
#include <string.h>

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
    return 0;
}
