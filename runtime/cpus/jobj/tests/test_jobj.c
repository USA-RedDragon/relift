/**
 * @file test_jobj.c
 * @brief The shared Java object model over a hand-written class table that is no real class library: the core
 * java.lang classes with the field layout jobj reads (Harmony's String with value, offset, count and hashCode), the
 * exceptions it throws, primitive and reference arrays, and a test hierarchy with an interface, a vtable and static
 * initializers. This binary links the core and jobj only.
 */
#include "runner.h"

#include "jobj_int.h"

#include <stdlib.h>

enum {
    C_OBJECT, C_STRING, C_CLASS, C_THROWABLE, C_EXCEPTION, C_RUNTIME, C_ERROR, C_THREAD, C_WEAKREF,
    C_AZ, C_AB, C_AC, C_AS, C_AI, C_AJ, C_AF, C_AD,
    C_PZ, C_PB, C_PC, C_PS, C_PI, C_PJ, C_PF, C_PD,
    C_CLONEABLE, C_SERIALIZABLE,
    C_NPE, C_ARITH, C_IOOBE, C_AIOOBE, C_ASE, C_CCE, C_NASE, C_VME, C_OOME, C_IMSE, C_INTERRUPTED, C_IAE, C_ITSE,
    C_CNFE, C_LINKAGE, C_NCDFE, C_ICCE, C_NSFE, C_NSME, C_AME, C_IAERR, C_IERR, C_EIIE, C_SOE, C_CNSE, C_IEXC,
    C_IAEXC,
    C_DRAWABLE, C_BASE, C_DERIVED, C_ABSTRACT, C_NOCTOR, C_THROWCTOR, C_INITOK, C_INITSUB, C_INITFAIL, C_INITERR,
    C_INITREC, C_INITFAILSUB, C_MYERROR,
    C_AOBJECT, C_ASTRING, C_AAI, C_AASTRING, C_ABASE, C_ADERIVED, C_ACLONEABLE, C_AAOBJECT,
    C_COUNT
};

static rl_j_class cls[C_COUNT];
static rl_j_class_state st[C_COUNT];
static const rl_j_class *table[C_COUNT];
static rl_j_library lib;

static const rl_j_class *const no_ifaces[1];
static const rl_j_class *ifaces_throwable[1];
static const rl_j_class *ifaces_array[2];
static const rl_j_class *ifaces_base[3];
static const uint32_t refs_string[1] = { 8 };

static int log_n;
static char log_buf[16][32];

static void note(const char *what)
{
    if (log_n < 16)
        snprintf(log_buf[log_n++], sizeof log_buf[0], "%s", what);
}

static void base_a(void) { note("base_a"); }
static void base_b(void) { note("base_b"); }
static void derived_b(void) { note("derived_b"); }
static void draw_base(void) { note("draw_base"); }
static void draw_derived(void) { note("draw_derived"); }

static const rl_j_code vt_base[2] = { base_a, base_b };
static const rl_j_code vt_derived[3] = { base_a, derived_b, NULL };
static const rl_j_code it_base_draw[1] = { draw_base };
static const rl_j_code it_derived_draw[1] = { draw_derived };
static rl_j_itable itables_base[3];
static rl_j_itable itables_derived[3];

static uint8_t statics_initok[8];
static int clinit_runs;

static void clinit_ok(rl_j_env *e)
{
    (void)e;
    clinit_runs++;
    note("initok");
    statics_initok[0] = 42;
}

static void clinit_sub(rl_j_env *e)
{
    (void)e;
    note("initsub");
}

static void clinit_fail(rl_j_env *e)
{
    clinit_runs++;
    rl_j_throw_new(e, &cls[C_RUNTIME], "boom");
}

static void clinit_err(rl_j_env *e) { rl_j_throw_new(e, &cls[C_MYERROR], "fatal"); }

static void clinit_rec(rl_j_env *e)
{
    clinit_runs++;
    rl_j_class_init(e, &cls[C_INITREC]);
    note(e->exc ? "rec-exc" : "rec-ok");
}

static void init0_base(rl_j_env *e, rl_j_ref obj)
{
    (void)e;
    jobj_set32(obj, 8, 7);
}

static void init0_throw(rl_j_env *e, rl_j_ref obj)
{
    (void)obj;
    rl_j_throw_new(e, &cls[C_IAE], "ctor");
}

static void def(int id, const char *name, uint32_t flags, int super, uint32_t size)
{
    cls[id] = (rl_j_class){
        .name = name,
        .id = (uint32_t)id,
        .flags = flags,
        .super = super < 0 ? NULL : &cls[super],
        .interfaces = no_ifaces,
        .size = size,
        .state = &st[id],
    };
    table[id] = &cls[id];
}

static void def_array(int id, const char *name, int element, uint32_t size)
{
    def(id, name,
        RL_J_CLASS_ARRAY | RL_J_CLASS_FINAL | (cls[element].flags & RL_J_CLASS_PRIMITIVE ? 0u : RL_J_CLASS_REFS),
        C_OBJECT, 0);
    cls[id].element = &cls[element];
    cls[id].element_size = size;
    cls[id].interfaces = ifaces_array;
    cls[id].interface_count = 2;
}

static void def_exc(int id, const char *name, int super)
{
    def(id, name, RL_J_CLASS_REFS, super, 16);
    cls[id].interfaces = ifaces_throwable;
    cls[id].interface_count = 1;
}

static void build_table(void)
{
    def(C_OBJECT, "java/lang/Object", 0, -1, 8);
    def(C_STRING, "java/lang/String", RL_J_CLASS_FINAL | RL_J_CLASS_REFS, C_OBJECT, 24);
    cls[C_STRING].refs = refs_string;
    cls[C_STRING].ref_count = 1;
    def(C_CLASS, "java/lang/Class", RL_J_CLASS_FINAL, C_OBJECT, 8);
    def(C_THROWABLE, "java/lang/Throwable", RL_J_CLASS_REFS, C_OBJECT, 16);
    def_exc(C_EXCEPTION, "java/lang/Exception", C_THROWABLE);
    def_exc(C_RUNTIME, "java/lang/RuntimeException", C_EXCEPTION);
    def_exc(C_ERROR, "java/lang/Error", C_THROWABLE);
    def(C_THREAD, "java/lang/Thread", 0, C_OBJECT, 16);
    def(C_WEAKREF, "java/lang/ref/WeakReference", RL_J_CLASS_REFS | RL_J_CLASS_WEAK, C_OBJECT, 16);
    static const char *const pn[8] = { "Z", "B", "C", "S", "I", "J", "F", "D" };
    static const char *const an[8] = { "[Z", "[B", "[C", "[S", "[I", "[J", "[F", "[D" };
    static const uint32_t ps[8] = { 1, 1, 2, 2, 4, 8, 4, 8 };
    for (int i = 0; i < 8; i++)
        def(C_PZ + i, pn[i], RL_J_CLASS_PRIMITIVE | RL_J_CLASS_FINAL, -1, 0);
    def(C_CLONEABLE, "java/lang/Cloneable", RL_J_CLASS_INTERFACE | RL_J_CLASS_ABSTRACT, -1, 0);
    def(C_SERIALIZABLE, "java/io/Serializable", RL_J_CLASS_INTERFACE | RL_J_CLASS_ABSTRACT, -1, 0);
    ifaces_array[0] = &cls[C_CLONEABLE];
    ifaces_array[1] = &cls[C_SERIALIZABLE];
    ifaces_throwable[0] = &cls[C_SERIALIZABLE];
    for (int i = 0; i < 8; i++)
        def_array(C_AZ + i, an[i], C_PZ + i, ps[i]);
    def_exc(C_NPE, "java/lang/NullPointerException", C_RUNTIME);
    def_exc(C_ARITH, "java/lang/ArithmeticException", C_RUNTIME);
    def_exc(C_IOOBE, "java/lang/IndexOutOfBoundsException", C_RUNTIME);
    def_exc(C_AIOOBE, "java/lang/ArrayIndexOutOfBoundsException", C_IOOBE);
    def_exc(C_ASE, "java/lang/ArrayStoreException", C_RUNTIME);
    def_exc(C_CCE, "java/lang/ClassCastException", C_RUNTIME);
    def_exc(C_NASE, "java/lang/NegativeArraySizeException", C_RUNTIME);
    def_exc(C_VME, "java/lang/VirtualMachineError", C_ERROR);
    def_exc(C_OOME, "java/lang/OutOfMemoryError", C_VME);
    def_exc(C_IMSE, "java/lang/IllegalMonitorStateException", C_RUNTIME);
    def_exc(C_INTERRUPTED, "java/lang/InterruptedException", C_EXCEPTION);
    def_exc(C_IAE, "java/lang/IllegalArgumentException", C_RUNTIME);
    def_exc(C_ITSE, "java/lang/IllegalThreadStateException", C_IAE);
    def_exc(C_CNFE, "java/lang/ClassNotFoundException", C_EXCEPTION);
    def_exc(C_LINKAGE, "java/lang/LinkageError", C_ERROR);
    def_exc(C_NCDFE, "java/lang/NoClassDefFoundError", C_LINKAGE);
    def_exc(C_ICCE, "java/lang/IncompatibleClassChangeError", C_LINKAGE);
    def_exc(C_NSFE, "java/lang/NoSuchFieldError", C_ICCE);
    def_exc(C_NSME, "java/lang/NoSuchMethodError", C_ICCE);
    def_exc(C_AME, "java/lang/AbstractMethodError", C_ICCE);
    def_exc(C_IAERR, "java/lang/IllegalAccessError", C_ICCE);
    def_exc(C_IERR, "java/lang/InstantiationError", C_ICCE);
    def_exc(C_EIIE, "java/lang/ExceptionInInitializerError", C_LINKAGE);
    def_exc(C_SOE, "java/lang/StackOverflowError", C_VME);
    def_exc(C_CNSE, "java/lang/CloneNotSupportedException", C_EXCEPTION);
    def_exc(C_IEXC, "java/lang/InstantiationException", C_EXCEPTION);
    def_exc(C_IAEXC, "java/lang/IllegalAccessException", C_EXCEPTION);
    cls[C_THROWABLE].interfaces = ifaces_throwable;
    cls[C_THROWABLE].interface_count = 1;

    def(C_DRAWABLE, "test/Drawable", RL_J_CLASS_INTERFACE | RL_J_CLASS_ABSTRACT, -1, 0);
    def(C_BASE, "test/Base", RL_J_CLASS_REFS, C_OBJECT, 16);
    ifaces_base[0] = &cls[C_DRAWABLE];
    ifaces_base[1] = &cls[C_CLONEABLE];
    cls[C_BASE].interfaces = ifaces_base;
    cls[C_BASE].interface_count = 2;
    cls[C_BASE].vtable = vt_base;
    cls[C_BASE].vtable_count = 2;
    itables_base[0] = (rl_j_itable){ &cls[C_DRAWABLE], it_base_draw };
    itables_base[1] = (rl_j_itable){ &cls[C_CLONEABLE], NULL };
    cls[C_BASE].itables = itables_base;
    cls[C_BASE].init0 = init0_base;
    def(C_DERIVED, "test/Derived", RL_J_CLASS_REFS, C_BASE, 24);
    cls[C_DERIVED].interfaces = ifaces_base;
    cls[C_DERIVED].interface_count = 2;
    cls[C_DERIVED].vtable = vt_derived;
    cls[C_DERIVED].vtable_count = 3;
    itables_derived[0] = (rl_j_itable){ &cls[C_DRAWABLE], it_derived_draw };
    itables_derived[1] = (rl_j_itable){ &cls[C_CLONEABLE], NULL };
    cls[C_DERIVED].itables = itables_derived;
    def(C_ABSTRACT, "test/Abstract", RL_J_CLASS_ABSTRACT, C_OBJECT, 8);
    cls[C_ABSTRACT].init0 = init0_base;
    def(C_NOCTOR, "test/NoCtor", 0, C_OBJECT, 8);
    def(C_THROWCTOR, "test/ThrowCtor", 0, C_OBJECT, 8);
    cls[C_THROWCTOR].init0 = init0_throw;
    def(C_INITOK, "test/InitOk", RL_J_CLASS_CLINIT, C_OBJECT, 8);
    cls[C_INITOK].clinit = clinit_ok;
    cls[C_INITOK].statics = statics_initok;
    cls[C_INITOK].statics_size = sizeof statics_initok;
    def(C_INITSUB, "test/InitSub", RL_J_CLASS_CLINIT, C_INITOK, 8);
    cls[C_INITSUB].clinit = clinit_sub;
    def(C_INITFAIL, "test/InitFail", RL_J_CLASS_CLINIT, C_OBJECT, 8);
    cls[C_INITFAIL].clinit = clinit_fail;
    def(C_INITERR, "test/InitErr", RL_J_CLASS_CLINIT, C_OBJECT, 8);
    cls[C_INITERR].clinit = clinit_err;
    def(C_INITREC, "test/InitRec", RL_J_CLASS_CLINIT, C_OBJECT, 8);
    cls[C_INITREC].clinit = clinit_rec;
    def(C_INITFAILSUB, "test/InitFailSub", RL_J_CLASS_CLINIT, C_INITFAIL, 8);
    cls[C_INITFAILSUB].clinit = clinit_sub;
    def_exc(C_MYERROR, "test/MyError", C_ERROR);

    def_array(C_AOBJECT, "[Ljava/lang/Object;", C_OBJECT, 4);
    def_array(C_ASTRING, "[Ljava/lang/String;", C_STRING, 4);
    def_array(C_AAI, "[[I", C_AI, 4);
    def_array(C_AASTRING, "[[Ljava/lang/String;", C_ASTRING, 4);
    def_array(C_ABASE, "[Ltest/Base;", C_BASE, 4);
    def_array(C_ADERIVED, "[Ltest/Derived;", C_DERIVED, 4);
    def_array(C_ACLONEABLE, "[Ljava/lang/Cloneable;", C_CLONEABLE, 4);
    def_array(C_AAOBJECT, "[[Ljava/lang/Object;", C_AOBJECT, 4);

    lib = (rl_j_library){
        .object = &cls[C_OBJECT],
        .string = &cls[C_STRING],
        .klass = &cls[C_CLASS],
        .thread = &cls[C_THREAD],
        .throwable = &cls[C_THROWABLE],
        .weak_reference = &cls[C_WEAKREF],
        .array_z = &cls[C_AZ],
        .array_b = &cls[C_AB],
        .array_c = &cls[C_AC],
        .array_s = &cls[C_AS],
        .array_i = &cls[C_AI],
        .array_j = &cls[C_AJ],
        .array_f = &cls[C_AF],
        .array_d = &cls[C_AD],
        .string_value = 8,
        .string_offset = 12,
        .string_count = 16,
        .string_hash = 20,
        .throwable_message = 8,
        .reference_referent = 8,
        .thread_handle = 8,
        .null_pointer = &cls[C_NPE],
        .arithmetic = &cls[C_ARITH],
        .array_index = &cls[C_AIOOBE],
        .array_store = &cls[C_ASE],
        .class_cast = &cls[C_CCE],
        .negative_size = &cls[C_NASE],
        .out_of_memory = &cls[C_OOME],
        .illegal_monitor_state = &cls[C_IMSE],
        .interrupted = &cls[C_INTERRUPTED],
        .illegal_thread_state = &cls[C_ITSE],
        .class_not_found = &cls[C_CNFE],
        .no_class_def_found = &cls[C_NCDFE],
        .no_such_field = &cls[C_NSFE],
        .no_such_method = &cls[C_NSME],
        .abstract_method = &cls[C_AME],
        .incompatible_class_change = &cls[C_ICCE],
        .illegal_access = &cls[C_IAERR],
        .instantiation = &cls[C_IERR],
        .exception_in_initializer = &cls[C_EIIE],
        .stack_overflow = &cls[C_SOE],
    };
}

static const char str0[] = "hello";
static const char str1[] = { 'a', (char)0xC0, (char)0x80, 'b' };
static const char str2[] = { (char)0xED, (char)0xA0, (char)0xBD, (char)0xED, (char)0xB8, (char)0x80 };
static const char str3[] = "hello";
static const char str4[] = { (char)0xC3, (char)0xA9, (char)0xE2, (char)0x82, (char)0xAC };
static const char *const strings[5] = { str0, str1, str2, str3, str4 };
static const uint32_t string_lengths[5] = { 5, 4, 6, 5, 5 };

static rl_j_program prog;

static const rl_guest_desc test_guest = {
    .name = "jobj-test",
    .page_size = 0x1000,
    .address_bits = 40,
    .tick_hz = 1000000000,
};

static const rl_cpu_desc test_cpu = {
    .name = "jobj-test",
    .ctx_size = sizeof(rl_ctx_common),
    .ctx_align = 16,
};

static struct {
    const char *name;
    const uint8_t *data;
    size_t len;
    char asked[64];
} res;

static bool resource_hook(void *user, const char *name, const uint8_t **data, size_t *len)
{
    (void)user;
    snprintf(res.asked, sizeof res.asked, "%s", name);
    if (!res.name || strcmp(name, res.name))
        return false;
    *data = res.data;
    *len = res.len;
    return true;
}

static void walker(rl_j_env *e, void (*each)(void *, const rl_j_class *, const char *, const char *, int32_t),
                   void *user)
{
    (void)e;
    each(user, &cls[C_BASE], "inner", "Base.java", 10);
    each(user, &cls[C_DERIVED], "outer", "Derived.java", 20);
}

static rl_j_config config(uint64_t limit)
{
    return (rl_j_config){ .heap_limit = limit, .resource = resource_hook, .walker = walker };
}

static void make_prog(void)
{
    build_table();
    prog = (rl_j_program){
        .classes = table,
        .class_count = C_COUNT,
        .strings = strings,
        .string_lengths = string_lengths,
        .string_count = 5,
        .lib = &lib,
    };
}

static rl_j_env *boot_with(rl_j_config c)
{
    make_prog();
    if (rl_core_init(&test_guest, &test_cpu) != 0 || rl_j_init(&prog, &c) != 0)
        return NULL;
    return rl_j_main_env();
}

static rl_j_env *boot(void) { return boot_with(config(1u << 20)); }

static bool exc_is(rl_j_env *e, int id) { return e->exc && rl_j_class_of(e->exc) == &cls[id]; }

static bool message_is(rl_j_ref x, const char *want)
{
    rl_j_ref m = jobj_get32(x, 8);
    if (!m)
        return want == NULL;
    char buf[256];
    rl_j_string_mutf8_into(m, buf, sizeof buf);
    return want && strcmp(buf, want) == 0;
}

static rl_j_ref str(rl_j_env *e, const char *s) { return rl_j_string_mutf8(e, s, (uint32_t)strlen(s)); }

TEST(jobj_init_binds_main_env)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    CHECK(rl_j_current() == e);
    CHECK(rl_j_heap_base() != NULL);
    CHECK(e->exc == 0);
    CHECK(e->thread != 0);
    CHECK(rl_j_class_of(e->thread) == &cls[C_THREAD]);
    CHECK_EQ(jobj_get32(e->thread, 8), 1);
    CHECK(rl_j_class_at(C_STRING) == &cls[C_STRING]);
    CHECK(rl_j_class_at(C_COUNT) == NULL);
    CHECK_EQ(rl_j_thread_count(), 1);
    CHECK(rl_j_thread_alive(e->thread));
    rl_j_config c = config(1u << 20);
    CHECK_EQ(rl_j_init(&prog, &c), -1);
}

TEST(jobj_init_rejects_bad_input)
{
    make_prog();
    rl_j_config c = config(1u << 20);
    CHECK_EQ(rl_j_init(NULL, &c), -1);
    lib.string = NULL;
    CHECK_EQ(rl_j_init(&prog, &c), -1);
    lib.string = &cls[C_STRING];
    c.heap_limit = 16;
    CHECK_EQ(rl_j_init(&prog, &c), -1);
    CHECK(rl_j_main_env() == NULL);
    c.heap_limit = 1u << 20;
    CHECK_EQ(rl_j_init(&prog, &c), 0);
}

TEST(jobj_init_without_core_and_with_heap_base)
{
    make_prog();
    static uint8_t region[1u << 16] __attribute__((aligned(16)));
    rl_j_config c = config(sizeof region);
    c.heap_base = region;
    CHECK_EQ(rl_j_init(&prog, &c), 0);
    CHECK(rl_j_heap_base() == region);
    rl_j_env *e = rl_j_main_env();
    rl_j_ref o = rl_j_new(e, &cls[C_OBJECT]);
    CHECK(o != 0);
    CHECK(rl_j_obj(o) == region + o);
    CHECK_EQ(o % 8, 0);
}

TEST(jobj_alloc_zeroed_aligned_and_counted)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    CHECK_EQ(rl_j_heap_total(), 1u << 20);
    uint64_t before = rl_j_heap_free();
    rl_j_ref a = rl_j_new(e, &cls[C_BASE]);
    rl_j_ref b = rl_j_new(e, &cls[C_DERIVED]);
    CHECK(a && b && a != b);
    CHECK_EQ(a % 8, 0);
    CHECK_EQ(b % 8, 0);
    CHECK_EQ(before - rl_j_heap_free(), 16 + 24);
    CHECK(rl_j_class_of(a) == &cls[C_BASE]);
    CHECK_EQ(jobj_get32(a, 4), 0);
    CHECK_EQ(jobj_get32(a, 8), 0);
    CHECK_EQ(jobj_get32(a, 12), 0);
    rl_j_ref arr = rl_j_array_new(e, &cls[C_AB], 3);
    CHECK_EQ(before - rl_j_heap_free(), 16 + 24 + 24);
    CHECK_EQ(rl_j_array_length(e, arr), 3);
    memset(rl_j_obj(b) + 8, 0xAA, 16);
    jobj_free(b);
    CHECK_EQ(before - rl_j_heap_free(), 16 + 24);
    rl_j_ref c = rl_j_new(e, &cls[C_DERIVED]);
    CHECK_EQ(c, b);
    CHECK_EQ(jobj_get32(c, 8), 0);
    CHECK_EQ(jobj_get32(c, 20), 0);
    jobj_free(c);
    rl_j_ref d = rl_j_new(e, &cls[C_OBJECT]);
    CHECK_EQ(d, b);
    rl_j_ref f = rl_j_new(e, &cls[C_BASE]);
    CHECK_EQ(f, b + 8);
    rl_j_gc(e);
    CHECK_EQ(before - rl_j_heap_free(), 16 + 24 + 8 + 16);
}

TEST(jobj_oome_is_preallocated)
{
    rl_j_env *e = boot_with(config(4096));
    CHECK(e != NULL);
    rl_j_ref first = 0, last = 0;
    int n = 0;
    for (;;) {
        rl_j_ref r = rl_j_array_new(e, &cls[C_AI], 64);
        if (!r)
            break;
        if (!first)
            first = r;
        last = r;
        n++;
    }
    CHECK(n > 0);
    CHECK(exc_is(e, C_OOME));
    rl_j_ref oome = rl_j_exception_take(e);
    while (rl_j_new(e, &cls[C_OBJECT]))
        ;
    CHECK_EQ(rl_j_heap_free(), 0);
    CHECK_EQ(e->exc, oome);
    e->exc = 0;
    CHECK(rl_j_array_new(e, &cls[C_AJ], 0x7FFFFFFF) == 0);
    CHECK_EQ(e->exc, oome);
    e->exc = 0;
    rl_j_throw_npe(e);
    CHECK_EQ(e->exc, oome);
    e->exc = 0;
    CHECK(str(e, "x") == 0);
    CHECK_EQ(e->exc, oome);
    e->exc = 0;
    jobj_free(last);
    CHECK(rl_j_heap_free() >= 256);
    CHECK(rl_j_array_new(e, &cls[C_AI], 64) != 0);
    (void)first;
}

TEST(jobj_heap_reserve_and_release)
{
    rl_j_env *e = boot_with(config(8192));
    CHECK(e != NULL);
    uint64_t f = rl_j_heap_free();
    CHECK(rl_j_heap_reserve(e, 1000));
    CHECK_EQ(rl_j_heap_free(), f - 1000);
    CHECK_EQ(rl_j_heap_total(), 8192);
    CHECK(!rl_j_heap_reserve(e, f));
    CHECK(exc_is(e, C_OOME));
    e->exc = 0;
    CHECK(rl_j_array_new(e, &cls[C_AB], (int32_t)(f - 1000)) == 0);
    CHECK(exc_is(e, C_OOME));
    e->exc = 0;
    rl_j_heap_release(1000);
    CHECK_EQ(rl_j_heap_free(), f);
    CHECK(rl_j_array_new(e, &cls[C_AB], (int32_t)(f - 1000)) != 0);
}

TEST(jobj_roots)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    uint32_t h1 = rl_j_root_add(8), h2 = rl_j_root_add(0);
    CHECK(h1 && h2 && h1 != h2);
    rl_j_root_remove(h1);
    uint32_t h3 = rl_j_root_add(16);
    CHECK_EQ(h3, h1);
    rl_j_root_remove(h2);
    rl_j_root_remove(h2);
    rl_j_root_remove(h3);
    CHECK_EQ(jobj_g.root_count, 0);
}

TEST(jobj_throw_kinds)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_throw(e, 0);
    CHECK(exc_is(e, C_NPE));
    rl_j_ref npe = rl_j_exception_take(e);
    CHECK(e->exc == 0);
    rl_j_throw(e, npe);
    CHECK_EQ(e->exc, npe);
    CHECK(rl_j_exception_is(e, &cls[C_RUNTIME]));
    CHECK(rl_j_exception_is(e, &cls[C_THROWABLE]));
    CHECK(rl_j_exception_is(e, &cls[C_OBJECT]));
    CHECK(rl_j_exception_is(e, &cls[C_SERIALIZABLE]));
    CHECK(!rl_j_exception_is(e, &cls[C_ERROR]));
    CHECK(!rl_j_exception_is(e, &cls[C_ARITH]));
    e->exc = 0;
    CHECK(!rl_j_exception_is(e, &cls[C_THROWABLE]));
    rl_j_throw_arith(e);
    CHECK(exc_is(e, C_ARITH));
    CHECK(message_is(e->exc, "/ by zero"));
    rl_j_throw_index(e, 7, 5);
    CHECK(exc_is(e, C_AIOOBE));
    CHECK(rl_j_exception_is(e, &cls[C_IOOBE]));
    CHECK(message_is(e->exc, "length=5; index=7"));
    rl_j_throw_new(e, &cls[C_IAE], NULL);
    CHECK(message_is(e->exc, NULL));
    static const struct {
        enum rl_j_linkage k;
        int c;
    } kinds[] = {
        { RL_J_NO_CLASS, C_NCDFE },        { RL_J_NO_FIELD, C_NSFE },
        { RL_J_NO_METHOD, C_NSME },        { RL_J_ABSTRACT_METHOD, C_AME },
        { RL_J_INCOMPATIBLE_CLASS_CHANGE, C_ICCE }, { RL_J_ILLEGAL_ACCESS, C_IAERR },
        { RL_J_INSTANTIATION, C_IERR },
    };
    for (size_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        rl_j_throw_linkage(e, kinds[i].k, "pkg/Cls.name:()V");
        CHECK(exc_is(e, kinds[i].c));
        CHECK(message_is(e->exc, "pkg/Cls.name:()V"));
        CHECK(rl_j_exception_is(e, &cls[C_LINKAGE]));
    }
}

TEST(jobj_stack_trace_from_walker)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_throw_npe(e);
    const jobj_trace *t = jobj_stack_trace(e->exc);
    CHECK(t != NULL);
    CHECK_EQ(t->count, 2);
    CHECK(t->frames[0].cls == &cls[C_BASE]);
    CHECK(strcmp(t->frames[0].method, "inner") == 0);
    CHECK(strcmp(t->frames[1].file, "Derived.java") == 0);
    CHECK_EQ(t->frames[1].line, 20);
    rl_j_ref x = rl_j_exception_take(e);
    rl_j_fill_stack_trace(e, x);
    CHECK_EQ(jobj_stack_trace(x)->count, 2);
    jobj_g.cfg.walker = NULL;
    rl_j_fill_stack_trace(e, x);
    CHECK(jobj_stack_trace(x) == NULL);
}

TEST(jobj_class_init_order_and_once)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    CHECK(!rl_j_class_ready(&cls[C_INITSUB]));
    rl_j_class_init(e, &cls[C_INITSUB]);
    CHECK(e->exc == 0);
    CHECK(rl_j_class_ready(&cls[C_INITSUB]));
    CHECK(rl_j_class_ready(&cls[C_INITOK]));
    CHECK_EQ(log_n, 2);
    CHECK(strcmp(log_buf[0], "initok") == 0);
    CHECK(strcmp(log_buf[1], "initsub") == 0);
    CHECK_EQ(statics_initok[0], 42);
    rl_j_class_init(e, &cls[C_INITOK]);
    rl_j_ref o = rl_j_new(e, &cls[C_INITSUB]);
    CHECK(o != 0);
    CHECK_EQ(clinit_runs, 1);
    CHECK(st[C_INITOK].init_thread == NULL);
}

TEST(jobj_class_init_recursive_same_thread)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_class_init(e, &cls[C_INITREC]);
    CHECK(e->exc == 0);
    CHECK_EQ(clinit_runs, 1);
    CHECK(strcmp(log_buf[0], "rec-ok") == 0);
    CHECK(rl_j_class_ready(&cls[C_INITREC]));
}

TEST(jobj_class_init_failure_chain)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref o = rl_j_new(e, &cls[C_INITFAIL]);
    CHECK(o == 0);
    CHECK(exc_is(e, C_EIIE));
    rl_j_ref cause = jobj_init_cause(e->exc);
    CHECK(cause != 0);
    CHECK(rl_j_class_of(cause) == &cls[C_RUNTIME]);
    CHECK(message_is(cause, "boom"));
    CHECK_EQ(st[C_INITFAIL].init, JOBJ_INIT_FAILED);
    e->exc = 0;
    rl_j_class_init(e, &cls[C_INITFAIL]);
    CHECK(exc_is(e, C_NCDFE));
    CHECK(message_is(e->exc, "Could not initialize class test.InitFail"));
    e->exc = 0;
    rl_j_class_init(e, &cls[C_INITFAILSUB]);
    CHECK(exc_is(e, C_NCDFE));
    CHECK_EQ(st[C_INITFAILSUB].init, JOBJ_INIT_FAILED);
    CHECK_EQ(clinit_runs, 1);
    CHECK_EQ(log_n, 0);
    e->exc = 0;
    rl_j_class_init(e, &cls[C_INITERR]);
    CHECK(exc_is(e, C_MYERROR));
    CHECK(message_is(e->exc, "fatal"));
    e->exc = 0;
    rl_j_class_init(e, &cls[C_INITERR]);
    CHECK(exc_is(e, C_NCDFE));
}

TEST(jobj_class_init_super_failure_marks_child)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_class_init(e, &cls[C_INITFAILSUB]);
    CHECK(exc_is(e, C_EIIE));
    CHECK_EQ(st[C_INITFAILSUB].init, JOBJ_INIT_FAILED);
    CHECK_EQ(st[C_INITFAIL].init, JOBJ_INIT_FAILED);
    CHECK_EQ(log_n, 0);
}

TEST(jobj_new_refuses_abstract)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    CHECK(rl_j_new(e, &cls[C_ABSTRACT]) == 0);
    CHECK(exc_is(e, C_IERR));
    e->exc = 0;
    CHECK(rl_j_new(e, &cls[C_DRAWABLE]) == 0);
    CHECK(exc_is(e, C_IERR));
}

TEST(jobj_instanceof_and_checkcast)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref b = rl_j_new(e, &cls[C_BASE]), d = rl_j_new(e, &cls[C_DERIVED]), s = str(e, "x");
    CHECK(rl_j_instanceof(d, &cls[C_BASE]));
    CHECK(rl_j_instanceof(d, &cls[C_OBJECT]));
    CHECK(rl_j_instanceof(d, &cls[C_DRAWABLE]));
    CHECK(rl_j_instanceof(b, &cls[C_CLONEABLE]));
    CHECK(!rl_j_instanceof(b, &cls[C_DERIVED]));
    CHECK(!rl_j_instanceof(s, &cls[C_DRAWABLE]));
    CHECK(!rl_j_instanceof(0, &cls[C_OBJECT]));
    rl_j_ref as = rl_j_array_new(e, &cls[C_ASTRING], 1), ai = rl_j_array_new(e, &cls[C_AI], 1);
    rl_j_ref aai = rl_j_array_new(e, &cls[C_AAI], 1), ad = rl_j_array_new(e, &cls[C_ADERIVED], 1);
    CHECK(rl_j_instanceof(as, &cls[C_AOBJECT]));
    CHECK(rl_j_instanceof(as, &cls[C_OBJECT]));
    CHECK(rl_j_instanceof(as, &cls[C_CLONEABLE]));
    CHECK(rl_j_instanceof(as, &cls[C_SERIALIZABLE]));
    CHECK(!rl_j_instanceof(as, &cls[C_DRAWABLE]));
    CHECK(!rl_j_instanceof(as, &cls[C_STRING]));
    CHECK(rl_j_instanceof(ai, &cls[C_OBJECT]));
    CHECK(!rl_j_instanceof(ai, &cls[C_AOBJECT]));
    CHECK(!rl_j_instanceof(ai, &cls[C_AJ]));
    CHECK(rl_j_instanceof(aai, &cls[C_AOBJECT]));
    CHECK(!rl_j_instanceof(aai, &cls[C_AAOBJECT]));
    CHECK(rl_j_instanceof(ad, &cls[C_ABASE]));
    CHECK(rl_j_instanceof(ad, &cls[C_ACLONEABLE]));
    CHECK(!rl_j_instanceof(rl_j_array_new(e, &cls[C_ABASE], 1), &cls[C_ADERIVED]));
    rl_j_ref aas = rl_j_array_new(e, &cls[C_AASTRING], 1);
    CHECK(rl_j_instanceof(aas, &cls[C_AAOBJECT]));
    CHECK(rl_j_instanceof(aas, &cls[C_AOBJECT]));
    rl_j_checkcast(e, 0, &cls[C_STRING]);
    rl_j_checkcast(e, d, &cls[C_BASE]);
    CHECK(e->exc == 0);
    rl_j_checkcast(e, b, &cls[C_DERIVED]);
    CHECK(exc_is(e, C_CCE));
    CHECK(message_is(e->exc, "test.Base cannot be cast to test.Derived"));
}

TEST(jobj_vcall_and_icall)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref b = rl_j_new(e, &cls[C_BASE]), d = rl_j_new(e, &cls[C_DERIVED]), s = str(e, "x");
    CHECK(rl_j_vcall_target(e, b, 1) == base_b);
    CHECK(rl_j_vcall_target(e, d, 1) == derived_b);
    CHECK(rl_j_vcall_target(e, d, 0) == base_a);
    CHECK(rl_j_icall_target(e, d, &cls[C_DRAWABLE], 0) == draw_derived);
    CHECK(rl_j_icall_target(e, b, &cls[C_DRAWABLE], 0) == draw_base);
    CHECK(e->exc == 0);
    CHECK(rl_j_vcall_target(e, d, 2) == NULL);
    CHECK(exc_is(e, C_AME));
    e->exc = 0;
    CHECK(rl_j_vcall_target(e, 0, 0) == NULL);
    CHECK(exc_is(e, C_NPE));
    e->exc = 0;
    CHECK(rl_j_icall_target(e, 0, &cls[C_DRAWABLE], 0) == NULL);
    CHECK(exc_is(e, C_NPE));
    e->exc = 0;
    CHECK(rl_j_icall_target(e, s, &cls[C_DRAWABLE], 0) == NULL);
    CHECK(exc_is(e, C_ICCE));
    CHECK(message_is(e->exc, "Class java.lang.String does not implement the interface test.Drawable"));
}

TEST(jobj_class_mirrors)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref m = rl_j_class_object(e, &cls[C_BASE]);
    CHECK(m != 0);
    CHECK(rl_j_class_of(m) == &cls[C_CLASS]);
    CHECK_EQ(rl_j_class_object(e, &cls[C_BASE]), m);
    CHECK_EQ(st[C_BASE].mirror, m);
    CHECK(rl_j_class_from_object(m) == &cls[C_BASE]);
    rl_j_ref mi = rl_j_class_object(e, &cls[C_PI]);
    CHECK(mi && mi != m);
    CHECK(rl_j_class_from_object(mi) == &cls[C_PI]);
    CHECK(rl_j_class_from_object(rl_j_new(e, &cls[C_OBJECT])) == NULL);
    CHECK(rl_j_class_from_object(0) == NULL);
    CHECK(!rl_j_class_ready(&cls[C_BASE]));
}

TEST(jobj_for_name)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    CHECK(rl_j_class_for_name(e, str(e, "java.lang.String")) == &cls[C_STRING]);
    CHECK(rl_j_class_for_name(e, str(e, "java/lang/String")) == &cls[C_STRING]);
    CHECK(rl_j_class_for_name(e, str(e, "[Ljava.lang.String;")) == &cls[C_ASTRING]);
    CHECK(rl_j_class_for_name(e, str(e, "[I")) == &cls[C_AI]);
    CHECK(e->exc == 0);
    CHECK(rl_j_class_for_name(e, str(e, "test.InitOk")) == &cls[C_INITOK]);
    CHECK(rl_j_class_ready(&cls[C_INITOK]));
    CHECK(rl_j_class_for_name(e, str(e, "test.Missing")) == NULL);
    CHECK(exc_is(e, C_CNFE));
    CHECK(message_is(e->exc, "test.Missing"));
    e->exc = 0;
    CHECK(rl_j_class_for_name(e, str(e, "java/lang.String")) == NULL);
    CHECK(exc_is(e, C_CNFE));
    e->exc = 0;
    CHECK(rl_j_class_for_name(e, str(e, "I")) == NULL);
    CHECK(exc_is(e, C_CNFE));
    e->exc = 0;
    CHECK(rl_j_class_for_name(e, 0) == NULL);
    CHECK(exc_is(e, C_NPE));
    e->exc = 0;
    CHECK(rl_j_class_for_name(e, str(e, "test.InitFail")) == NULL);
    CHECK(exc_is(e, C_EIIE));
}

TEST(jobj_new_instance)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref b = rl_j_new_instance(e, &cls[C_BASE]);
    CHECK(b != 0);
    CHECK_EQ(jobj_get32(b, 8), 7);
    CHECK(rl_j_new_instance(e, &cls[C_ABSTRACT]) == 0);
    CHECK(exc_is(e, C_IEXC));
    e->exc = 0;
    CHECK(rl_j_new_instance(e, &cls[C_DRAWABLE]) == 0);
    CHECK(exc_is(e, C_IEXC));
    e->exc = 0;
    CHECK(rl_j_new_instance(e, &cls[C_AI]) == 0);
    CHECK(exc_is(e, C_IEXC));
    e->exc = 0;
    CHECK(rl_j_new_instance(e, &cls[C_NOCTOR]) == 0);
    CHECK(exc_is(e, C_IEXC));
    CHECK(message_is(e->exc, "test.NoCtor"));
    e->exc = 0;
    CHECK(rl_j_new_instance(e, &cls[C_THROWCTOR]) == 0);
    CHECK(exc_is(e, C_IAE));
}

TEST(jobj_identity_hash)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref a = rl_j_new(e, &cls[C_OBJECT]), b = rl_j_new(e, &cls[C_OBJECT]);
    int32_t ha = rl_j_identity_hash(a), hb = rl_j_identity_hash(b);
    CHECK(ha > 0 && hb > 0 && ha != hb);
    CHECK_EQ(rl_j_identity_hash(a), (uint32_t)ha);
    uint32_t lw = jobj_get32(a, 4);
    CHECK_EQ(lw & JOBJ_LW_SHAPE_MASK, JOBJ_LW_NEUTRAL);
    CHECK(lw & JOBJ_LW_HASHED);
    CHECK_EQ(lw >> JOBJ_LW_HASH_SHIFT, (uint32_t)ha);
    CHECK_EQ(rl_j_identity_hash(0), 0);
    rl_j_monitor_enter(e, a);
    CHECK_EQ(rl_j_identity_hash(a), (uint32_t)ha);
    rl_j_monitor_exit(e, a);
    CHECK_EQ(rl_j_identity_hash(a), (uint32_t)ha);
}

TEST(jobj_clone)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref d = rl_j_new(e, &cls[C_DERIVED]);
    jobj_set32(d, 8, 11);
    jobj_set32(d, 20, 22);
    rl_j_identity_hash(d);
    rl_j_ref c = rl_j_clone(e, d);
    CHECK(c && c != d);
    CHECK(rl_j_class_of(c) == &cls[C_DERIVED]);
    CHECK_EQ(jobj_get32(c, 8), 11);
    CHECK_EQ(jobj_get32(c, 20), 22);
    CHECK_EQ(jobj_get32(c, 4), 0);
    CHECK(rl_j_identity_hash(c) != rl_j_identity_hash(d));
    rl_j_ref a = rl_j_array_new(e, &cls[C_AS], 3);
    uint16_t v[3] = { 1, 2, 3 };
    rl_j_array_fill(e, a, v, 2, 3);
    rl_j_ref ac = rl_j_clone(e, a);
    CHECK(ac && ac != a);
    CHECK_EQ(rl_j_array_length(e, ac), 3);
    CHECK(memcmp(rl_j_obj(ac) + RL_J_ARRAY_DATA, v, sizeof v) == 0);
    CHECK(rl_j_clone(e, rl_j_new(e, &cls[C_OBJECT])) == 0);
    CHECK(exc_is(e, C_CNSE));
    e->exc = 0;
    CHECK(rl_j_clone(e, 0) == 0);
    CHECK(exc_is(e, C_NPE));
}

TEST(jobj_string_constants_intern)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref s0 = rl_j_string(e, 0), s3 = rl_j_string(e, 3);
    CHECK(s0 && s0 == s3);
    CHECK_EQ(rl_j_string(e, 0), s0);
    CHECK(rl_j_class_of(s0) == &cls[C_STRING]);
    uint32_t n;
    const uint16_t *c = rl_j_string_chars(s0, &n);
    CHECK_EQ(n, 5);
    CHECK_EQ(c[0], 'h');
    CHECK_EQ(c[4], 'o');
    rl_j_ref h = str(e, "hello");
    CHECK(h != s0);
    CHECK_EQ(rl_j_string_intern(e, h), s0);
    rl_j_ref w = str(e, "world");
    CHECK_EQ(rl_j_string_intern(e, w), w);
    CHECK_EQ(rl_j_string_intern(e, str(e, "world")), w);
    CHECK(rl_j_string_intern(e, 0) == 0);
    CHECK(exc_is(e, C_NPE));
    e->exc = 0;
    CHECK(rl_j_string(e, 5) == 0);
    CHECK(e->exc != 0);
    e->exc = 0;
    rl_j_ref s1 = rl_j_string(e, 1);
    c = rl_j_string_chars(s1, &n);
    CHECK_EQ(n, 3);
    CHECK_EQ(c[0], 'a');
    CHECK_EQ(c[1], 0);
    CHECK_EQ(c[2], 'b');
    rl_j_ref s2 = rl_j_string(e, 2);
    c = rl_j_string_chars(s2, &n);
    CHECK_EQ(n, 2);
    CHECK_EQ(c[0], 0xD83D);
    CHECK_EQ(c[1], 0xDE00);
    rl_j_ref s4 = rl_j_string(e, 4);
    c = rl_j_string_chars(s4, &n);
    CHECK_EQ(n, 2);
    CHECK_EQ(c[0], 0xE9);
    CHECK_EQ(c[1], 0x20AC);
    for (int i = 0; i < 600; i++) {
        char buf[16];
        snprintf(buf, sizeof buf, "k%d", i);
        rl_j_ref k = str(e, buf);
        CHECK_EQ(rl_j_string_intern(e, k), k);
    }
    CHECK_EQ(rl_j_string_intern(e, str(e, "k123")), rl_j_string_intern(e, str(e, "k123")));
    CHECK_EQ(rl_j_string_intern(e, str(e, "hello")), s0);
}

TEST(jobj_string_mutf8_round_trip)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    static const uint16_t units[] = { 'A', 0, 0x7F, 0x80, 0x7FF, 0x800, 0xFFFF, 0xD83D, 0xDE00, 0xDC00 };
    const uint32_t n = sizeof units / sizeof units[0];
    rl_j_ref s = rl_j_string_utf16(e, units, n);
    CHECK(s != 0);
    size_t want = 1 + 2 + 1 + 2 + 2 + 3 + 3 + 3 + 3 + 3;
    CHECK_EQ(rl_j_string_mutf8_into(s, NULL, 0), want);
    char buf[64];
    CHECK_EQ(rl_j_string_mutf8_into(s, buf, sizeof buf), want);
    CHECK_EQ(strlen(buf), want);
    CHECK_EQ((uint8_t)buf[1], 0xC0);
    CHECK_EQ((uint8_t)buf[2], 0x80);
    rl_j_ref back = rl_j_string_mutf8(e, buf, (uint32_t)want);
    uint32_t m;
    const uint16_t *c = rl_j_string_chars(back, &m);
    CHECK_EQ(m, n);
    CHECK(memcmp(c, units, sizeof units) == 0);
    char small[5];
    CHECK_EQ(rl_j_string_mutf8_into(s, small, sizeof small), want);
    CHECK_EQ(strlen(small), 4);
    CHECK(memcmp(small, "A\xC0\x80\x7F", 4) == 0);
    char tiny[3];
    CHECK_EQ(rl_j_string_mutf8_into(s, tiny, sizeof tiny), want);
    CHECK_EQ(strlen(tiny), 1);
    static const char four[] = { 'x', (char)0xF0, (char)0x9F, (char)0x98, (char)0x80 };
    c = rl_j_string_chars(rl_j_string_mutf8(e, four, 5), &m);
    CHECK_EQ(m, 3);
    CHECK_EQ(c[1], 0xD83D);
    CHECK_EQ(c[2], 0xDE00);
    static const char bad[] = { (char)0xC3, 'z', (char)0xFF };
    c = rl_j_string_chars(rl_j_string_mutf8(e, bad, 3), &m);
    CHECK_EQ(m, 3);
    CHECK_EQ(c[0], 0xFFFD);
    CHECK_EQ(c[1], 'z');
    CHECK_EQ(c[2], 0xFFFD);
    rl_j_ref empty = rl_j_string_mutf8(e, "", 0);
    CHECK(empty != 0);
    CHECK_EQ(rl_j_string_mutf8_into(empty, buf, sizeof buf), 0);
    CHECK_EQ(buf[0], 0);
    char big[300];
    memset(big, 'q', sizeof big);
    rl_j_string_chars(rl_j_string_mutf8(e, big, sizeof big), &m);
    CHECK_EQ(m, sizeof big);
}

TEST(jobj_string_offset_and_count_fields)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref s = str(e, "abcdef");
    jobj_set32(s, 12, 2);
    jobj_set32(s, 16, 3);
    char buf[8];
    CHECK_EQ(rl_j_string_mutf8_into(s, buf, sizeof buf), 3);
    CHECK(strcmp(buf, "cde") == 0);
    CHECK_EQ(rl_j_string_intern(e, str(e, "cde")), rl_j_string_intern(e, s));
}

TEST(jobj_array_new_and_multi)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    CHECK(rl_j_array_new(e, &cls[C_AI], -1) == 0);
    CHECK(exc_is(e, C_NASE));
    CHECK(message_is(e->exc, "-1"));
    e->exc = 0;
    rl_j_ref z = rl_j_array_new(e, &cls[C_AJ], 0);
    CHECK(z != 0);
    CHECK_EQ(rl_j_array_length(e, z), 0);
    CHECK(rl_j_element(e, z, 0, 8) == NULL);
    CHECK(exc_is(e, C_AIOOBE));
    e->exc = 0;
    CHECK_EQ(rl_j_array_length(e, 0), 0);
    CHECK(exc_is(e, C_NPE));
    e->exc = 0;
    int32_t l2[2] = { 3, 4 };
    rl_j_ref m = rl_j_array_new_multi(e, &cls[C_AAI], 2, l2);
    CHECK(m != 0);
    CHECK_EQ(rl_j_array_length(e, m), 3);
    for (int i = 0; i < 3; i++) {
        rl_j_ref row = jobj_get32(m, RL_J_ARRAY_DATA + 4u * (uint32_t)i);
        CHECK(row != 0);
        CHECK(rl_j_class_of(row) == &cls[C_AI]);
        CHECK_EQ(rl_j_array_length(e, row), 4);
    }
    int32_t l1[1] = { 5 };
    rl_j_ref p = rl_j_array_new_multi(e, &cls[C_AASTRING], 1, l1);
    CHECK_EQ(rl_j_array_length(e, p), 5);
    CHECK_EQ(jobj_get32(p, RL_J_ARRAY_DATA), 0);
    int32_t lz[2] = { 0, -1 };
    CHECK(rl_j_array_new_multi(e, &cls[C_AAI], 2, lz) == 0);
    CHECK(exc_is(e, C_NASE));
    e->exc = 0;
    int32_t l0[2] = { 0, 4 };
    rl_j_ref q = rl_j_array_new_multi(e, &cls[C_AAI], 2, l0);
    CHECK_EQ(rl_j_array_length(e, q), 0);
}

TEST(jobj_astore_ref)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref ao = rl_j_array_new(e, &cls[C_ASTRING], 2);
    rl_j_ref s = str(e, "x"), b = rl_j_new(e, &cls[C_BASE]);
    rl_j_astore_ref(e, ao, 0, s);
    rl_j_astore_ref(e, ao, 1, 0);
    CHECK(e->exc == 0);
    CHECK_EQ(jobj_get32(ao, RL_J_ARRAY_DATA), s);
    rl_j_astore_ref(e, ao, 1, b);
    CHECK(exc_is(e, C_ASE));
    CHECK(message_is(e->exc, "test.Base cannot be stored in an array of type [Ljava.lang.String;"));
    CHECK_EQ(jobj_get32(ao, RL_J_ARRAY_DATA + 4), 0);
    e->exc = 0;
    rl_j_astore_ref(e, ao, 2, s);
    CHECK(exc_is(e, C_AIOOBE));
    e->exc = 0;
    rl_j_astore_ref(e, 0, 0, s);
    CHECK(exc_is(e, C_NPE));
    e->exc = 0;
    rl_j_ref ac = rl_j_array_new(e, &cls[C_ACLONEABLE], 2);
    rl_j_astore_ref(e, ac, 0, b);
    rl_j_astore_ref(e, ac, 1, rl_j_array_new(e, &cls[C_AI], 1));
    CHECK(e->exc == 0);
    rl_j_astore_ref(e, ac, 1, s);
    CHECK(exc_is(e, C_ASE));
}

static rl_j_ref int_array(rl_j_env *e, int32_t n)
{
    rl_j_ref a = rl_j_array_new(e, &cls[C_AI], n);
    for (int32_t i = 0; i < n; i++)
        jobj_set32(a, RL_J_ARRAY_DATA + 4u * (uint32_t)i, (uint32_t)i);
    return a;
}

static int32_t at(rl_j_ref a, int32_t i) { return (int32_t)jobj_get32(a, RL_J_ARRAY_DATA + 4u * (uint32_t)i); }

TEST(jobj_arraycopy_overlap)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref a = int_array(e, 8);
    rl_j_arraycopy(e, a, 0, a, 2, 5);
    CHECK(e->exc == 0);
    static const int32_t fwd[8] = { 0, 1, 0, 1, 2, 3, 4, 7 };
    for (int i = 0; i < 8; i++)
        CHECK_EQ(at(a, i), fwd[i]);
    rl_j_ref b = int_array(e, 8);
    rl_j_arraycopy(e, b, 2, b, 0, 5);
    static const int32_t back[8] = { 2, 3, 4, 5, 6, 5, 6, 7 };
    for (int i = 0; i < 8; i++)
        CHECK_EQ(at(b, i), back[i]);
    rl_j_ref c = rl_j_array_new(e, &cls[C_AJ], 4);
    uint64_t v[4] = { 1, 2, 3, 0x1122334455667788ull };
    rl_j_array_fill(e, c, v, 8, 4);
    rl_j_arraycopy(e, c, 1, c, 0, 3);
    CHECK(memcmp(rl_j_obj(c) + RL_J_ARRAY_DATA, (uint64_t[]){ 2, 3, 0x1122334455667788ull }, 24) == 0);
    rl_j_ref r = rl_j_array_new(e, &cls[C_AOBJECT], 4);
    for (int i = 0; i < 4; i++)
        rl_j_astore_ref(e, r, i, rl_j_new(e, &cls[C_OBJECT]));
    rl_j_ref r0 = (rl_j_ref)at(r, 0), r1 = (rl_j_ref)at(r, 1), r2 = (rl_j_ref)at(r, 2);
    rl_j_arraycopy(e, r, 1, r, 2, 2);
    CHECK(e->exc == 0);
    CHECK_EQ((rl_j_ref)at(r, 0), r0);
    CHECK_EQ((rl_j_ref)at(r, 1), r1);
    CHECK_EQ((rl_j_ref)at(r, 2), r1);
    CHECK_EQ((rl_j_ref)at(r, 3), r2);
}

TEST(jobj_arraycopy_checks)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref a = int_array(e, 4), b = int_array(e, 4);
    rl_j_arraycopy(e, 0, 0, a, 0, 0);
    CHECK(exc_is(e, C_NPE));
    e->exc = 0;
    rl_j_arraycopy(e, a, 0, 0, 0, 0);
    CHECK(exc_is(e, C_NPE));
    e->exc = 0;
    static const int32_t bad[][3] = { { -1, 0, 1 }, { 0, -1, 1 }, { 0, 0, -1 }, { 2, 0, 3 }, { 0, 3, 2 },
                                      { 0x7FFFFFFF, 0, 2 } };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        rl_j_arraycopy(e, a, bad[i][0], b, bad[i][1], bad[i][2]);
        CHECK(exc_is(e, C_AIOOBE));
        CHECK(rl_j_exception_is(e, &cls[C_IOOBE]));
        e->exc = 0;
    }
    for (int i = 0; i < 4; i++)
        CHECK_EQ(at(b, i), i);
    rl_j_arraycopy(e, a, 4, b, 4, 0);
    CHECK(e->exc == 0);
    rl_j_arraycopy(e, a, 0, rl_j_array_new(e, &cls[C_AJ], 4), 0, 1);
    CHECK(exc_is(e, C_ASE));
    e->exc = 0;
    rl_j_arraycopy(e, a, 0, rl_j_array_new(e, &cls[C_AOBJECT], 4), 0, 1);
    CHECK(exc_is(e, C_ASE));
    e->exc = 0;
    rl_j_arraycopy(e, rl_j_array_new(e, &cls[C_AOBJECT], 4), 0, a, 0, 1);
    CHECK(exc_is(e, C_ASE));
    e->exc = 0;
    rl_j_arraycopy(e, rl_j_new(e, &cls[C_OBJECT]), 0, a, 0, 0);
    CHECK(exc_is(e, C_ASE));
    e->exc = 0;
    rl_j_arraycopy(e, a, 0, a, 0, 0);
    CHECK(e->exc == 0);
}

TEST(jobj_arraycopy_store_check_partial)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref src = rl_j_array_new(e, &cls[C_AOBJECT], 4);
    rl_j_ref s0 = str(e, "a"), s1 = str(e, "b"), o = rl_j_new(e, &cls[C_OBJECT]), s3 = str(e, "d");
    rl_j_astore_ref(e, src, 0, s0);
    rl_j_astore_ref(e, src, 1, 0);
    rl_j_astore_ref(e, src, 2, o);
    rl_j_astore_ref(e, src, 3, s3);
    (void)s1;
    rl_j_ref dst = rl_j_array_new(e, &cls[C_ASTRING], 5);
    rl_j_ref marker = str(e, "m");
    for (int i = 0; i < 5; i++)
        rl_j_astore_ref(e, dst, i, marker);
    rl_j_arraycopy(e, src, 0, dst, 1, 4);
    CHECK(exc_is(e, C_ASE));
    CHECK_EQ((rl_j_ref)at(dst, 0), marker);
    CHECK_EQ((rl_j_ref)at(dst, 1), s0);
    CHECK_EQ(at(dst, 2), 0);
    CHECK_EQ((rl_j_ref)at(dst, 3), marker);
    CHECK_EQ((rl_j_ref)at(dst, 4), marker);
    e->exc = 0;
    rl_j_ref ad = rl_j_array_new(e, &cls[C_ADERIVED], 2), ab = rl_j_array_new(e, &cls[C_ABASE], 2);
    rl_j_astore_ref(e, ad, 0, rl_j_new(e, &cls[C_DERIVED]));
    rl_j_arraycopy(e, ad, 0, ab, 0, 2);
    CHECK(e->exc == 0);
    CHECK_EQ(at(ab, 0), at(ad, 0));
}

TEST(jobj_array_fill)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref a = rl_j_array_new(e, &cls[C_AS], 4);
    uint16_t v[4] = { 9, 8, 7, 6 };
    rl_j_array_fill(e, a, v, 2, 4);
    CHECK(e->exc == 0);
    CHECK(memcmp(rl_j_obj(a) + RL_J_ARRAY_DATA, v, 8) == 0);
    rl_j_array_fill(e, a, v, 2, 5);
    CHECK(exc_is(e, C_AIOOBE));
    e->exc = 0;
    rl_j_array_fill(e, 0, v, 2, 1);
    CHECK(exc_is(e, C_NPE));
    e->exc = 0;
    rl_j_array_fill(e, a, v, 4, 1);
    CHECK(exc_is(e, C_ASE));
    e->exc = 0;
    rl_j_array_fill(e, a, v, 2, 0);
    CHECK(e->exc == 0);
}

TEST(jobj_resource)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    static const uint8_t bytes[5] = { 1, 2, 3, 0, 255 };
    res.name = "res/img.png";
    res.data = bytes;
    res.len = sizeof bytes;
    rl_j_ref a = rl_j_resource(e, str(e, "res/img.png"));
    CHECK(a != 0);
    CHECK(rl_j_class_of(a) == &cls[C_AB]);
    CHECK_EQ(rl_j_array_length(e, a), 5);
    CHECK(memcmp(rl_j_obj(a) + RL_J_ARRAY_DATA, bytes, 5) == 0);
    CHECK(rl_j_resource(e, str(e, "res/none")) == 0);
    CHECK(e->exc == 0);
    CHECK(strcmp(res.asked, "res/none") == 0);
    res.len = 0;
    a = rl_j_resource(e, str(e, "res/img.png"));
    CHECK(a != 0);
    CHECK_EQ(rl_j_array_length(e, a), 0);
    CHECK(rl_j_resource(e, 0) == 0);
    CHECK(exc_is(e, C_NPE));
    e->exc = 0;
    jobj_g.cfg.resource = NULL;
    CHECK(rl_j_resource(e, str(e, "res/img.png")) == 0);
    CHECK(e->exc == 0);
}

TEST(jobj_monitor_stub)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref o = rl_j_new(e, &cls[C_OBJECT]);
    rl_j_monitor_exit(e, o);
    CHECK(exc_is(e, C_IMSE));
    e->exc = 0;
    rl_j_monitor_notify(e, o);
    CHECK(exc_is(e, C_IMSE));
    e->exc = 0;
    rl_j_monitor_wait(e, o, 1, 0);
    CHECK(exc_is(e, C_IMSE));
    e->exc = 0;
    rl_j_monitor_enter(e, o);
    rl_j_monitor_enter(e, o);
    rl_j_monitor_notify(e, o);
    rl_j_monitor_notify_all(e, o);
    CHECK(e->exc == 0);
    uint64_t t0 = rl_clock_ns();
    rl_j_monitor_wait(e, o, 20, 0);
    CHECK(e->exc == 0);
    CHECK(rl_clock_ns() - t0 >= 20000000u);
    rl_j_monitor_wait(e, o, 0, 0);
    CHECK(e->exc == 0);
    rl_j_monitor_wait(e, o, -1, 0);
    CHECK(exc_is(e, C_IAE));
    e->exc = 0;
    rl_j_thread_interrupt(e, e->thread);
    CHECK(rl_j_thread_interrupted(e, false));
    rl_j_monitor_wait(e, o, 1000, 0);
    CHECK(exc_is(e, C_INTERRUPTED));
    CHECK(!rl_j_thread_interrupted(e, false));
    e->exc = 0;
    rl_j_monitor_exit(e, o);
    rl_j_monitor_exit(e, o);
    CHECK(e->exc == 0);
    rl_j_monitor_exit(e, o);
    CHECK(exc_is(e, C_IMSE));
    e->exc = 0;
    rl_j_monitor_enter(e, 0);
    CHECK(exc_is(e, C_NPE));
}

static int posted[4];
static int posted_n;

static void task(rl_j_env *e, void *user)
{
    (void)e;
    posted[posted_n++] = (int)(intptr_t)user;
}

TEST(jobj_thread_and_time_stubs)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    uint64_t ms = rl_j_time_ms();
    CHECK(ms > 1700000000000ull);
    uint64_t t0 = rl_j_time_ns();
    rl_j_thread_sleep(e, 10, 0);
    CHECK(e->exc == 0);
    CHECK(rl_j_time_ns() - t0 >= 10000000u);
    rl_j_thread_sleep(e, 0, 1000000);
    CHECK(exc_is(e, C_IAE));
    e->exc = 0;
    rl_j_thread_interrupt(e, e->thread);
    CHECK(rl_j_thread_interrupted(e, true));
    CHECK(!rl_j_thread_interrupted(e, true));
    rl_j_thread_interrupt(e, e->thread);
    rl_j_thread_sleep(e, 1000, 0);
    CHECK(exc_is(e, C_INTERRUPTED));
    e->exc = 0;
    rl_j_thread_start(e, e->thread);
    CHECK(exc_is(e, C_ITSE));
    e->exc = 0;
    rl_j_ref t = rl_j_new(e, &cls[C_THREAD]);
    CHECK(!rl_j_thread_alive(t));
    rl_j_thread_start(e, t);
    CHECK(exc_is(e, C_OOME));
    CHECK(e->exc != jobj_g.oome);
    e->exc = 0;
    rl_j_thread_join(e, t, 0);
    CHECK(e->exc == 0);
    rl_j_thread_set_priority(e, e->thread, 11);
    CHECK(exc_is(e, C_IAE));
    e->exc = 0;
    rl_j_thread_set_priority(e, e->thread, 5);
    rl_j_thread_yield(e);
    rl_j_safepoint(e);
    rl_j_leave_java(e);
    rl_j_enter_java(e);
    CHECK(e->exc == 0);
    CHECK(rl_j_attach("x") == e);
    rl_j_suspend_all();
    rl_j_resume_all();
    rl_j_stop_all();
    rl_j_post(task, (void *)2, ms + 3600000);
    rl_j_post(task, (void *)1, 0);
    rl_j_post(task, (void *)3, 1);
    CHECK_EQ(rl_j_run_posted(e), ms + 3600000);
    CHECK_EQ(posted_n, 2);
    CHECK_EQ(posted[0], 1);
    CHECK_EQ(posted[1], 3);
}
