/** @file fast_unit_join_test.h
 * @brief One isolated history; profile refusals must not consume its guard. */
TEST(orbis_fast_unit_profile_join)
{
    dh_fixture t = { .event = DH_GOOD };
    um_case *f = &t.f;
    g_c = boot_profile(NULL, true);
    CHECK(um_setup(f, false));
    static const struct {
        const rl_fast_unit_pin *pin, *offer;
        const char *reason;
    } cases[] = {
        { &ul_build1, &ul_offer1, "FAST unit linked requires separate observations" },
        { &ul_build15, &ul_offer15, "FAST unit linked requires separate observations" },
        { &store_build, &store_offer, "FAST unit store requires separate observations" },
        { &store_build, &ul_offer1, "FAST unit linked plus store" },
        { &ul_build15, &store_offer, "FAST unit linked plus store" },
    };
    unsigned char saved[sizeof f->out];
    memset(&f->out, 0x5a, sizeof f->out);
    memcpy(saved, &f->out, sizeof saved);
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        rl_fast_unit_input input = f->input;
        input.pin = cases[i].pin;
        input.offer = cases[i].offer;
        const char *why = rl_orbis_fast_unit_observe(&input, dh_capture, &t, &f->out);
        fprintf(stderr, "UNITJOIN2 profile %u: %s\n", i, why ? why : "accepted");
        CHECK(why && !strcmp(why, cases[i].reason));
        CHECK(!f->calls && !memcmp(saved, &f->out, sizeof saved));
    }
    rl_fast_unit_input store = f->input;
    store.pin = &store_build;
    store.offer = &store_offer;
    const rl_fast_unit_link_input linked = { .seal = &ul_link1 };
    rl_fast_unit_linked_match rejected = { 0 };
    const char *mixed = rl_fast_unit_linked_compare(NULL, NULL, NULL, &store, &linked, &rejected);
    CHECK(mixed && !strcmp(mixed, "FAST unit linked plus store"));
    CHECK(!rejected.seal && !rejected.unit.pin && !rejected.unit.open);
    CHECK(!rl_orbis_fast_unit_observe(&f->input, dh_capture, &t, &f->out));
    CHECK(f->calls == 1 && f->out.pin == &unit_build && f->out.open == RL_FAST_UNIT_UNOBSERVED_WRITES);
    CHECK(f->out.start.row_count == 5 && !memcmp(f->out.start.values, f->start.values, sizeof f->start.values));
    for (unsigned i = 0; i < 5; ++i) {
        const rl_fast_vector *v = &f->out.start.vectors[i], *w = &f->start.vectors[i];
        CHECK(v->row.reg == w->row.reg && v->row.mask == w->row.mask);
        CHECK(!memcmp(v->value, w->value, sizeof v->value));
    }
    rl_fast_writer_reset();
    atomic_bool cancelled = false;
    rl_fast_inputs in = { .count = 1, .cancelled = &cancelled, .span = { { ur_span, 4 } } };
    rl_fast_token token = { 0 };
    const char *why = rl_fast_unit_run(&f->out, &in, &token);
    CHECK(why && !strcmp(why, "FAST unit request") && !token.data);
    rl_fast_unit_match both = f->out;
    both.open |= RL_FAST_UNIT_SEPARATE_OBSERVATIONS;
    why = rl_fast_unit_run(&both, &in, &token);
    CHECK(why && !strcmp(why, "FAST unit request") && !token.data);
    CHECK(f->out.open == RL_FAST_UNIT_UNOBSERVED_WRITES);
}
