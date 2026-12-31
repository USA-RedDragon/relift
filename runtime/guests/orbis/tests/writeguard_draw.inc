/** @file writeguard_draw.inc
 * @brief Include after fast_draw_history.inc with the two authored unit records. */
enum { WG_OBJ = DATA + 0x1800, WG_BUF = DATA + 0x1900 };

typedef struct {
    dh_fixture history;
    bool stored;
} wg_race;

static void *wg_worker(void *arg)
{
    wg_race *r = arg;
    r->stored = !H2("sceKernelAprSubmitCommandBuffer", WG_OBJ, 1) && rl_orbis_ld64(UM_DCB) == 1;
    return NULL;
}

static bool wg_capture(void *arg, rl_orbis_pm4 *p)
{
    wg_race *r = arg;
    if (!dh_capture(&r->history, p))
        return false;
    pthread_t worker;
    if (pthread_create(&worker, NULL, wg_worker, r))
        return false;
    for (unsigned i = 0; i < 1024; ++i) {
        rl_fast_creation c;
        if (rl_fast_writer_snapshot(p, &c))
            break;
    }
    return !pthread_join(worker, NULL) && r->stored;
}

TEST(orbis_writeguard_draw)
{
    wg_race r = { 0 };
    um_case *f = &r.history.f;
    g_c = boot_profile(NULL, true);
    CHECK(g_c && um_setup(f, false));
    CHECK(wg_compact(WG_OBJ, WG_BUF, UM_DCB));
    unsigned char saved[sizeof f->out];
    memset(&f->out, 0x5a, sizeof f->out);
    memcpy(saved, &f->out, sizeof saved);
    const char *why = rl_orbis_fast_unit_observe(&f->input, wg_capture, &r, &f->out);
    CHECK(r.stored && f->calls == 1);
    CHECK(why && !strcmp(why, "history APR compact"));
    CHECK(!memcmp(saved, &f->out, sizeof saved));
    rl_fast_writer_reset();
}
