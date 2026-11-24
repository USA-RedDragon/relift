/**
 * @file asound_scenario.h
 * @brief One libasound workload on the "null" PCM, built natively for i386
 * (asound_native.c) and on the host through the generated thunks
 * (asound_harness.c). Both print the same report. Every call happens in its
 * own statement before the printf that reports it.
 *
 * The includer defines gaddr, galloc, gp, snd(name, slots, n), snd64,
 * data_addr(name) (the guest address of an exported variable),
 * guest_err_fn (the guest address of a variadic function that calls
 * guest_err with its formatted message).
 */
#include <stdio.h>
#include <string.h>

#define SND(name, ...)                                                                             \
    ({                                                                                             \
        const uint32_t s_[] = {0, __VA_ARGS__};                                                    \
        snd(name, s_ + 1, sizeof s_ / 4 - 1);                                                      \
    })

/** @brief ALSA constants the scenario uses. */
enum {
    SND_PCM_STREAM_PLAYBACK = 0,
    SND_PCM_ACCESS_RW_INTERLEAVED = 3,
    SND_PCM_FORMAT_S16_LE = 2,
};

static uint32_t rd(gaddr a)
{
    uint32_t v;
    memcpy(&v, gp(a), 4);
    return v;
}

static gaddr gstr(const char *s)
{
    gaddr a = galloc(strlen(s) + 1);
    memcpy(gp(a), s, strlen(s) + 1);
    return a;
}

static const char *cs(uint32_t a)
{
    return a ? (const char *)gp(a) : "(null)";
}

static int err_calls;

/** @brief The guest's error handler body: reports the formatted message. */
static void guest_err(const char *function, int err, const char *msg)
{
    err_calls++;
    printf("error handler: %s err=%d: %s\n", function, err, msg);
}

static void scenario(void)
{
    printf("version %s\n", cs(SND("snd_asoundlib_version")));
    printf("strerror %s\n", cs(SND("snd_strerror", (uint32_t)-22)));
    printf("format %s width %d physical %d value %d\n", cs(SND("snd_pcm_format_name", SND_PCM_FORMAT_S16_LE)),
           (int)SND("snd_pcm_format_width", SND_PCM_FORMAT_S16_LE),
           (int)SND("snd_pcm_format_physical_width", 32), (int)SND("snd_pcm_format_value", gstr("S24_3LE")));

    gaddr pp = galloc(4);
    int r = (int)SND("snd_pcm_open", pp, gstr("null"), SND_PCM_STREAM_PLAYBACK, 0);
    gaddr pcm = rd(pp);
    printf("open null %d\n", r);
    gaddr hwp = galloc(4);
    r = (int)SND("snd_pcm_hw_params_malloc", hwp);
    gaddr hw = rd(hwp);
    int any = (int)SND("snd_pcm_hw_params_any", pcm, hw);
    int acc = (int)SND("snd_pcm_hw_params_set_access", pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
    int fmt = (int)SND("snd_pcm_hw_params_set_format", pcm, hw, SND_PCM_FORMAT_S16_LE);
    int ch = (int)SND("snd_pcm_hw_params_set_channels", pcm, hw, 2);
    gaddr rate = galloc(4), dir = galloc(4), frames = galloc(4);
    memcpy(gp(rate), &(uint32_t){44100}, 4);
    int rt = (int)SND("snd_pcm_hw_params_set_rate_near", pcm, hw, rate, dir);
    memcpy(gp(frames), &(uint32_t){4096}, 4);
    int bs = (int)SND("snd_pcm_hw_params_set_buffer_size_near", pcm, hw, frames);
    int hwr = (int)SND("snd_pcm_hw_params", pcm, hw);
    printf("hw params %d %d %d %d %d rate %u dir %d %d buffer %u %d\n", r, any, acc, fmt, ch, rd(rate),
           (int)rd(dir), rt, rd(frames), bs);
    printf("hw params applied %d\n", hwr);
    gaddr period = galloc(4);
    int gp_r = (int)SND("snd_pcm_hw_params_get_period_size", hw, period, dir);
    printf("period %u %d\n", rd(period), gp_r);
    gaddr pcmbuf = galloc(4 * 256);
    for (int i = 0; i < 512; i++)
        memcpy(gp(pcmbuf) + 2 * i, &(int16_t){(int16_t)(i * 97)}, 2);
    long wrote = (long)(int32_t)SND("snd_pcm_writei", pcm, pcmbuf, 256);
    printf("writei %ld state %d\n", wrote, (int)SND("snd_pcm_state", pcm));
    gaddr avail = galloc(4);
    gaddr delay = galloc(4);
    int ad = (int)SND("snd_pcm_avail_delay", pcm, avail, delay);
    printf("avail_delay %d\n", ad);

    gaddr outp = galloc(4);
    r = (int)SND("snd_output_buffer_open", outp);
    gaddr out = rd(outp);
    int pr = (int)SND("snd_output_printf", out, gstr("x=%d s=%s f=%.2f|"), 42, gstr("str"), 0, 0x40091eb8);
    int dump = (int)SND("snd_pcm_dump", pcm, out);
    gaddr str = galloc(4);
    size_t len = SND("snd_output_buffer_string", out, str);
    printf("output %d printf %d dump %d length %u\n%s\n", r, pr, dump, (unsigned)len, cs(rd(str)));
    SND("snd_output_close", out);

    gaddr chm = SND("snd_pcm_query_chmaps", pcm);
    printf("chmaps %d\n", chm != 0);
    if (chm)
        SND("snd_pcm_free_chmaps", chm);
    SND("snd_pcm_hw_params_free", hw);
    printf("close %d\n", (int)SND("snd_pcm_close", pcm));

    int up = (int)SND("snd_config_update");
    gaddr cfg = rd(data_addr("snd_config"));
    printf("config update %d config set %d\n", up, cfg != 0);
    gaddr node = galloc(4);
    int sv = (int)SND("snd_config_searchv", cfg, node, gstr("pcm"), gstr("null"), 0);
    printf("searchv pcm.null %d found %d\n", sv, rd(node) != 0);
    gaddr idp = galloc(4);
    int id = (int)SND("snd_config_get_id", rd(node), idp);
    printf("node id %d %s\n", id, cs(rd(idp)));
    gaddr types = data_addr("snd_seq_event_types");
    printf("seq event types %08x %08x\n", rd(types), rd(types + 4));

    SND("snd_lib_error_set_handler", guest_err_fn());
    r = (int)SND("snd_pcm_open", pp, gstr("relift_no_such_pcm"), SND_PCM_STREAM_PLAYBACK, 0);
    printf("open missing %d handler calls %d\n", r, err_calls > 0);
    SND("snd_lib_error_set_handler", 0);
}
