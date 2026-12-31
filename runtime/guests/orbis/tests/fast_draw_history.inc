/** @file fast_draw_history.inc
 * @brief Authored one-walk controls. Include after fast_unit_match_test.inc. */
typedef enum {
    DH_GOOD, DH_HEADER, DH_CODE, DH_COMMAND, DH_OTHER, DH_SET, DH_RAW, DH_OBSERVER,
    DH_DONE, DH_READ, DH_REMAP, DH_THREAD, DH_RECREATE, DH_STOP, DH_ENTRY, DH_BODY,
    DH_SECOND, DH_INDIRECT, DH_UNKNOWN, DH_FILLER, DH_CHANGED, DH_FAILED, DH_REENTER
} dh_event;

typedef struct {
    um_case f;
    dh_event event;
    uint32_t stream[UM_WORDS + 3];
    bool remapped;
} dh_fixture;

static void dh_observe(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    (void)p;
    (void)k;
}

static void dh_done(bool complete)
{
    (void)complete;
}

static void *dh_remap(void *arg)
{
    dh_fixture *t = arg;
    rl_orbis_release(UM_DCB, RL_ORBIS_PAGE);
    t->remapped = !rl_orbis_map_fixed(UM_DCB, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE);
    return NULL;
}

static bool dh_capture(void *arg, rl_orbis_pm4 *p)
{
    dh_fixture *t = arg;
    um_case *f = &t->f;
    if (++f->calls != 1 || !rl_orbis_read(WORDS, f->after[1], sizeof f->after[1]) ||
        !rl_orbis_read(SHADER, f->code[1], f->creation.bound.count * 4) ||
        !rl_orbis_read(UM_DCB, f->stream[1], sizeof f->stream[1]))
        return false;
    uint32_t same = rl_orbis_pm4_reg(p, 0xc262);
    switch (t->event) {
    case DH_HEADER: return rl_orbis_write(WORDS, f->after[1], 1);
    case DH_CODE: return rl_orbis_write(SHADER, f->code[1], 1);
    case DH_COMMAND: return rl_orbis_write(UM_DCB, f->stream[1], 4);
    case DH_OTHER: return rl_orbis_write(OUTPUT, &same, 4);
    case DH_SET: return rl_orbis_pm4_set(p, RL_PM4_UCONFIG, 0xc262, &same, 1);
    case DH_RAW: p->regs[RL_PM4_SH][0x10] ^= 1; break;
    case DH_OBSERVER: p->observe = dh_observe; break;
    case DH_DONE: p->observe_done = dh_done; break;
    case DH_READ: p->read = NULL; break;
    case DH_BODY: p->body[0] ^= 1; break;
    case DH_REMAP:
        dh_remap(t);
        t->remapped = t->remapped && rl_orbis_write(UM_DCB, um_commands, sizeof um_commands) &&
                      rl_orbis_read(UM_DCB, f->stream[1], sizeof f->stream[1]) &&
                      !memcmp(f->stream[1], um_commands, sizeof um_commands);
        return t->remapped;
    case DH_THREAD: {
        pthread_t worker;
        if (pthread_create(&worker, NULL, dh_remap, t))
            return false;
        for (unsigned i = 0; i < 1024; ++i) {
            rl_fast_creation receipt;
            if (rl_fast_writer_snapshot(p, &receipt))
                break;
        }
        return !pthread_join(worker, NULL) && t->remapped;
    }
    case DH_RECREATE: rl_fast_writer_created(WORDS, 252, SHADER, 48, WORDS + 220, 2); break;
    case DH_STOP: rl_fast_writer_stop(); break;
    case DH_ENTRY: f->start.vectors[4].value[63] ^= 1; break;
    case DH_FAILED: return false;
    case DH_REENTER: return !rl_orbis_pm4_run(p, UM_DCB + sizeof um_commands - 12, 3);
    default: break;
    }
    return true;
}

static bool dh_check(dh_event event, const char *expected)
{
    dh_fixture t = { .event = event };
    um_case *f = &t.f;
    g_c = boot_profile(NULL, true);
    if (!um_setup(f, false))
        return false;
    memcpy(t.stream, um_commands, sizeof um_commands);
    size_t n = UM_WORDS;
    switch (event) {
    case DH_SECOND:
        memcpy(t.stream + n, t.stream + n - 3, 12);
        n += 3;
        break;
    case DH_INDIRECT:
        t.stream[n - 3] = 0xc0032400;
        t.stream[n - 2] = 0;
        t.stream[n - 1] = t.stream[n] = 0x280;
        t.stream[n + 1] = 2;
        n += 2;
        break;
    case DH_UNKNOWN: t.stream[n - 3] = 0xc001fe00; break;
    case DH_FILLER: t.stream[n - 3] = 0x80000000; break;
    case DH_CHANGED: t.stream[12] ^= 1; break;
    default: break;
    }
    if (event >= DH_SECOND && event <= DH_CHANGED) {
        if (!rl_orbis_write(UM_DCB, t.stream, n * 4))
            return false;
        if (event != DH_CHANGED)
            f->input.prefix.commands = (rl_fast_words){ t.stream, n };
    }
    unsigned char saved[sizeof f->out];
    memset(&f->out, 0x5a, sizeof f->out);
    memcpy(saved, &f->out, sizeof saved);
    const char *why = rl_orbis_fast_unit_observe(&f->input, dh_capture, &t, &f->out);
    bool ok = expected ? why && !strcmp(why, expected) && !memcmp(saved, &f->out, sizeof saved) :
        !why && f->out.open == RL_FAST_UNIT_UNOBSERVED_WRITES && f->out.pin == &unit_build &&
        f->out.variant == &unit_build.candidate.variants[0] && f->out.snapshot.launch.count == 3;
    ok = ok && f->calls == (event >= DH_SECOND && event <= DH_CHANGED ? 0u : 1u);
    if (event == DH_THREAD || event == DH_REMAP)
        ok = ok && t.remapped;
    if (!ok)
        fprintf(stderr, "history event %u expected %s got %s calls %u\n", (unsigned)event,
                expected ? expected : "match", why ? why : "match", f->calls);
    rl_fast_writer_reset();
    return ok;
}

TEST(orbis_draw_history_command)
{
    bool caught_same_write = dh_check(DH_COMMAND, "history command write");
    CHECK(caught_same_write);
}

#define DH_TEST(name, event, reason) TEST(name) { CHECK(dh_check(event, reason)); }
DH_TEST(orbis_draw_history_stream, DH_GOOD, NULL)
DH_TEST(orbis_draw_history_header, DH_HEADER, "history header write")
DH_TEST(orbis_draw_history_code, DH_CODE, "history program write")
DH_TEST(orbis_draw_history_other, DH_OTHER, "history memory write")
DH_TEST(orbis_draw_history_set, DH_SET, "history register write")
DH_TEST(orbis_draw_history_raw, DH_RAW, "history register mutation")
DH_TEST(orbis_draw_history_observe, DH_OBSERVER, "history observer")
DH_TEST(orbis_draw_history_done, DH_DONE, "history observer")
DH_TEST(orbis_draw_history_read, DH_READ, "history callback mutation")
DH_TEST(orbis_draw_history_body, DH_BODY, "history callback mutation")
DH_TEST(orbis_draw_history_remap, DH_REMAP, "history remap")
DH_TEST(orbis_draw_history_thread, DH_THREAD, "history remap")
DH_TEST(orbis_draw_history_creation, DH_RECREATE, "history new creation")
DH_TEST(orbis_draw_history_stop, DH_STOP, "FAST untracked writer")
DH_TEST(orbis_draw_history_entry, DH_ENTRY, "unit start lane value")
DH_TEST(orbis_draw_history_second, DH_SECOND, "history second draw")
DH_TEST(orbis_draw_history_indirect, DH_INDIRECT, "history indirect draw")
DH_TEST(orbis_draw_history_unknown, DH_UNKNOWN, "history unknown packet")
DH_TEST(orbis_draw_history_filler, DH_FILLER, "history unknown packet")
DH_TEST(orbis_draw_history_changed, DH_CHANGED, "history command mutation")
DH_TEST(orbis_draw_history_failed, DH_FAILED, "history capture failed")
DH_TEST(orbis_draw_history_reenter, DH_REENTER, "history second draw")
#undef DH_TEST

static bool dh_unguarded(void *arg, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d)
{
    um_case *f = arg;
    if (k->opcode != RL_PM4_DRAW_INDEX_AUTO || d->count != 3 || ++f->calls != 1)
        return false;
    f->stop = rl_fast_writer_snapshot(p, &f->creation);
    return true;
}

TEST(orbis_draw_history_off)
{
    um_case f = { 0 };
    g_c = boot_profile(NULL, true);
    CHECK(um_setup(&f, false));
    rl_orbis_pm4_callbacks cb = { .user = &f, .draw = dh_unguarded };
    f.draw = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    CHECK(f.draw && rl_fast_writer_attach(f.draw));
    CHECK(rl_orbis_pm4_run(f.draw, UM_DCB, UM_WORDS));
    CHECK(f.calls == 1 && f.stop && !strcmp(f.stop, "FAST untracked writer"));
    um_end(&f);
}
