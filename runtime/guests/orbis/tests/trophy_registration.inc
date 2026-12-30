static const char trophy_option[] = "trophy2-offline-registration";
static const char trophy_api[] = "sceNpTrophy2RegisterContext";
#define TROPHY_HEADER "{\"trophySetVersion\":\"2.1\",\"trophyDefinitionRevision\":4,"
static const char trophy_conf[] = TROPHY_HEADER "\"trophyNpCommId\":\"SAMPLE_01\",\"trophies\":["
    "{\"id\":\"003\",\"grade\":\"B\",\"hidden\":false,\"platinumTrophyId\":\"7\","
    "\"unlockCondition\":{\"progressive\":true,\"locations\":[{\"unlockType\":\"sample\",\"platform\":[\"test\"]}]}},"
    "{\"id\":\"7\",\"grade\":\"P\",\"hidden\":true}]}";
static const char trophy_meta[] = TROPHY_HEADER "\"metadata\":{\"trophyMetadata\":[{\"id\":\"3\",\"name\":\"First\"},"
    "{\"id\":\"7\",\"name\":\"Second\"}]},\"trophyNpCommId\":\"SAMPLE_01\"}";

static void trophy_write(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite(text, 1, strlen(text), f), strlen(text));
    CHECK_EQ(fclose(f), 0);
}

static void trophy_tree(const char *root, char conf[PATH_MAX], char meta[PATH_MAX])
{
    const char *parts[] = { "sce_sys", "sce_sys/trophy4", "sce_sys/trophy4/trophy27" };
    for (size_t i = 0; i < 3; ++i) {
        CHECK(snprintf(conf, PATH_MAX, "%s/%s", root, parts[i]) < PATH_MAX);
        CHECK_EQ(mkdir(conf, 0700), 0);
    }
    CHECK(snprintf(conf, PATH_MAX, "%s/%s/tropconf.json", root, parts[2]) < PATH_MAX);
    CHECK(snprintf(meta, PATH_MAX, "%s/%s/tropmeta_en-US.json", root, parts[2]) < PATH_MAX);
    trophy_write(conf, trophy_conf);
    trophy_write(meta, trophy_meta);
}

static int trophy_session(void *root)
{
    if (rl_orbis_init_ps5_space(root, false, 0) ||
        rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE) ||
        H1("sceUserServiceInitialize", 0) || H2("sceNpTrophy2CreateContext", DATA, 1) ||
        H1("sceNpTrophy2CreateHandle", DATA + 8) ||
        setenv("RELIFT_ORBIS_ASSUME", "sceNpTrophy2RegisterContext,trophy2-offline-registration", 1))
        return 2;
    return 0;
}

static int trophy_launch(void *root)
{
    if (trophy_session(root))
        return 2;
    uint64_t result = H3(trophy_api, 1, 1, 0);
    return !result ? 0 : result == UINT32_C(0x8055060a) ? 1 : 3;
}

TEST(orbis_ps5_offline_trophy_catalog_registers_once_per_context)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-tr-XXXXXX"));
    char conf[PATH_MAX], meta[PATH_MAX];
    trophy_tree(dir.path, conf, meta);
    CHECK_EQ(trophy_session(dir.path), 0);
    CHECK_EQ(H3(trophy_api, 1, 1, 0), 0);
    CHECK(offline_named_stop((struct offline_refusal_case){ trophy_api, trophy_option, { 1, 2, 0 } }));
    CHECK(offline_named_stop((struct offline_refusal_case){ trophy_api, trophy_option, { 1, 1, 1 } }));
    CHECK(offline_named_stop((struct offline_refusal_case){ trophy_api, "trophy2-offline-registration-suffix", { 1, 1, 0 } }));
    CHECK_EQ(unlink(conf), 0);
    CHECK_EQ(H3(trophy_api, 1, 1, 0), 0);
    CHECK_EQ(H1("sceNpTrophy2DestroyContext", 1), 0);
    CHECK(offline_named_stop((struct offline_refusal_case){ trophy_api, trophy_option, { 1, 1, 0 } }));
    CHECK_EQ(H2("sceNpTrophy2CreateContext", DATA, 1), 0);
    CHECK_EQ(H3(trophy_api, 2, 1, 0), UINT32_C(0x8055060a));
    trophy_write(conf, trophy_conf);
    CHECK(!setenv("RELIFT_ORBIS_ASSUME", trophy_option, 1));
    CHECK_EQ(H3(trophy_api, 2, 1, 0), 0);
    CHECK_EQ(H1("sceNpTrophy2DestroyHandle", 1), 0);
    CHECK(offline_named_stop((struct offline_refusal_case){ trophy_api, trophy_option, { 2, 1, 0 } }));
    CHECK_EQ(H1("sceNpTrophy2DestroyContext", 2), 0);
    CHECK(!unsetenv("RELIFT_ORBIS_ASSUME"));
}

TEST(orbis_ps5_offline_trophy_catalog_reloads_and_rejects_invalid_sets)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-tr-XXXXXX"));
    char conf[PATH_MAX], meta[PATH_MAX], log[4096], other[PATH_MAX];
    trophy_tree(dir.path, conf, meta);
    CHECK_EQ(in_child(trophy_launch, dir.path, log, sizeof log), 0);
    CHECK(strstr(log, trophy_option));
    CHECK_EQ(in_child(trophy_launch, dir.path, log, sizeof log), 0);
    const char *bad[] = {
        TROPHY_HEADER "\"trophyNpCommId\":\"SAMPLE_01\",\"trophies\":[]}",
        TROPHY_HEADER "\"trophyNpCommId\":\"SAMPLE_01\",\"trophies\":[{\"id\":\"7\",\"grade\":\"B\"},{\"id\":\"07\",\"grade\":\"G\"}]}",
        TROPHY_HEADER "\"trophyNpCommId\":\"SAMPLE_01\",\"trophies\":[{\"id\":\"5\",\"grade\":\"G\"}]} junk",
        TROPHY_HEADER "\"trophyNpCommId\":\"SAMPLE_01\",\"trophies\":[{\"id\":\"3\",\"id\":\"7\",\"grade\":\"G\"}]}",
        TROPHY_HEADER "\"trophyNpCommId\":\"SAMPLE_01\",\"trophies\":[{\"id\":\"3\",\"grade\":\"B\",\"platinumTrophyId\":\"none\"},"
        "{\"id\":\"7\",\"grade\":\"P\"}]}",
        TROPHY_HEADER "\"trophyNpCommId\":\"SAMPLE_01\",\"trophies\":[{\"id\":\"3\",\"grade\":\"B\",\"unlockCondition\":{\"progressive\":3}},"
        "{\"id\":\"7\",\"grade\":\"P\"}]}",
        TROPHY_HEADER "\"trophyNpCommId\":\"SAMPLE_01\",\"trophies\":[{\"id\":\"3\",\"grade\":\"B\",\"platinumTrophyId\":\"2\"},"
        "{\"id\":\"7\",\"grade\":\"P\"}]}",
        "not a plain catalog"
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
        trophy_write(conf, bad[i]);
        CHECK_EQ(in_child(trophy_launch, dir.path, log, sizeof log), 1);
    }
    trophy_write(conf, trophy_conf);
    char changed[sizeof trophy_meta];
    const char *fields[] = { "SAMPLE_01", "2.1", "4,", "7" };
    for (size_t i = 0; i < sizeof fields / sizeof *fields; ++i) {
        memcpy(changed, trophy_meta, sizeof changed);
        char *field = strstr(changed, fields[i]);
        CHECK(field != NULL);
        *field = '9';
        trophy_write(meta, changed);
        CHECK_EQ(in_child(trophy_launch, dir.path, log, sizeof log), 1);
    }
    CHECK_EQ(unlink(meta), 0);
    CHECK_EQ(symlink(conf, meta), 0);
    CHECK_EQ(in_child(trophy_launch, dir.path, log, sizeof log), 1);
    CHECK_EQ(unlink(meta), 0);
    trophy_write(meta, trophy_meta);
    CHECK(snprintf(other, sizeof other, "%s/sce_sys/trophy4/trophy32", dir.path) < PATH_MAX);
    CHECK_EQ(mkdir(other, 0700), 0);
    CHECK_EQ(in_child(trophy_launch, dir.path, log, sizeof log), 1);
}

#undef TROPHY_HEADER
