#define RL_WASM_JSPI 1
#include "nds_int.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define rl_channel_open test_channel_open
#include "../nds.c"
#undef rl_channel_open
#include "../channel.c"

static rl_nds machine;
static uint8_t image[] = {0x12, 0x34, 0x56};
static char target[RL_FILE_SAVE_PATH_CAP];

void rl_settings_set_app(const char *s) { (void)s; }
void nds_declare_device_settings(void) {}
void rl_input_dead_zone(rl_input_snapshot *s) { (void)s; }
bool rl_settings_port_default(rl_setting_def *def, const char *text, char **selected)
{
    (void)def;
    *selected = strdup(text ? text : "");
    return *selected != NULL;
}
uint64_t rl_frame_count(void) { return 0; }
bool rl_ports_script_value(const char *p, const char *c, float *v) { (void)p; (void)c; (void)v; return false; }
int rl_settings_apply_sets(int argc, char *const *argv)
{
    assert(argc == 3 && !strcmp(argv[1], "--relift-set") && !strcmp(argv[2], "bind.p1.b=key:f"));
    return rl_ports_apply_setting("bind.p1.b", "key:f");
}
int rl_settings_load_file(const char *s) { (void)s; return 0; }
const rl_cpu_desc *rl_arm32_cpu(void) { return NULL; }
int rl_core_init(const rl_guest_desc *g, const rl_cpu_desc *c) { (void)g; (void)c; return 0; }
int rl_nds_run_init(rl_nds_run *r, const rl_nds_program *p) { memset(r, 0, sizeof *r); r->m = &machine; r->p = p; return 0; }
void rl_nds_run_free(rl_nds_run *r) { (void)r; }
int rl_mods_attach(const rl_mods *m, rl_mod_read_fn *r, rl_mod_write_fn *w, void *u) { (void)m; (void)r; (void)w; (void)u; return 0; }
bool rl_at_process_exit(void (*fn)(void)) { (void)fn; return true; }
void rl_nds_set_frame_hook(rl_nds *m, rl_nds_frame_fn *fn, void *u) { (void)m; (void)fn; (void)u; }
void rl_nds_set_power_off_hook(rl_nds *m, rl_nds_power_off_fn *fn, void *u) { (void)m; (void)fn; (void)u; }
void rl_sched_post(rl_sched *s, rl_event *e, uint64_t t) { (void)s; (void)e; (void)t; }
void nds_slot1_dispose(rl_nds *m) { (void)m; }
const char *rl_setting_str(const char *s) { (void)s; return ""; }
const char *rl_settings_app(void) { return "relift"; }
bool rl_settings_user_dir(char *s, size_t n, const char *a) { (void)s; (void)n; (void)a; return false; }
uint32_t rl_nds_audio_take(rl_nds *m, int16_t *p, uint32_t n) { (void)m; (void)p; (void)n; return 0; }
void rl_process_exit(uint32_t code) { (void)code; abort(); }
void rl_nds_frame_rgb(const uint32_t *p, uint8_t *r) { (void)p; (void)r; }
bool rl_nds_peek(rl_nds *m, unsigned c, uint32_t a, unsigned n, uint32_t *o) { (void)m; (void)c; (void)a; (void)n; (void)o; return false; }
static rl_nds_input received;
void rl_nds_set_input(rl_nds *m, const rl_nds_input *i) { assert(m == &machine); received = *i; }
bool nds_bk_set(nds_backup *b, nds_bk_kind k, uint32_t n) { (void)b; (void)k; (void)n; abort(); }
bool test_channel_open(void)
{
    static unsigned char commands[] = {
        'E',0,0,0,16,0,0,0,RL_WIRE_HID_KEY,0,0,0,9,0,0,0,1,0,0,0,0,0,0,0,
        'K',0,0,0,4,0,0,0,1,16,47,90,
    };
    in = fmemopen(commands, sizeof commands, "rb");
    return in != NULL;
}

static void send_flush(void)
{
    unsigned char commands[] = {'F',0,0,0,0,0,0,0,'K',0,0,0,4,0,0,0,0,0,0,0};
    uint32_t keys;
    fclose(in);
    in = fmemopen(commands, sizeof commands, "rb");
    assert(in && rl_channel_keys(&keys));
}

int rl_nds_run_start(rl_nds_run *run)
{
    (void)run;
    assert(received.keys == 2 && received.touch && received.touch_x == 47 && received.touch_y == 90);
    assert(rl_ports_find("p1", "swap") == RL_PORT_NONE && rl_ports_find("p1", "layout") == RL_PORT_NONE);
    rl_nds_slot1_dirty(&machine, 0);
    assert(rl_nds_save_dirty(&machine));
    assert(mkdir(target, 0700) == 0);
    send_flush();
    assert(rl_nds_save_dirty(&machine));
    assert(rmdir(target) == 0);
    send_flush();
    assert(!rl_nds_save_dirty(&machine));
    FILE *f = fopen(target, "rb");
    uint8_t got[sizeof image];
    assert(f && fread(got, 1, sizeof got, f) == sizeof got && !memcmp(got, image, sizeof image));
    assert(fclose(f) == 0);
    return 0;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    assert(snprintf(target, sizeof target, "%s/cart.sav", argv[1]) > 0);
    machine.slot1.save_data = image;
    machine.slot1.save_size = sizeof image;
    rl_nds_program program = {0};
    program.save = target;
    char *args[] = {"program", "--relift-set", "bind.p1.b=key:f", NULL};
    assert(rl_nds_main(&program, 3, args) == 0);
    send_flush();
    assert(!on_flush);
    active = &machine;
    rl_channel_on_flush(save_now);
    end_run();
    assert(!on_flush && !active);
    rl_nds_slot1_dirty(&machine, 0);
    send_flush();
    assert(rl_nds_save_dirty(&machine));
    fclose(in);
    assert(unlink(target) == 0);
    puts("NDS F flush: failure retains dirty; retry writes and clears; callback removed");
    return 0;
}
