/**
 * @file test_jobj.c
 * @brief The shared Java object model over a hand-written class table that is no real class library: the core
 * java.lang classes with the field layout jobj reads (Harmony's String with value, offset, count and hashCode), the
 * exceptions it throws, primitive and reference arrays, and a test hierarchy with an interface, a vtable and static
 * initializers. This binary links the core and jobj only.
 */
#include "runner.h"

#include "jobj_int.h"

#include <relift/settings.h>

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
    C_NODE, C_HOLDER, C_ROOTS,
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
static const uint32_t refs_node[2] = { 8, 12 };
static uint8_t statics_holder[8];
static const uint32_t static_refs_holder[1] = { 0 };
static uint8_t statics_roots[32];
static const uint32_t static_refs_roots[8] = { 0, 4, 8, 12, 16, 20, 24, 28 };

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

/** @brief A test thread's body: the Thread class's int field at 12 indexes bodies. */
typedef void thread_body(rl_j_env *e, rl_j_ref self);
static thread_body *bodies[64];
static uint32_t body_count;

static void thread_run(rl_j_env *e, rl_j_ref thread)
{
    uint32_t k = jobj_get32(thread, 12);
    if (k < body_count && bodies[k])
        bodies[k](e, thread);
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
    cls[id].refs = refs_string;
    cls[id].ref_count = 1;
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
    cls[C_THROWABLE].refs = refs_string;
    cls[C_THROWABLE].ref_count = 1;
    def_exc(C_EXCEPTION, "java/lang/Exception", C_THROWABLE);
    def_exc(C_RUNTIME, "java/lang/RuntimeException", C_EXCEPTION);
    def_exc(C_ERROR, "java/lang/Error", C_THROWABLE);
    def(C_THREAD, "java/lang/Thread", 0, C_OBJECT, 16);
    def(C_WEAKREF, "java/lang/ref/WeakReference", RL_J_CLASS_REFS | RL_J_CLASS_WEAK, C_OBJECT, 16);
    cls[C_WEAKREF].refs = refs_string;
    cls[C_WEAKREF].ref_count = 1;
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
    def(C_NODE, "test/Node", RL_J_CLASS_REFS, C_OBJECT, 16);
    cls[C_NODE].refs = refs_node;
    cls[C_NODE].ref_count = 2;
    def(C_HOLDER, "test/Holder", 0, C_OBJECT, 8);
    cls[C_HOLDER].statics = statics_holder;
    cls[C_HOLDER].statics_size = sizeof statics_holder;
    cls[C_HOLDER].static_refs = static_refs_holder;
    cls[C_HOLDER].static_ref_count = 1;
    def(C_ROOTS, "test/Roots", 0, C_OBJECT, 8);
    cls[C_ROOTS].statics = statics_roots;
    cls[C_ROOTS].statics_size = sizeof statics_roots;
    cls[C_ROOTS].static_refs = static_refs_roots;
    cls[C_ROOTS].static_ref_count = 8;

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
        .thread_run = thread_run,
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

/** @brief The words a test keeps live as if they sat in a lifted frame: the conservative scanner reports them. */
static rl_j_ref held[4096];
static uint32_t held_n;
static int scans;

static rl_j_ref hold(rl_j_ref r)
{
    if (held_n < sizeof held / sizeof held[0])
        held[held_n++] = r;
    return r;
}

static void scanner(rl_j_env *e, void (*mark)(rl_j_ref r))
{
    (void)e;
    scans++;
    for (uint32_t i = 0; i < held_n; i++)
        mark(held[i]);
}

static rl_j_config config(uint64_t limit)
{
    return (rl_j_config){ .heap_limit = limit, .resource = resource_hook, .walker = walker, .scanner = scanner };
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
    rl_j_ref a = hold(rl_j_new(e, &cls[C_BASE]));
    rl_j_ref b = rl_j_new(e, &cls[C_DERIVED]);
    CHECK(a && b && a != b);
    CHECK_EQ(a % 8, 0);
    CHECK_EQ(b % 8, 0);
    CHECK_EQ(before - rl_j_heap_free(), 16 + 24);
    CHECK(rl_j_class_of(a) == &cls[C_BASE]);
    CHECK_EQ(jobj_get32(a, 4), 0);
    CHECK_EQ(jobj_get32(a, 8), 0);
    CHECK_EQ(jobj_get32(a, 12), 0);
    rl_j_ref arr = hold(rl_j_array_new(e, &cls[C_AB], 3));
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
    rl_j_ref d = hold(rl_j_new(e, &cls[C_OBJECT]));
    CHECK_EQ(d, b);
    rl_j_ref f = hold(rl_j_new(e, &cls[C_BASE]));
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
        rl_j_ref r = hold(rl_j_array_new(e, &cls[C_AI], 64));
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
    while (hold(rl_j_new(e, &cls[C_OBJECT])))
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
    CHECK(jobj_stack_trace(e->exc) == NULL);
    rl_j_ref x = rl_j_exception_take(e);
    rl_j_fill_stack_trace(e, x);
    const jobj_trace *t = jobj_stack_trace(x);
    CHECK(t != NULL);
    CHECK_EQ(t->count, 2);
    CHECK(t->closed);
    CHECK(t->frames[0].cls == &cls[C_BASE]);
    CHECK(strcmp(t->frames[0].method, "inner") == 0);
    CHECK(strcmp(t->frames[1].file, "Derived.java") == 0);
    CHECK_EQ(t->frames[1].line, 20);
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

static int set_layout(uint32_t layout)
{
    make_prog();
    lib.string_layout = layout;
    if (layout == RL_J_STRING_BYTES_CODER) {
        lib.string_value = 8;
        lib.string_offset = 0;
        lib.string_count = 0;
        lib.string_coder = 12;
        lib.string_hash = 16;
    } else if (layout == RL_J_STRING_INLINE) {
        lib.string_value = 0;
        lib.string_offset = 0;
        lib.string_count = 8;
        lib.string_hash = 12;
        lib.string_data = 16;
        cls[C_STRING].flags &= ~(uint32_t)RL_J_CLASS_REFS;
        cls[C_STRING].ref_count = 0;
        cls[C_STRING].size = 16;
    }
    rl_j_config c = config(1u << 20);
    return rl_core_init(&test_guest, &test_cpu) != 0 ? -1 : rl_j_init(&prog, &c);
}

static rl_j_env *boot_layout(uint32_t layout) { return set_layout(layout) == 0 ? rl_j_main_env() : NULL; }

static void check_layout(uint32_t layout)
{
    rl_j_env *e = boot_layout(layout);
    CHECK(e != NULL);
    bool compact = layout != RL_J_STRING_CHARS;
    static const uint16_t lat[] = { 'h', 0xE9, 'l', 'l', 'o' };
    static const uint16_t wide[] = { 'h', 0x20AC, 0xD83D, 0xDE00 };
    rl_j_ref a = hold(rl_j_string_utf16(e, lat, 5));
    rl_j_ref b = hold(rl_j_string_utf16(e, wide, 4));
    CHECK(a != 0 && b != 0);
    CHECK_EQ(rl_j_string_length(a), 5);
    CHECK_EQ(rl_j_string_length(b), 4);
    CHECK_EQ(rl_j_string_char_at(a, 1), 0xE9);
    CHECK_EQ(rl_j_string_char_at(b, 3), 0xDE00);
    CHECK(rl_j_string_latin1(a) == compact);
    CHECK(!rl_j_string_latin1(b));
    uint16_t got[5] = { 0 };
    rl_j_string_copy(a, 2, 3, got);
    CHECK(got[0] == 'l' && got[1] == 'l' && got[2] == 'o');
    rl_j_string_copy(b, 0, 4, got);
    CHECK(memcmp(got, wide, sizeof wide) == 0);
    uint32_t n;
    const uint16_t *c = rl_j_string_chars(a, &n);
    CHECK_EQ(n, 5);
    CHECK(compact ? c == NULL : (c != NULL && memcmp(c, lat, sizeof lat) == 0));
    c = rl_j_string_chars(b, &n);
    CHECK_EQ(n, 4);
    CHECK(c != NULL && memcmp(c, wide, sizeof wide) == 0);
    if (layout == RL_J_STRING_BYTES_CODER) {
        CHECK_EQ(jobj_g.base[a + 12], 0);
        CHECK_EQ(jobj_g.base[b + 12], 1);
        CHECK_EQ(rl_j_array_length(e, jobj_get32(a, 8)), 5);
        CHECK_EQ(rl_j_array_length(e, jobj_get32(b, 8)), 8);
    }
    if (layout == RL_J_STRING_INLINE) {
        CHECK_EQ(jobj_get32(a, 8), 5u << 1);
        CHECK_EQ(jobj_get32(b, 8), 4u << 1 | 1u);
        CHECK_EQ(jobj_object_size(a), 24);
        CHECK_EQ(jobj_object_size(b), 24);
        CHECK_EQ(jobj_get32(rl_j_string_utf16(e, lat, 0), 8), 0);
    }
    char buf[32];
    size_t len = rl_j_string_mutf8_into(b, buf, sizeof buf);
    rl_j_ref back = rl_j_string_mutf8(e, buf, (uint32_t)len);
    CHECK_EQ(rl_j_string_length(back), 4);
    rl_j_string_copy(back, 0, 4, got);
    CHECK(memcmp(got, wide, sizeof wide) == 0);
    rl_j_ref hello = str(e, "hello");
    uint16_t h5[5];
    rl_j_string_copy(hello, 0, 5, h5);
    CHECK_EQ(jobj_string_hash(h5, 5), 99162322);
    CHECK(rl_j_string_latin1(hello) == compact);
    rl_j_ref k0 = rl_j_string(e, 0);
    CHECK_EQ(rl_j_string(e, 3), k0);
    CHECK_EQ(rl_j_string_intern(e, hello), k0);
    CHECK_EQ(rl_j_string_intern(e, str(e, "h\xc3\xa9llo")), rl_j_string_intern(e, a));
    CHECK_EQ(rl_j_string_length(rl_j_string(e, 4)), 2);
    CHECK_EQ(rl_j_string_char_at(rl_j_string(e, 4), 1), 0x20AC);
    held_n = 0;
}

TEST(jobj_string_layout_chars) { check_layout(RL_J_STRING_CHARS); }

TEST(jobj_string_layout_bytes_coder) { check_layout(RL_J_STRING_BYTES_CODER); }

TEST(jobj_string_layout_inline) { check_layout(RL_J_STRING_INLINE); }

TEST(jobj_string_layout_inline_strings_are_collected)
{
    held_n = 0;
    rl_j_env *e = boot_layout(RL_J_STRING_INLINE);
    CHECK(e != NULL);
    rl_j_gc(e);
    uint64_t f0 = rl_j_heap_free();
    char text[48];
    memset(text, 'x', 40);
    text[40] = 0;
    for (int i = 0; i < 100; i++)
        CHECK(str(e, text) != 0);
    rl_j_ref keep = hold(str(e, "kept \xe2\x82\xac"));
    CHECK(f0 - rl_j_heap_free() >= 100 * 56);
    rl_j_gc(e);
    CHECK_EQ(f0 - rl_j_heap_free(), jobj_object_size(keep));
    CHECK_EQ(jobj_object_size(keep), 32);
    CHECK_EQ(rl_j_string_length(keep), 6);
    CHECK_EQ(rl_j_string_char_at(keep, 5), 0x20AC);
    held_n = 0;
}

TEST(jobj_string_layout_needs_its_offsets)
{
    CHECK(set_layout(7) != 0);
    make_prog();
    lib.string_layout = RL_J_STRING_INLINE;
    lib.string_data = 0;
    rl_j_config c = config(1u << 20);
    CHECK(rl_core_init(&test_guest, &test_cpu) != 0 || rl_j_init(&prog, &c) != 0);
    make_prog();
    lib.string_layout = RL_J_STRING_BYTES_CODER;
    lib.string_coder = 0;
    CHECK(rl_core_init(&test_guest, &test_cpu) != 0 || rl_j_init(&prog, &c) != 0);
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
    CHECK(e->exc == 0);
    rl_j_thread_join(e, t, 0);
    CHECK(e->exc == 0);
    CHECK(!rl_j_thread_alive(t));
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


static rl_j_ref node(rl_j_env *e, rl_j_ref a, rl_j_ref b)
{
    rl_j_ref n = rl_j_new(e, &cls[C_NODE]);
    if (n) {
        jobj_set32(n, 8, a);
        jobj_set32(n, 12, b);
    }
    return n;
}

TEST(jobj_clone_keeps_its_source_through_a_collection)
{
    held_n = 0;
    rl_j_env *e = boot_with(config(4096));
    CHECK(e != NULL);
    rl_j_ref src = hold(rl_j_array_new(e, &cls[C_AI], 16));
    CHECK(src != 0);
    for (uint32_t i = 0; i < 16; i++)
        jobj_set32(src, RL_J_ARRAY_DATA + 4 * i, 0x5A5A0000u + i);
    while (hold(rl_j_array_new(e, &cls[C_AI], 16)))
        ;
    CHECK(exc_is(e, C_OOME));
    e->exc = 0;
    held_n = 0;
    uint32_t runs = jobj_g.gc_count;
    rl_j_ref copy = rl_j_clone(e, src);
    CHECK(copy != 0);
    CHECK(jobj_g.gc_count > runs);
    CHECK(jobj_is_object(src));
    CHECK(copy != src);
    for (uint32_t i = 0; i < 16; i++)
        CHECK_EQ(jobj_get32(copy, RL_J_ARRAY_DATA + 4 * i), 0x5A5A0000u + i);
}

TEST(jobj_gc_frees_unreachable_keeps_reachable)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    uint64_t f0 = rl_j_heap_free();
    rl_j_ref a = node(e, 0, 0), b = node(e, a, 0);
    jobj_set32(a, 8, b);
    rl_j_ref leaf = rl_j_array_new(e, &cls[C_AI], 4);
    rl_j_ref arr = rl_j_array_new(e, &cls[C_AOBJECT], 2);
    jobj_set32(arr, RL_J_ARRAY_DATA, leaf);
    jobj_set32(b, 12, arr);
    rl_j_ref c = node(e, 0, 0), d = node(e, c, 0);
    jobj_set32(c, 8, d);
    rl_j_ref g = node(e, c, 0);
    hold(a);
    uint64_t live = 16 + 16 + 32 + 24;
    CHECK_EQ(f0 - rl_j_heap_free(), live + 3 * 16);
    uint32_t runs = jobj_g.gc_count;
    rl_j_gc(e);
    CHECK_EQ(jobj_g.gc_count, runs + 1);
    CHECK_EQ(f0 - rl_j_heap_free(), live);
    CHECK(jobj_is_object(a) && jobj_is_object(b) && jobj_is_object(arr) && jobj_is_object(leaf));
    CHECK(!jobj_is_object(c) && !jobj_is_object(d) && !jobj_is_object(g));
    CHECK_EQ(jobj_get32(a, 8), b);
    CHECK_EQ(jobj_get32(b, 8), a);
    CHECK_EQ(jobj_get32(arr, RL_J_ARRAY_DATA), leaf);
    CHECK_EQ(rl_j_array_length(e, leaf), 4);
    rl_j_ref n = node(e, 0, 0);
    CHECK(n != 0 && n < arr + 32);
    held_n = 0;
    rl_j_gc(e);
    CHECK_EQ(rl_j_heap_free(), f0);
    CHECK(!jobj_is_object(a) && !jobj_is_object(leaf));
}

TEST(jobj_gc_roots_kept)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref s = node(e, 0, 0), r = node(e, 0, 0), gone = node(e, 0, 0), x = node(e, 0, 0);
    rl_j_ref inner = node(e, 0, 0);
    jobj_set32(s, 8, inner);
    memcpy(statics_holder, &s, sizeof s);
    uint32_t h = rl_j_root_add(r), hg = rl_j_root_add(gone);
    rl_j_root_remove(hg);
    rl_j_ref m = rl_j_class_object(e, &cls[C_BASE]);
    rl_j_ref k = rl_j_string(e, 0);
    rl_j_ref t = e->thread, oome = jobj_g.oome;
    e->exc = x;
    rl_j_gc(e);
    CHECK(jobj_is_object(s) && jobj_is_object(inner) && jobj_is_object(r) && jobj_is_object(x));
    CHECK(jobj_is_object(m) && jobj_is_object(k) && jobj_is_object(t) && jobj_is_object(oome));
    CHECK(jobj_is_object(jobj_get32(k, 8)));
    CHECK(!jobj_is_object(gone));
    CHECK(rl_j_class_from_object(m) == &cls[C_BASE]);
    CHECK_EQ(rl_j_string(e, 0), k);
    e->exc = 0;
    rl_j_root_remove(h);
    memset(statics_holder, 0, sizeof statics_holder);
    rl_j_gc(e);
    CHECK(!jobj_is_object(s) && !jobj_is_object(inner) && !jobj_is_object(r) && !jobj_is_object(x));
    CHECK(jobj_is_object(m) && jobj_is_object(k) && jobj_is_object(t));
}

TEST(jobj_gc_conservative_scanner)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref a = node(e, 0, 0), arr = rl_j_array_new(e, &cls[C_AI], 8), b = node(e, 0, 0);
    hold(a);
    hold(arr + 8);
    hold(b + 4);
    hold(0xFFFFFFF0u);
    hold(3);
    int before = scans;
    rl_j_gc(e);
    CHECK(scans > before);
    CHECK(jobj_is_object(a));
    CHECK(!jobj_is_object(arr));
    CHECK(!jobj_is_object(b));
    jobj_g.cfg.scanner = NULL;
    rl_j_gc(e);
    CHECK(!jobj_is_object(a));
}

TEST(jobj_gc_weak_reference)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref w1 = hold(rl_j_new(e, &cls[C_WEAKREF])), w2 = hold(rl_j_new(e, &cls[C_WEAKREF]));
    rl_j_ref x = node(e, 0, 0), y = hold(node(e, 0, 0));
    rl_j_ref z = node(e, 0, 0), w3 = rl_j_new(e, &cls[C_WEAKREF]);
    hold(node(e, w3, 0));
    jobj_set32(w1, 8, x);
    jobj_set32(w2, 8, y);
    jobj_set32(w3, 8, z);
    rl_j_gc(e);
    CHECK_EQ(jobj_get32(w1, 8), 0);
    CHECK(!jobj_is_object(x));
    CHECK_EQ(jobj_get32(w2, 8), y);
    CHECK(jobj_is_object(y));
    CHECK(jobj_is_object(w3));
    CHECK_EQ(jobj_get32(w3, 8), 0);
    CHECK(!jobj_is_object(z));
}

TEST(jobj_gc_oome_only_after_collection)
{
    rl_j_env *e = boot_with(config(8192));
    CHECK(e != NULL);
    uint32_t runs = jobj_g.gc_count;
    for (int i = 0; i < 2000; i++) {
        rl_j_ref r = rl_j_array_new(e, &cls[C_AI], 60);
        CHECK(r != 0);
        CHECK(e->exc == 0);
    }
    CHECK(jobj_g.gc_count > runs + 10);
    rl_j_ref oome = jobj_g.oome;
    int n = 0;
    for (;;) {
        rl_j_ref r = rl_j_array_new(e, &cls[C_AI], 60);
        if (!r)
            break;
        hold(r);
        n++;
    }
    CHECK(n > 10);
    CHECK_EQ(e->exc, oome);
    e->exc = 0;
    runs = jobj_g.gc_count;
    CHECK(rl_j_new(e, &cls[C_NODE]) != 0 || e->exc == oome);
    e->exc = 0;
    while (hold(rl_j_new(e, &cls[C_OBJECT])))
        ;
    CHECK_EQ(e->exc, oome);
    CHECK(jobj_g.gc_count > runs);
    CHECK_EQ(rl_j_heap_free(), 0);
    e->exc = 0;
    held_n = 1;
    CHECK(rl_j_array_new(e, &cls[C_AI], 60) != 0);
}

TEST(jobj_gc_heap_reserve_collects)
{
    rl_j_env *e = boot_with(config(8192));
    CHECK(e != NULL);
    uint64_t f0 = rl_j_heap_free();
    while (rl_j_heap_free() >= 1024)
        CHECK(rl_j_array_new(e, &cls[C_AB], 200) != 0);
    uint32_t runs = jobj_g.gc_count;
    CHECK(rl_j_heap_reserve(e, 2048));
    CHECK_EQ(jobj_g.gc_count, runs + 1);
    CHECK_EQ(rl_j_heap_free(), f0 - 2048);
    hold(rl_j_array_new(e, &cls[C_AB], 1000));
    runs = jobj_g.gc_count;
    uint64_t f = rl_j_heap_free();
    CHECK(!rl_j_heap_reserve(e, f + 1));
    CHECK_EQ(jobj_g.gc_count, runs + 1);
    CHECK_EQ(e->exc, jobj_g.oome);
    e->exc = 0;
    CHECK_EQ(rl_j_heap_free(), f);
    CHECK(rl_j_heap_reserve(e, f));
    CHECK_EQ(rl_j_heap_free(), 0);
    CHECK(rl_j_new(e, &cls[C_OBJECT]) == 0);
    CHECK_EQ(e->exc, jobj_g.oome);
    e->exc = 0;
    rl_j_heap_release(f + 2048);
    CHECK_EQ(rl_j_heap_total(), 8192);
}

TEST(jobj_gc_free_and_total_exact)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_gc(e);
    uint64_t f0 = rl_j_heap_free();
    CHECK(rl_j_heap_reserve(e, 4000));
    rl_j_ref keep = hold(rl_j_array_new(e, &cls[C_AJ], 9));
    uint64_t kept = 16 + 72;
    for (int i = 0; i < 100; i++)
        rl_j_array_new(e, &cls[C_AB], i);
    CHECK(rl_j_heap_free() < f0 - 4000 - kept);
    rl_j_gc(e);
    CHECK_EQ(rl_j_heap_free(), f0 - 4000 - kept);
    CHECK_EQ(rl_j_heap_total(), 1u << 20);
    rl_j_gc(e);
    CHECK_EQ(rl_j_heap_free(), f0 - 4000 - kept);
    rl_j_heap_release(4000);
    held_n = 0;
    rl_j_gc(e);
    CHECK_EQ(rl_j_heap_free(), f0);
    (void)keep;
}

static const rl_j_method_info method_shrink = { .name = "shrink", .descriptor = "()V" };
static const rl_j_site site_shrink = { &method_shrink, 0 };

TEST(jobj_gc_side_maps_shrink)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    for (int i = 0; i < 5; i++) {
        rl_j_throw_npe(e);
        rl_j_unwind_site(e, &site_shrink);
        e->exc = 0;
    }
    rl_j_throw_npe(e);
    rl_j_unwind_site(e, &site_shrink);
    rl_j_ref kept_exc = hold(rl_j_exception_take(e));
    CHECK_EQ(jobj_g.traces.count, 6);
    rl_j_class_init(e, &cls[C_INITFAIL]);
    CHECK(exc_is(e, C_EIIE));
    rl_j_ref eiie = rl_j_exception_take(e);
    rl_j_ref cause = jobj_init_cause(eiie);
    CHECK(cause != 0);
    hold(eiie);
    rl_j_ref fake = rl_j_new(e, &cls[C_CLASS]);
    CHECK(jobj_map_put(&jobj_g.mirrors, fake, C_BASE));
    rl_j_ref mirror = rl_j_class_object(e, &cls[C_DERIVED]);
    uint32_t mirrors = jobj_g.mirrors.count;
    rl_j_ref k = rl_j_string(e, 0);
    rl_j_string_intern(e, str(e, "transient"));
    rl_j_ref kept_str = hold(str(e, "kept"));
    CHECK_EQ(rl_j_string_intern(e, kept_str), kept_str);
    uint32_t interned = jobj_g.intern_count;
    rl_j_ref hashed = rl_j_new(e, &cls[C_OBJECT]);
    rl_j_identity_hash(hashed);
    rl_j_monitor_enter(e, hashed);
    rl_j_monitor_exit(e, hashed);
    rl_j_ref hashed2 = hold(rl_j_new(e, &cls[C_OBJECT]));
    int32_t h2 = rl_j_identity_hash(hashed2);
    rl_j_monitor_enter(e, hashed2);
    CHECK_EQ(jobj_g.mon_live, 2);
    CHECK_EQ(jobj_g.traces.count, 6);
    rl_j_gc(e);
    CHECK_EQ(jobj_g.traces.count, 1);
    CHECK(jobj_stack_trace(kept_exc) != NULL);
    CHECK_EQ(jobj_g.causes.count, 1);
    CHECK_EQ(jobj_init_cause(eiie), cause);
    CHECK(jobj_is_object(cause));
    CHECK(jobj_is_object(jobj_get32(cause, 8)));
    CHECK_EQ(jobj_g.mirrors.count, mirrors - 1);
    CHECK(rl_j_class_from_object(mirror) == &cls[C_DERIVED]);
    CHECK_EQ(jobj_g.intern_count, interned - 1);
    CHECK_EQ(rl_j_string_intern(e, str(e, "kept")), kept_str);
    CHECK_EQ(rl_j_string_intern(e, str(e, "hello")), k);
    CHECK_EQ(jobj_g.mon_live, 1);
    CHECK_EQ(rl_j_identity_hash(hashed2), (uint32_t)h2);
    rl_j_monitor_exit(e, hashed2);
    CHECK(e->exc == 0);
    rl_j_gc(e);
    CHECK_EQ(jobj_g.mon_live, 0);
    CHECK_EQ(rl_j_identity_hash(hashed2), (uint32_t)h2);
    uint32_t lw = jobj_get32(hashed2, 4);
    CHECK_EQ(lw & JOBJ_LW_SHAPE_MASK, JOBJ_LW_NEUTRAL);
    held_n = 0;
    rl_j_gc(e);
    CHECK_EQ(jobj_g.traces.count, 0);
    CHECK_EQ(jobj_g.causes.count, 0);
    CHECK(!jobj_is_object(cause));
}

TEST(jobj_gc_identity_hash_stable)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref a = hold(rl_j_new(e, &cls[C_OBJECT])), b = hold(rl_j_new(e, &cls[C_OBJECT]));
    int32_t ha = rl_j_identity_hash(a);
    for (int i = 0; i < 50; i++)
        rl_j_array_new(e, &cls[C_AB], 100);
    rl_j_gc(e);
    CHECK_EQ(rl_j_identity_hash(a), (uint32_t)ha);
    rl_j_monitor_enter(e, b);
    CHECK_EQ(jobj_get32(b, 4) & JOBJ_LW_SHAPE_MASK, JOBJ_LW_THIN);
    int32_t hb = rl_j_identity_hash(b);
    CHECK_EQ(jobj_get32(b, 4) & JOBJ_LW_SHAPE_MASK, JOBJ_LW_INFLATED);
    rl_j_gc(e);
    CHECK_EQ(rl_j_identity_hash(b), (uint32_t)hb);
    rl_j_monitor_exit(e, b);
    CHECK(e->exc == 0);
    rl_j_gc(e);
    CHECK_EQ(jobj_get32(b, 4) & JOBJ_LW_SHAPE_MASK, JOBJ_LW_NEUTRAL);
    CHECK_EQ(rl_j_identity_hash(b), (uint32_t)hb);
    CHECK(ha != hb);
}

static struct rl_j_thread priv2;
static rl_j_env env2;

static bool add_env2(void)
{
    memset(&priv2, 0, sizeof priv2);
    env2 = (rl_j_env){ .priv = &priv2 };
    return jobj_env_add(&env2) == 0;
}

TEST(jobj_gc_handshake)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    CHECK(add_env2());
    CHECK(priv2.lock_id != e->priv->lock_id);
    rl_j_gc(e);
    CHECK_EQ(env2.poll, 1);
    CHECK_EQ(e->poll, 0);
    rl_j_enter_java(&env2);
    rl_j_safepoint(&env2);
    CHECK_EQ(env2.poll, 0);
    rl_j_leave_java(&env2);
    rl_j_ref x = node(e, 0, 0);
    env2.exc = x;
    rl_j_gc(e);
    CHECK(jobj_is_object(x));
    env2.exc = 0;
    jobj_env_discard(&env2);
    rl_j_gc(e);
    CHECK(!jobj_is_object(x));
}

TEST(jobj_monitor_thin_recursion_overflow)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref o = hold(rl_j_new(e, &cls[C_OBJECT]));
    rl_j_monitor_enter(e, o);
    uint32_t lw = jobj_get32(o, 4);
    CHECK_EQ(lw & JOBJ_LW_SHAPE_MASK, JOBJ_LW_THIN);
    CHECK_EQ(lw >> 16, e->priv->lock_id);
    rl_j_monitor_enter(e, o);
    CHECK_EQ((jobj_get32(o, 4) >> 2) & 0x3FFFu, 1);
    const int n = 20000;
    for (int i = 2; i < n; i++)
        rl_j_monitor_enter(e, o);
    CHECK(e->exc == 0);
    CHECK_EQ(jobj_get32(o, 4) & JOBJ_LW_SHAPE_MASK, JOBJ_LW_INFLATED);
    for (int i = 0; i < n; i++)
        rl_j_monitor_exit(e, o);
    CHECK(e->exc == 0);
    rl_j_monitor_exit(e, o);
    CHECK(exc_is(e, C_IMSE));
    e->exc = 0;
    rl_j_ref p = rl_j_new(e, &cls[C_OBJECT]);
    rl_j_monitor_enter(e, p);
    rl_j_monitor_exit(e, p);
    CHECK_EQ(jobj_get32(p, 4), 0);
}

TEST(jobj_monitor_ownership_checks)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    CHECK(add_env2());
    rl_j_ref o = rl_j_new(e, &cls[C_OBJECT]), q = rl_j_new(e, &cls[C_OBJECT]);
    rl_j_monitor_enter(&env2, o);
    CHECK(env2.exc == 0);
    rl_j_monitor_exit(e, o);
    CHECK(exc_is(e, C_IMSE));
    e->exc = 0;
    rl_j_monitor_wait(e, o, 1, 0);
    CHECK(exc_is(e, C_IMSE));
    e->exc = 0;
    rl_j_monitor_notify(e, o);
    CHECK(exc_is(e, C_IMSE));
    e->exc = 0;
    rl_j_monitor_notify_all(e, o);
    CHECK(exc_is(e, C_IMSE));
    e->exc = 0;
    rl_j_identity_hash(o);
    CHECK_EQ(jobj_get32(o, 4) & JOBJ_LW_SHAPE_MASK, JOBJ_LW_INFLATED);
    rl_j_monitor_exit(e, o);
    CHECK(exc_is(e, C_IMSE));
    e->exc = 0;
    rl_j_monitor_notify_all(e, o);
    CHECK(exc_is(e, C_IMSE));
    e->exc = 0;
    rl_j_monitor_exit(&env2, o);
    CHECK(env2.exc == 0);
    rl_j_monitor_exit(&env2, o);
    CHECK(env2.exc != 0);
    env2.exc = 0;
    rl_j_monitor_notify(e, q);
    CHECK(exc_is(e, C_IMSE));
    e->exc = 0;
    rl_j_monitor_wait(e, 0, 1, 0);
    CHECK(exc_is(e, C_NPE));
}

TEST(jobj_monitor_inflates_when_hashed)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref o = rl_j_new(e, &cls[C_OBJECT]);
    int32_t h = rl_j_identity_hash(o);
    rl_j_monitor_enter(e, o);
    CHECK_EQ(jobj_get32(o, 4) & JOBJ_LW_SHAPE_MASK, JOBJ_LW_INFLATED);
    CHECK_EQ(rl_j_identity_hash(o), (uint32_t)h);
    rl_j_monitor_enter(e, o);
    rl_j_monitor_notify(e, o);
    rl_j_monitor_exit(e, o);
    rl_j_monitor_exit(e, o);
    CHECK(e->exc == 0);
    CHECK_EQ(rl_j_identity_hash(o), (uint32_t)h);
    rl_j_monitor_exit(e, o);
    CHECK(exc_is(e, C_IMSE));
}

TEST(jobj_monitor_timed_wait_times_out)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref o = rl_j_new(e, &cls[C_OBJECT]);
    rl_j_monitor_enter(e, o);
    rl_j_monitor_enter(e, o);
    uint64_t t0 = rl_clock_ns();
    rl_j_monitor_wait(e, o, 30, 500);
    CHECK(e->exc == 0);
    CHECK(rl_clock_ns() - t0 >= 30000000u);
    CHECK_EQ(jobj_get32(o, 4) & JOBJ_LW_SHAPE_MASK, JOBJ_LW_INFLATED);
    rl_j_monitor_exit(e, o);
    rl_j_monitor_exit(e, o);
    CHECK(e->exc == 0);
    rl_j_monitor_exit(e, o);
    CHECK(exc_is(e, C_IMSE));
}

static struct rl_thread *helper;
static rl_j_ref helper_obj;
static int helper_mode;

static void helper_body(struct rl_thread *t)
{
    (void)t;
    rl_sleep_ns(50000000u);
    if (helper_mode == 0) {
        rl_j_thread_interrupt(&env2, rl_j_main_env()->thread);
        return;
    }
    rl_j_enter_java(&env2);
    rl_j_monitor_enter(&env2, helper_obj);
    if (helper_mode == 1)
        rl_j_monitor_notify(&env2, helper_obj);
    else
        rl_sleep_ns(50000000u);
    rl_j_monitor_exit(&env2, helper_obj);
    rl_j_leave_java(&env2);
}

static bool start_helper(int mode, rl_j_ref o)
{
    helper_mode = mode;
    helper_obj = o;
    helper = rl_thread_alloc();
    return helper && rl_thread_spawn(helper, helper_body) == 0;
}

TEST(jobj_monitor_interrupt_during_wait)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    CHECK(add_env2());
    rl_j_ref o = rl_j_new(e, &cls[C_OBJECT]);
    rl_j_monitor_enter(e, o);
    rl_j_thread_interrupt(e, e->thread);
    rl_j_monitor_wait(e, o, 5000, 0);
    CHECK(exc_is(e, C_INTERRUPTED));
    CHECK(!rl_j_thread_interrupted(e, false));
    e->exc = 0;
    CHECK(start_helper(0, o));
    uint64_t t0 = rl_clock_ns();
    rl_j_monitor_wait(e, o, 5000, 0);
    uint64_t took = rl_clock_ns() - t0;
    rl_thread_join(helper);
    CHECK(exc_is(e, C_INTERRUPTED));
    CHECK(took < 4000000000u);
    CHECK(!rl_j_thread_interrupted(e, false));
    e->exc = 0;
    rl_j_monitor_exit(e, o);
    CHECK(e->exc == 0);
}

TEST(jobj_monitor_notify_from_other_thread)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    CHECK(add_env2());
    rl_j_ref o = rl_j_new(e, &cls[C_OBJECT]);
    rl_j_monitor_enter(e, o);
    CHECK(start_helper(1, o));
    uint64_t t0 = rl_clock_ns();
    rl_j_monitor_wait(e, o, 5000, 0);
    uint64_t took = rl_clock_ns() - t0;
    rl_thread_join(helper);
    CHECK(e->exc == 0);
    CHECK(took < 4000000000u);
    rl_j_monitor_exit(e, o);
    CHECK(e->exc == 0);
    rl_j_monitor_exit(e, o);
    CHECK(exc_is(e, C_IMSE));
}

TEST(jobj_monitor_contended_enter)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    CHECK(add_env2());
    rl_j_ref o = rl_j_new(e, &cls[C_OBJECT]);
    CHECK(start_helper(2, o));
    rl_sleep_ns(80000000u);
    rl_j_monitor_enter(e, o);
    CHECK(e->exc == 0);
    rl_j_monitor_exit(e, o);
    CHECK(e->exc == 0);
    rl_thread_join(helper);
    rl_j_monitor_exit(e, o);
    CHECK(exc_is(e, C_IMSE));
}

/** @brief A Thread object whose run() is body (the Thread class's int field at 12 picks it). */
static rl_j_ref new_thread(rl_j_env *e, thread_body *body)
{
    uint32_t k = body_count;
    for (uint32_t i = 0; i < body_count; i++)
        if (bodies[i] == body)
            k = i;
    if (k == body_count && body_count < sizeof bodies / sizeof bodies[0])
        bodies[body_count++] = body;
    rl_j_ref t = hold(rl_j_new(e, &cls[C_THREAD]));
    if (t)
        jobj_set32(t, 12, k);
    return t;
}

/** @brief Lets one host millisecond pass with e outside Java code (a collection does not wait for it). */
static void pause_ms(rl_j_env *e, uint32_t ms)
{
    rl_j_leave_java(e);
    rl_sleep_ns((uint64_t)ms * 1000000u);
    rl_j_enter_java(e);
}

/** @brief Waits at most 5 s of host time for cond, polling every millisecond outside Java code. */
#define WAIT_FOR(e, cond)                                                                                        \
    do {                                                                                                         \
        uint64_t t0_ = rl_clock_ns();                                                                            \
        while (!(cond) && rl_clock_ns() - t0_ < 5000000000ull)                                                   \
            pause_ms(e, 1);                                                                                      \
    } while (0)

static int ld(const int *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static void st_(int *p, int v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }

static int simple_ran;
static rl_j_env *simple_env;

static void body_simple(rl_j_env *e, rl_j_ref self)
{
    simple_env = e;
    st_(&simple_ran, 1 + (rl_j_current() == e) + (e->thread == self) + (rl_j_thread_count() == 2));
}

TEST(jobj_thread_start_run_join)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref t = new_thread(e, body_simple);
    CHECK(!rl_j_thread_alive(t));
    rl_j_thread_start(e, t);
    CHECK(e->exc == 0);
    CHECK(jobj_get32(t, 8) > 1);
    rl_j_thread_join(e, t, 0);
    CHECK(e->exc == 0);
    CHECK_EQ(ld(&simple_ran), 4);
    CHECK(simple_env != e);
    CHECK(!rl_j_thread_alive(t));
    CHECK_EQ(rl_j_thread_count(), 1);
    rl_j_thread_start(e, t);
    CHECK(exc_is(e, C_ITSE));
    e->exc = 0;
    rl_j_thread_start(e, 0);
    CHECK(exc_is(e, C_NPE));
}

static int release_flag;
static int blocker_in;

static void body_blocker(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    st_(&blocker_in, 1);
    while (!ld(&release_flag) && !e->exc)
        rl_j_thread_sleep(e, 1, 0);
}

TEST(jobj_thread_double_start_throws)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref t = new_thread(e, body_blocker);
    rl_j_thread_start(e, t);
    CHECK(e->exc == 0);
    WAIT_FOR(e, ld(&blocker_in));
    CHECK(rl_j_thread_alive(t));
    CHECK_EQ(rl_j_thread_count(), 2);
    rl_j_thread_start(e, t);
    CHECK(exc_is(e, C_ITSE));
    e->exc = 0;
    rl_j_thread_set_priority(e, t, 0);
    CHECK(exc_is(e, C_IAE));
    e->exc = 0;
    rl_j_thread_set_priority(e, t, 7);
    CHECK(e->exc == 0);
    st_(&release_flag, 1);
    rl_j_thread_join(e, t, 0);
    CHECK(e->exc == 0);
    CHECK(!rl_j_thread_alive(t));
    CHECK_EQ(rl_j_thread_count(), 1);
}

static int uncaught_n;
static rl_j_ref uncaught_thread, uncaught_exc;

static void record_uncaught(rl_j_env *e, rl_j_ref thread, rl_j_ref exc)
{
    (void)e;
    uncaught_thread = thread;
    uncaught_exc = hold(exc);
    __atomic_fetch_add(&uncaught_n, 1, __ATOMIC_ACQ_REL);
}

static void body_throws(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    rl_j_throw_new(e, &cls[C_RUNTIME], "boom");
}

TEST(jobj_thread_uncaught_ends_only_that_thread)
{
    rl_j_config c = config(1u << 20);
    c.uncaught = record_uncaught;
    rl_j_env *e = boot_with(c);
    CHECK(e != NULL);
    rl_j_ref t = new_thread(e, body_throws);
    rl_j_thread_start(e, t);
    rl_j_thread_join(e, t, 0);
    CHECK(e->exc == 0);
    CHECK_EQ(ld(&uncaught_n), 1);
    CHECK(uncaught_thread == t);
    CHECK(rl_j_class_of(uncaught_exc) == &cls[C_RUNTIME]);
    CHECK(message_is(uncaught_exc, "boom"));
    CHECK(!rl_j_thread_alive(t));
    CHECK_EQ(rl_j_thread_count(), 1);
    rl_j_ref u = new_thread(e, body_simple);
    rl_j_thread_start(e, u);
    rl_j_thread_join(e, u, 0);
    CHECK_EQ(ld(&simple_ran), 4);
}

TEST(jobj_thread_uncaught_default_logs)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref t = new_thread(e, body_throws);
    rl_j_thread_start(e, t);
    rl_j_thread_join(e, t, 0);
    CHECK(e->exc == 0);
    CHECK_EQ(rl_j_thread_count(), 1);
    CHECK(rl_j_new(e, &cls[C_OBJECT]) != 0);
}

static int sleeper_in, sleeper_got_interrupt, sleeper_still_flagged;

static void body_sleeper(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    st_(&sleeper_in, 1);
    rl_j_thread_sleep(e, 10000, 0);
    sleeper_still_flagged = rl_j_thread_interrupted(e, false);
    st_(&sleeper_got_interrupt, exc_is(e, C_INTERRUPTED) ? 1 : 2);
    e->exc = 0;
}

TEST(jobj_thread_sleep_interrupted_throws_and_clears)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref t = new_thread(e, body_sleeper);
    rl_j_thread_start(e, t);
    WAIT_FOR(e, ld(&sleeper_in));
    uint64_t t0 = rl_clock_ns();
    rl_j_thread_interrupt(e, t);
    rl_j_thread_join(e, t, 0);
    CHECK(rl_clock_ns() - t0 < 5000000000ull);
    CHECK_EQ(ld(&sleeper_got_interrupt), 1);
    CHECK(!sleeper_still_flagged);
}

TEST(jobj_thread_join_with_timeout)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref t = new_thread(e, body_sleeper);
    rl_j_thread_start(e, t);
    uint64_t t0 = rl_clock_ns();
    rl_j_thread_join(e, t, 50);
    CHECK(e->exc == 0);
    CHECK(rl_clock_ns() - t0 >= 50000000u);
    CHECK(rl_j_thread_alive(t));
    rl_j_thread_interrupt(e, e->thread);
    rl_j_thread_join(e, t, 0);
    CHECK(exc_is(e, C_INTERRUPTED));
    CHECK(!rl_j_thread_interrupted(e, false));
    e->exc = 0;
    rl_j_thread_join(e, t, -1);
    CHECK(exc_is(e, C_IAE));
    e->exc = 0;
    rl_j_thread_interrupt(e, t);
    rl_j_thread_join(e, t, 0);
    CHECK(e->exc == 0);
    CHECK(!rl_j_thread_alive(t));
    CHECK_EQ(ld(&sleeper_got_interrupt), 1);
}

static rl_j_ref shared_obj;
static int waiter_waiting, waiter_go, waiter_got;

static void body_waiter(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    rl_j_monitor_enter(e, shared_obj);
    st_(&waiter_waiting, 1);
    while (!ld(&waiter_go) && !e->exc)
        rl_j_monitor_wait(e, shared_obj, 0, 0);
    st_(&waiter_got, e->exc ? 2 : 1);
    rl_j_monitor_exit(e, shared_obj);
}

TEST(jobj_thread_wait_notify_across_threads)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    shared_obj = hold(rl_j_new(e, &cls[C_OBJECT]));
    rl_j_ref t = new_thread(e, body_waiter);
    rl_j_thread_start(e, t);
    WAIT_FOR(e, ld(&waiter_waiting));
    rl_j_monitor_enter(e, shared_obj);
    st_(&waiter_go, 1);
    rl_j_monitor_notify(e, shared_obj);
    rl_j_monitor_exit(e, shared_obj);
    CHECK(e->exc == 0);
    rl_j_thread_join(e, t, 0);
    CHECK_EQ(ld(&waiter_got), 1);
}

static int counter;

static void body_counter(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    for (int i = 0; i < 2000; i++) {
        rl_j_monitor_enter(e, shared_obj);
        int v = counter;
        if (i % 64 == 0)
            rl_host_yield();
        counter = v + 1;
        rl_j_monitor_exit(e, shared_obj);
        if (__atomic_load_n(&e->poll, __ATOMIC_RELAXED))
            rl_j_safepoint(e);
    }
}

TEST(jobj_thread_contended_monitor_four_threads)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    shared_obj = hold(rl_j_new(e, &cls[C_OBJECT]));
    rl_j_ref t[4];
    for (int i = 0; i < 4; i++)
        t[i] = new_thread(e, body_counter);
    rl_j_monitor_enter(e, shared_obj);
    for (int i = 0; i < 4; i++)
        rl_j_thread_start(e, t[i]);
    CHECK_EQ(rl_j_thread_count(), 5);
    rl_j_monitor_exit(e, shared_obj);
    for (int i = 0; i < 4; i++)
        rl_j_thread_join(e, t[i], 0);
    CHECK(e->exc == 0);
    CHECK_EQ(counter, 8000);
    CHECK_EQ(rl_j_thread_count(), 1);
}

static rl_j_ref root_slot(int k)
{
    rl_j_ref v;
    memcpy(&v, statics_roots + 4 * k, sizeof v);
    return v;
}

static void set_root_slot(int k, rl_j_ref v) { memcpy(statics_roots + 4 * k, &v, sizeof v); }

static int alloc_slot_next, alloc_done;
#define CHAIN 3000

static void body_allocator(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    int k = __atomic_fetch_add(&alloc_slot_next, 1, __ATOMIC_ACQ_REL);
    for (int i = 0; i < CHAIN && !e->exc; i++) {
        rl_j_ref n = node(e, root_slot(k), 0);
        if (!n)
            break;
        set_root_slot(k, n);
        rl_j_new(e, &cls[C_OBJECT]);
        if (__atomic_load_n(&e->poll, __ATOMIC_RELAXED))
            rl_j_safepoint(e);
    }
    __atomic_fetch_add(&alloc_done, 1, __ATOMIC_ACQ_REL);
}

TEST(jobj_thread_gc_while_threads_run)
{
    rl_j_env *e = boot_with(config(4u << 20));
    CHECK(e != NULL);
    rl_j_ref s = new_thread(e, body_sleeper);
    rl_j_thread_start(e, s);
    WAIT_FOR(e, ld(&sleeper_in));
    rl_j_ref a = new_thread(e, body_allocator), b = new_thread(e, body_allocator);
    rl_j_thread_start(e, a);
    rl_j_thread_start(e, b);
    uint32_t before = jobj_g.gc_count;
    uint64_t t0 = rl_clock_ns();
    for (int i = 0; i < 20; i++) {
        rl_j_gc(e);
        rl_j_safepoint(e);
    }
    CHECK(rl_clock_ns() - t0 < 5000000000ull);
    CHECK(jobj_g.gc_count >= before + 20);
    rl_j_thread_join(e, a, 0);
    rl_j_thread_join(e, b, 0);
    CHECK_EQ(ld(&alloc_done), 2);
    rl_j_gc(e);
    for (int k = 0; k < 2; k++) {
        int n = 0;
        for (rl_j_ref r = root_slot(k); r; r = jobj_get32(r, 8)) {
            CHECK(jobj_is_object(r));
            CHECK(rl_j_class_of(r) == &cls[C_NODE]);
            n++;
        }
        CHECK_EQ(n, CHAIN);
    }
    CHECK(rl_j_thread_alive(s));
    rl_j_thread_interrupt(e, s);
    rl_j_thread_join(e, s, 0);
    CHECK_EQ(ld(&sleeper_got_interrupt), 1);
}

static int attach_result;

static void attach_body(struct rl_thread *t)
{
    (void)t;
    int ok = 1;
    rl_j_env *a = rl_j_attach("host");
    ok &= a != NULL && a != rl_j_main_env() && rl_j_current() == a;
    if (!a) {
        st_(&attach_result, -1);
        return;
    }
    ok &= rl_j_attach("again") == a;
    ok &= rl_j_thread_count() == 2;
    ok &= a->thread != 0 && rl_j_thread_alive(a->thread);
    rl_j_ref n = node(a, 0, 0);
    ok &= n != 0 && a->exc == 0;
    rl_j_monitor_enter(a, n);
    rl_j_monitor_exit(a, n);
    rl_j_ref s = rl_j_string(a, 0);
    ok &= s != 0;
    rl_j_gc(a);
    ok &= jobj_is_object(a->thread) && a->exc == 0;
    rl_j_ref th = a->thread;
    rl_j_detach(a);
    ok &= rl_j_current() == NULL && rl_j_thread_count() == 1 && !rl_j_thread_alive(th);
    st_(&attach_result, ok ? 1 : 2);
}

TEST(jobj_attach_from_host_thread)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    CHECK(rl_j_attach("main") == e);
    struct rl_thread *h = rl_thread_alloc();
    CHECK(h != NULL);
    CHECK_EQ(rl_thread_spawn(h, attach_body), 0);
    rl_j_leave_java(e);
    rl_thread_join(h);
    rl_j_enter_java(e);
    CHECK_EQ(ld(&attach_result), 1);
    CHECK_EQ(rl_j_thread_count(), 1);
    rl_j_detach(e);
    CHECK(rl_j_current() == e);
}

static int post_log[512];
static int post_n;

static void post_task(rl_j_env *e, void *user)
{
    (void)e;
    int i = __atomic_fetch_add(&post_n, 1, __ATOMIC_ACQ_REL);
    if (i < 512)
        post_log[i] = (int)(intptr_t)user;
}

static void post_body(struct rl_thread *t)
{
    (void)t;
    for (int i = 0; i < 100; i++)
        rl_j_post(post_task, (void *)(intptr_t)100, 0);
}

TEST(jobj_post_order_and_run_posted)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    CHECK_EQ(rl_j_run_posted(e), UINT64_MAX);
    uint64_t now = rl_j_time_ms();
    uint64_t later = now + 3600000;
    rl_j_post(post_task, (void *)2, later);
    rl_j_post(post_task, (void *)1, 0);
    rl_j_post(post_task, (void *)3, 0);
    rl_j_post(post_task, (void *)4, 1);
    rl_j_post(post_task, (void *)5, later);
    rl_j_post(post_task, (void *)6, later - 1);
    CHECK_EQ(rl_j_run_posted(e), later - 1);
    CHECK_EQ(post_n, 3);
    CHECK_EQ(post_log[0], 1);
    CHECK_EQ(post_log[1], 3);
    CHECK_EQ(post_log[2], 4);
    struct rl_thread *h[4];
    for (int i = 0; i < 4; i++) {
        h[i] = rl_thread_alloc();
        CHECK(h[i] && rl_thread_spawn(h[i], post_body) == 0);
    }
    for (int i = 0; i < 4; i++)
        rl_thread_join(h[i]);
    CHECK_EQ(rl_j_run_posted(e), later - 1);
    CHECK_EQ(post_n, 403);
    CHECK_EQ(jobj_g.task_count, 3);
    CHECK_EQ(jobj_g.tasks[0].user, (void *)6);
    CHECK_EQ(jobj_g.tasks[1].user, (void *)2);
    CHECK_EQ(jobj_g.tasks[2].user, (void *)5);
}

static int spins, spin_quit;

static void body_spinner(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    while (!ld(&spin_quit) && !e->exc) {
        __atomic_fetch_add(&spins, 1, __ATOMIC_ACQ_REL);
        if (__atomic_load_n(&e->poll, __ATOMIC_RELAXED))
            rl_j_safepoint(e);
    }
}

TEST(jobj_suspend_all_stops_and_resume_restarts)
{
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref t = new_thread(e, body_spinner);
    rl_j_thread_start(e, t);
    WAIT_FOR(e, ld(&spins) > 0);
    rl_j_suspend_all();
    int c1 = ld(&spins);
    rl_sleep_ns(30000000u);
    CHECK_EQ(ld(&spins), c1);
    rl_j_suspend_all();
    rl_j_resume_all();
    rl_sleep_ns(20000000u);
    CHECK_EQ(ld(&spins), c1);
    rl_j_gc(e);
    CHECK_EQ(ld(&spins), c1);
    rl_j_resume_all();
    WAIT_FOR(e, ld(&spins) > c1);
    CHECK(ld(&spins) > c1);
    st_(&spin_quit, 1);
    rl_j_thread_join(e, t, 0);
    CHECK(!rl_j_thread_alive(t));
}

static rl_j_ref stop_o, stop_p;
static int stop_wait_in, stop_sleep_in, stop_continued;

static void body_stop_waiter(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    rl_j_monitor_enter(e, stop_o);
    st_(&stop_wait_in, 1);
    rl_j_monitor_wait(e, stop_o, 0, 0);
    if (!e->exc || rl_j_exception_is(e, &cls[C_THROWABLE]))
        st_(&stop_continued, 1);
}

static void body_stop_sleeper(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    rl_j_monitor_enter(e, stop_p);
    rl_j_monitor_enter(e, stop_o);
    rl_j_monitor_exit(e, stop_o);
    st_(&stop_sleep_in, 1);
    rl_j_thread_sleep(e, 10000, 0);
    if (!e->exc || rl_j_exception_is(e, &cls[C_THROWABLE]))
        st_(&stop_continued, 1);
}

static rl_j_env *deferred_worker;

static int defer_worker(rl_j_env *e, void (*body)(rl_j_env *))
{
    (void)body;
    deferred_worker = e;
    return 0;
}

/** @brief Step a started worker to registry removal, then run stop before any further worker cleanup. */
TEST(jobj_stop_all_at_worker_removal)
{
    static const rl_j_thread_backend backend = { .spawn = defer_worker };
    rl_j_config c = config(1u << 20);
    c.backend = &backend;
    rl_j_env *e = boot_with(c);
    CHECK(e != NULL);
    rl_j_ref t = new_thread(e, body_simple);
    rl_j_thread_start(e, t);
    CHECK(!e->exc && deferred_worker && deferred_worker == jobj_env_by_thread(t));
    CHECK_EQ(rl_j_thread_count(), 2);
    jobj_env_remove(deferred_worker);
    bool queued = jobj_g.zombies == deferred_worker->priv;
    rl_j_stop_all();
    CHECK_EQ(rl_j_thread_count(), 1);
    CHECK(queued);
    CHECK(!rl_j_thread_alive(t));
    CHECK(jobj_g.zombies == NULL);
}

TEST(jobj_stop_all_ends_blocked_threads_and_releases_monitors)
{
    rl_j_config c = config(1u << 20);
    c.uncaught = record_uncaught;
    rl_j_env *e = boot_with(c);
    CHECK(e != NULL);
    stop_o = hold(rl_j_new(e, &cls[C_OBJECT]));
    stop_p = hold(rl_j_new(e, &cls[C_OBJECT]));
    rl_j_ref w = new_thread(e, body_stop_waiter), s = new_thread(e, body_stop_sleeper);
    rl_j_thread_start(e, w);
    WAIT_FOR(e, ld(&stop_wait_in));
    rl_j_thread_start(e, s);
    WAIT_FOR(e, ld(&stop_sleep_in));
    CHECK_EQ(jobj_get32(stop_p, 4) & JOBJ_LW_SHAPE_MASK, JOBJ_LW_THIN);
    uint64_t t0 = rl_clock_ns();
    rl_j_stop_all();
    CHECK(rl_clock_ns() - t0 < 5000000000ull);
    CHECK_EQ(rl_j_thread_count(), 1);
    CHECK(!rl_j_thread_alive(w) && !rl_j_thread_alive(s));
    CHECK_EQ(ld(&stop_continued), 0);
    CHECK_EQ(ld(&uncaught_n), 0);
    CHECK_EQ(jobj_get32(stop_p, 4), 0);
    rl_j_monitor_enter(e, stop_p);
    rl_j_monitor_enter(e, stop_o);
    CHECK(e->exc == 0);
    rl_j_monitor_exit(e, stop_o);
    rl_j_monitor_exit(e, stop_p);
    CHECK(e->exc == 0);
    rl_j_thread_sleep(e, 1, 0);
    CHECK(e->exc == 0);
}

static rl_j_env *boot_det(const char *epoch)
{
    make_prog();
    if (rl_core_init(&test_guest, &test_cpu) != 0)
        return NULL;
    jobj_declare_settings();
    if (rl_settings_set("jobj.sched", "deterministic") != RL_SETTING_OK ||
        rl_settings_set("jobj.epoch_ms", epoch) != RL_SETTING_OK)
        return NULL;
    rl_j_config c = config(1u << 20);
    if (rl_j_init(&prog, &c) != 0)
        return NULL;
    return rl_j_main_env();
}

static char trace_buf[1024];
static int trace_n;

static void tracer(rl_j_env *e, char id)
{
    for (int i = 0; i < 300; i++) {
        if (trace_n < (int)sizeof trace_buf - 1)
            trace_buf[trace_n++] = id;
        rl_j_safepoint(e);
    }
}

static void body_trace_a(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    tracer(e, 'a');
}

static void body_trace_b(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    tracer(e, 'b');
}

static void trace_round(rl_j_env *e)
{
    trace_n = 0;
    rl_j_ref a = new_thread(e, body_trace_a), b = new_thread(e, body_trace_b);
    rl_j_thread_start(e, a);
    rl_j_thread_start(e, b);
    rl_j_thread_join(e, a, 0);
    rl_j_thread_join(e, b, 0);
    trace_buf[trace_n] = 0;
}

TEST(jobj_det_interleave_repeats)
{
    rl_j_env *e = boot_det("0");
    CHECK(e != NULL);
    CHECK(jobj_g.det);
    trace_round(e);
    CHECK_EQ(trace_n, 600);
    char first[1024];
    memcpy(first, trace_buf, sizeof first);
    int switches = 0;
    for (int i = 1; i < 600; i++)
        switches += first[i] != first[i - 1];
    CHECK(switches >= 4);
    trace_round(e);
    CHECK_EQ(trace_n, 600);
    CHECK(memcmp(first, trace_buf, 600) == 0);
    CHECK_EQ(rl_j_time_ns(), 0);
    CHECK_EQ(rl_j_thread_count(), 1);
}

static rl_j_env *boot_cfg(uint32_t sched, bool epoch_set, int64_t epoch, const char *setting)
{
    make_prog();
    if (rl_core_init(&test_guest, &test_cpu) != 0)
        return NULL;
    jobj_declare_settings();
    if (rl_settings_set("jobj.sched", setting) != RL_SETTING_OK || rl_settings_set("jobj.epoch_ms", "7") != RL_SETTING_OK)
        return NULL;
    rl_j_config c = config(1u << 20);
    c.sched = sched;
    c.epoch_set = epoch_set;
    c.epoch_ms = epoch;
    return rl_j_init(&prog, &c) == 0 ? rl_j_main_env() : NULL;
}

TEST(jobj_config_deterministic_wins_over_the_setting)
{
    CHECK(boot_cfg(RL_J_SCHED_DETERMINISTIC, true, 9000, "free") != NULL);
    CHECK(jobj_g.det);
    CHECK_EQ(rl_j_time_ms(), 9000);
}

TEST(jobj_config_free_wins_over_the_setting)
{
    CHECK(boot_cfg(RL_J_SCHED_FREE, false, 0, "deterministic") != NULL);
    CHECK(!jobj_g.det);
}

TEST(jobj_config_zero_takes_the_settings)
{
    CHECK(boot_cfg(RL_J_SCHED_SETTING, false, 0, "deterministic") != NULL);
    CHECK(jobj_g.det);
    CHECK_EQ(rl_j_time_ms(), 7);
}

TEST(jobj_config_epoch_wins_over_the_setting)
{
    CHECK(boot_cfg(RL_J_SCHED_SETTING, true, 0, "deterministic") != NULL);
    CHECK(jobj_g.det);
    CHECK_EQ(rl_j_time_ms(), 0);
}

static volatile int spin_flag;

static bool spin_until_flag(rl_j_env *e, long limit)
{
    for (long i = 0; i < limit; i++) {
        if (spin_flag)
            return true;
        if (__atomic_load_n(&e->poll, __ATOMIC_RELAXED))
            rl_j_safepoint(e);
    }
    return spin_flag != 0;
}

static void body_set_flag(rl_j_env *e, rl_j_ref self)
{
    (void)e;
    (void)self;
    spin_flag = 1;
}

static void body_spin_then_set(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    if (spin_until_flag(e, 2000000))
        spin_flag = 2;
}

TEST(jobj_det_spinning_thread_is_preempted)
{
    rl_j_env *e = boot_det("0");
    CHECK(e != NULL);
    spin_flag = 0;
    rl_j_ref t = new_thread(e, body_set_flag);
    rl_j_thread_start(e, t);
    CHECK(spin_until_flag(e, 2000000));
    rl_j_thread_join(e, t, 0);
    spin_flag = 0;
    rl_j_ref s = new_thread(e, body_spin_then_set);
    rl_j_thread_start(e, s);
    rl_j_thread_yield(e);
    rl_j_ref u = new_thread(e, body_set_flag);
    rl_j_thread_start(e, u);
    rl_j_thread_join(e, s, 0);
    rl_j_thread_join(e, u, 0);
    CHECK_EQ(spin_flag, 2);
    CHECK_EQ(rl_j_thread_count(), 1);
}

static uint64_t woke_a, woke_b;

static void body_sleep30(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    rl_j_thread_sleep(e, 30, 0);
    woke_a = rl_j_time_ms();
}

static void body_sleep70(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    rl_j_thread_sleep(e, 70, 0);
    woke_b = rl_j_time_ms();
}

TEST(jobj_det_virtual_clock_jumps_to_deadlines)
{
    rl_j_env *e = boot_det("1000000");
    CHECK(e != NULL);
    CHECK_EQ(rl_j_time_ms(), 1000000);
    CHECK_EQ(rl_j_time_ns(), 0);
    uint64_t h0 = rl_clock_ns();
    rl_j_ref b = new_thread(e, body_sleep70), a = new_thread(e, body_sleep30);
    rl_j_thread_start(e, b);
    rl_j_thread_start(e, a);
    rl_j_thread_join(e, b, 0);
    rl_j_thread_join(e, a, 0);
    CHECK_EQ(woke_a, 1000030);
    CHECK_EQ(woke_b, 1000070);
    CHECK_EQ(rl_j_time_ms(), 1000070);
    CHECK_EQ(rl_j_time_ns(), 70000000u);
    rl_j_thread_sleep(e, 5, 500);
    CHECK_EQ(rl_j_time_ns(), 75000500u);
    rl_j_ref o = rl_j_new(e, &cls[C_OBJECT]);
    rl_j_monitor_enter(e, o);
    rl_j_monitor_wait(e, o, 25, 0);
    rl_j_monitor_exit(e, o);
    CHECK(e->exc == 0);
    CHECK_EQ(rl_j_time_ns(), 100000500u);
    CHECK(rl_clock_ns() - h0 < 60000000u);
}

static uint64_t task_ran_at;
static rl_j_env *task_ran_on;
static uint64_t t_woke;

static void det_task(rl_j_env *e, void *user)
{
    (void)user;
    task_ran_at = rl_j_time_ms();
    task_ran_on = e;
}

static void body_sleep100(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    rl_j_thread_sleep(e, 100, 0);
    t_woke = rl_j_time_ms();
}

TEST(jobj_det_clock_stops_at_posted_task)
{
    rl_j_env *e = boot_det("5000");
    CHECK(e != NULL);
    rl_j_post(det_task, NULL, rl_j_time_ms() + 50);
    rl_j_ref t = new_thread(e, body_sleep100);
    rl_j_thread_start(e, t);
    rl_j_thread_sleep(e, 100, 0);
    CHECK(e->exc == 0);
    CHECK_EQ(task_ran_at, 5050);
    CHECK(task_ran_on == e);
    CHECK_EQ(rl_j_time_ms(), 5100);
    rl_j_thread_join(e, t, 0);
    CHECK_EQ(t_woke, 5100);
    CHECK_EQ(rl_j_run_posted(e), UINT64_MAX);
}

static int det_attach_result;

static void det_attach_body(struct rl_thread *t)
{
    (void)t;
    st_(&det_attach_result, rl_j_attach("native") == NULL ? 1 : 2);
}

TEST(jobj_det_attach_returns_null)
{
    rl_j_env *e = boot_det("0");
    CHECK(e != NULL);
    CHECK(rl_j_attach("main") == e);
    struct rl_thread *h = rl_thread_alloc();
    CHECK(h && rl_thread_spawn(h, det_attach_body) == 0);
    rl_thread_join(h);
    CHECK_EQ(ld(&det_attach_result), 1);
    CHECK_EQ(rl_j_thread_count(), 1);
}

static const uint32_t lines_run[6] = { 0, 10, 5, 12, 9, 15 };
static const uint32_t lines_early[2] = { 4, 20 };
static const rl_j_method_info m_run = { &cls[C_BASE], "run", "()V", "Base.java", lines_run, 3 };
static const rl_j_method_info m_early = { &cls[C_BASE], "early", "()V", "Base.java", lines_early, 1 };
static const rl_j_method_info m_nolines = { &cls[C_DERIVED], "plain", "(I)V", "Derived.java", NULL, 0 };
static const rl_j_method_info m_inner = { &cls[C_NODE], "inner", "()V", "Node.java", lines_run, 3 };
static const rl_j_method_info m_mid = { &cls[C_DERIVED], "mid", "()V", "Derived.java", lines_early, 1 };
static const rl_j_method_info m_outer = { &cls[C_BASE], "outer", "()V", NULL, lines_run, 3 };

static const rl_j_site s_run0 = { &m_run, 0 }, s_run3 = { &m_run, 3 }, s_run5 = { &m_run, 5 },
                       s_run7 = { &m_run, 7 }, s_run100 = { &m_run, 100 }, s_early2 = { &m_early, 2 },
                       s_early4 = { &m_early, 4 }, s_plain = { &m_nolines, 4 };
static const rl_j_site s_inner = { &m_inner, 6 }, s_mid = { &m_mid, 8 }, s_outer_call = { &m_outer, 5 },
                       s_outer_handler = { &m_outer, 9 };

static uint32_t tcount(rl_j_ref x)
{
    const jobj_trace *t = jobj_stack_trace(x);
    return t ? t->count : 0;
}

static bool tclosed(rl_j_ref x)
{
    const jobj_trace *t = jobj_stack_trace(x);
    return t && t->closed;
}

static const jobj_frame *tframe(rl_j_ref x, uint32_t i)
{
    const jobj_trace *t = jobj_stack_trace(x);
    return t && i < t->count ? &t->frames[i] : NULL;
}

static bool frame_is(rl_j_ref x, uint32_t i, const rl_j_method_info *m, int32_t line)
{
    const jobj_frame *f = tframe(x, i);
    return f && f->info == m && f->cls == m->cls && f->method == m->name && f->file == m->file && f->line == line;
}

static void walker3(rl_j_env *e, void (*each)(void *, const rl_j_class *, const char *, const char *, int32_t),
                    void *user)
{
    (void)e;
    each(user, &cls[C_BASE], "outer", NULL, -1);
    each(user, &cls[C_DERIVED], "call", "Derived.java", -1);
    each(user, &cls[C_NODE], "main", NULL, -1);
}

static rl_j_env *boot_trace(rl_j_stack_walker *w)
{
    rl_j_config c = config(1u << 20);
    c.walker = w;
    return boot_with(c);
}

TEST(jobj_trace_throw_at_maps_lines)
{
    rl_j_env *e = boot_trace(NULL);
    CHECK(e != NULL);
    static const struct {
        const rl_j_site *s;
        int32_t line;
    } cases[] = {
        { &s_run0, 10 }, { &s_run3, 10 }, { &s_run5, 12 }, { &s_run7, 12 }, { &s_run100, 15 },
        { &s_early2, -1 }, { &s_early4, 20 }, { &s_plain, -1 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        rl_j_ref x = rl_j_new(e, &cls[C_RUNTIME]);
        CHECK(x != 0);
        rl_j_throw_at(e, x, cases[i].s);
        CHECK_EQ(e->exc, x);
        CHECK_EQ(tcount(x), 1);
        CHECK(frame_is(x, 0, cases[i].s->method, cases[i].line));
        CHECK(!tclosed(x));
        e->exc = 0;
    }
}

TEST(jobj_trace_unwind_then_catch_closes)
{
    rl_j_env *e = boot_trace(NULL);
    CHECK(e != NULL);
    rl_j_ref x = rl_j_new(e, &cls[C_RUNTIME]);
    rl_j_throw_at(e, x, &s_inner);
    rl_j_unwind_site(e, &s_mid);
    rl_j_unwind_site(e, &s_outer_call);
    CHECK_EQ(tcount(x), 3);
    CHECK(!tclosed(x));
    CHECK_EQ(rl_j_catch_site(e, &s_outer_handler), x);
    CHECK(e->exc == 0);
    CHECK(tclosed(x));
    CHECK_EQ(tcount(x), 3);
    CHECK(frame_is(x, 0, &m_inner, 12));
    CHECK(frame_is(x, 1, &m_mid, 20));
    CHECK(frame_is(x, 2, &m_outer, 12));
    rl_j_throw_at(e, x, &s_run3);
    CHECK_EQ(e->exc, x);
    rl_j_unwind_site(e, &s_mid);
    CHECK_EQ(tcount(x), 3);
    CHECK(frame_is(x, 2, &m_outer, 12));
    CHECK(rl_j_catch_site(e, &s_run0) == x);
    CHECK_EQ(tcount(x), 3);
    CHECK(rl_j_catch_site(e, &s_run0) == 0);
}

TEST(jobj_trace_catch_in_own_method)
{
    rl_j_env *e = boot_trace(NULL);
    CHECK(e != NULL);
    rl_j_ref x = rl_j_new(e, &cls[C_RUNTIME]);
    rl_j_throw_at(e, x, &s_run5);
    CHECK_EQ(rl_j_catch_site(e, &s_run100), x);
    CHECK_EQ(tcount(x), 1);
    CHECK(frame_is(x, 0, &m_run, 12));
    CHECK(tclosed(x));
}

TEST(jobj_trace_recursive_catch)
{
    rl_j_env *e = boot_trace(NULL);
    CHECK(e != NULL);
    rl_j_ref x = rl_j_new(e, &cls[C_RUNTIME]);
    rl_j_throw_at(e, x, &s_run0);
    rl_j_unwind_site(e, &s_run5);
    CHECK_EQ(rl_j_catch_site(e, &s_run100), x);
    CHECK_EQ(tcount(x), 2);
    CHECK(frame_is(x, 0, &m_run, 10));
    CHECK(frame_is(x, 1, &m_run, 12));
}

TEST(jobj_trace_empty_at_catch_takes_site)
{
    rl_j_env *e = boot_trace(NULL);
    CHECK(e != NULL);
    rl_j_checkcast(e, rl_j_new(e, &cls[C_OBJECT]), &cls[C_STRING]);
    CHECK(exc_is(e, C_CCE));
    rl_j_ref x = e->exc;
    CHECK_EQ(tcount(x), 0);
    CHECK_EQ(rl_j_catch_site(e, &s_run7), x);
    CHECK_EQ(tcount(x), 1);
    CHECK(frame_is(x, 0, &m_run, 12));
    CHECK(tclosed(x));
}

TEST(jobj_trace_jobj_raised_then_unwind)
{
    rl_j_env *e = boot_trace(walker3);
    CHECK(e != NULL);
    rl_j_checkcast(e, rl_j_new(e, &cls[C_OBJECT]), &cls[C_STRING]);
    CHECK(exc_is(e, C_CCE));
    CHECK_EQ(tcount(e->exc), 0);
    rl_j_unwind_site(e, &s_run5);
    CHECK_EQ(tcount(e->exc), 1);
    CHECK(frame_is(e->exc, 0, &m_run, 12));
    e->exc = 0;
    rl_j_ref a = rl_j_array_new(e, &cls[C_ASTRING], 1);
    rl_j_astore_ref(e, a, 0, rl_j_new(e, &cls[C_OBJECT]));
    CHECK(exc_is(e, C_ASE));
    rl_j_unwind_site(e, &s_plain);
    rl_j_unwind_site(e, &s_mid);
    CHECK_EQ(tcount(e->exc), 2);
    CHECK(frame_is(e->exc, 0, &m_nolines, -1));
    CHECK(frame_is(e->exc, 1, &m_mid, 20));
    e->exc = 0;
    rl_j_throw_at(e, 0, &s_early4);
    CHECK(exc_is(e, C_NPE));
    CHECK_EQ(tcount(e->exc), 1);
    CHECK(frame_is(e->exc, 0, &m_early, 20));
    e->exc = 0;
}

TEST(jobj_trace_oome_from_new_starts_at_unwind)
{
    held_n = 0;
    rl_j_config c = config(4096);
    c.walker = NULL;
    rl_j_env *e = boot_with(c);
    CHECK(e != NULL);
    while (hold(rl_j_new(e, &cls[C_NODE])))
        ;
    CHECK(exc_is(e, C_OOME));
    rl_j_ref oome = e->exc;
    CHECK_EQ(tcount(oome), 0);
    rl_j_unwind_site(e, &s_inner);
    CHECK(frame_is(oome, 0, &m_inner, 12));
    CHECK_EQ(rl_j_catch_site(e, &s_outer_handler), oome);
    CHECK(tclosed(oome));
    CHECK(rl_j_new(e, &cls[C_NODE]) == 0);
    CHECK_EQ(e->exc, oome);
    CHECK(!tclosed(oome));
    CHECK_EQ(tcount(oome), 0);
    rl_j_unwind_site(e, &s_mid);
    CHECK_EQ(tcount(oome), 1);
    CHECK(frame_is(oome, 0, &m_mid, 20));
    e->exc = 0;
    held_n = 0;
}

TEST(jobj_trace_fill_with_and_without_walker)
{
    rl_j_env *e = boot_trace(walker3);
    CHECK(e != NULL);
    rl_j_ref x = rl_j_new(e, &cls[C_RUNTIME]);
    rl_j_fill_stack_trace(e, x);
    CHECK_EQ(tcount(x), 3);
    CHECK(tclosed(x));
    CHECK(tframe(x, 0)->cls == &cls[C_BASE] && tframe(x, 0)->line == -1 && tframe(x, 0)->info == NULL);
    CHECK(strcmp(tframe(x, 2)->method, "main") == 0);
    rl_j_throw_at(e, x, &s_run3);
    rl_j_unwind_site(e, &s_mid);
    CHECK_EQ(rl_j_catch_site(e, &s_run0), x);
    CHECK_EQ(tcount(x), 3);
    CHECK(strcmp(tframe(x, 1)->method, "call") == 0);
    jobj_g.cfg.walker = NULL;
    rl_j_ref y = rl_j_new(e, &cls[C_RUNTIME]);
    rl_j_fill_stack_trace(e, y);
    CHECK(jobj_stack_trace(y) == NULL);
    rl_j_fill_stack_trace(e, x);
    CHECK(jobj_stack_trace(x) == NULL);
    rl_j_throw_at(e, y, &s_run3);
    CHECK_EQ(tcount(y), 1);
    CHECK(!tclosed(y));
    e->exc = 0;
}

TEST(jobj_trace_catch_completes_from_walker)
{
    rl_j_env *e = boot_trace(walker3);
    CHECK(e != NULL);
    rl_j_ref x = rl_j_new(e, &cls[C_RUNTIME]);
    rl_j_throw_at(e, x, &s_inner);
    rl_j_unwind_site(e, &s_outer_call);
    CHECK_EQ(rl_j_catch_site(e, &s_outer_handler), x);
    CHECK_EQ(tcount(x), 4);
    CHECK(frame_is(x, 0, &m_inner, 12));
    CHECK(frame_is(x, 1, &m_outer, 12));
    CHECK(tframe(x, 2)->cls == &cls[C_DERIVED] && strcmp(tframe(x, 2)->method, "call") == 0);
    CHECK(tframe(x, 2)->line == -1 && tframe(x, 2)->info == NULL);
    CHECK(tframe(x, 3)->cls == &cls[C_NODE] && tframe(x, 3)->file == NULL);
    CHECK(tclosed(x));
    rl_j_ref y = rl_j_new(e, &cls[C_RUNTIME]);
    e->exc = y;
    CHECK_EQ(rl_j_catch_site(e, &s_run5), y);
    CHECK_EQ(tcount(y), 3);
    CHECK(frame_is(y, 0, &m_run, 12));
}

TEST(jobj_trace_depth_bound)
{
    rl_j_env *e = boot_trace(walker3);
    CHECK(e != NULL);
    rl_j_ref x = rl_j_new(e, &cls[C_RUNTIME]);
    rl_j_throw_at(e, x, &s_inner);
    for (uint32_t i = 0; i < JOBJ_TRACE_MAX + 100; i++)
        rl_j_unwind_site(e, &s_mid);
    CHECK_EQ(e->exc, x);
    CHECK_EQ(tcount(x), JOBJ_TRACE_MAX);
    CHECK(frame_is(x, 0, &m_inner, 12));
    CHECK(frame_is(x, JOBJ_TRACE_MAX - 1, &m_mid, 20));
    CHECK_EQ(rl_j_catch_site(e, &s_run0), x);
    CHECK_EQ(tcount(x), JOBJ_TRACE_MAX);
    CHECK(tclosed(x));
    CHECK(e->exc == 0);
}

TEST(jobj_trace_freed_with_exception)
{
    held_n = 0;
    rl_j_env *e = boot_trace(NULL);
    CHECK(e != NULL);
    rl_j_ref x = rl_j_new(e, &cls[C_RUNTIME]), y = hold(rl_j_new(e, &cls[C_RUNTIME]));
    rl_j_throw_at(e, x, &s_run3);
    rl_j_catch_site(e, &s_run3);
    rl_j_throw_at(e, y, &s_run5);
    rl_j_unwind_site(e, &s_mid);
    rl_j_catch_site(e, &s_mid);
    CHECK_EQ(jobj_g.traces.count, 2);
    rl_j_gc(e);
    CHECK_EQ(jobj_g.traces.count, 1);
    CHECK(!jobj_is_object(x));
    CHECK_EQ(tcount(y), 2);
    held_n = 0;
    rl_j_gc(e);
    CHECK_EQ(jobj_g.traces.count, 0);
}

static char print_buf[8][160];
static int print_n;

static void print_line(void *user, const char *text)
{
    (void)user;
    if (print_n < 8)
        snprintf(print_buf[print_n++], sizeof print_buf[0], "%s", text);
}

TEST(jobj_trace_print_format)
{
    rl_j_env *e = boot_trace(walker3);
    CHECK(e != NULL);
    rl_j_throw_new(e, &cls[C_RUNTIME], "boom");
    rl_j_ref x = e->exc;
    rl_j_unwind_site(e, &s_plain);
    rl_j_unwind_site(e, &s_run5);
    rl_j_unwind_site(e, &s_outer_call);
    CHECK_EQ(rl_j_catch_site(e, &s_outer_handler), x);
    print_n = 0;
    jobj_print_trace(x, print_line, NULL);
    CHECK_EQ(print_n, 6);
    CHECK(strcmp(print_buf[0], "java.lang.RuntimeException: boom") == 0);
    CHECK(strcmp(print_buf[1], "\tat test.Derived.plain(Derived.java)") == 0);
    CHECK(strcmp(print_buf[2], "\tat test.Base.run(Base.java:12)") == 0);
    CHECK(strcmp(print_buf[3], "\tat test.Base.outer(Unknown Source)") == 0);
    CHECK(strcmp(print_buf[4], "\tat test.Derived.call(Derived.java)") == 0);
    CHECK(strcmp(print_buf[5], "\tat test.Node.main(Unknown Source)") == 0);
    rl_j_ref y = rl_j_new(e, &cls[C_ARITH]);
    print_n = 0;
    jobj_print_trace(y, print_line, NULL);
    CHECK_EQ(print_n, 1);
    CHECK(strcmp(print_buf[0], "java.lang.ArithmeticException") == 0);
    jobj_frame f = { &cls[C_NODE], "m", "Node.java", 7, NULL };
    char buf[64];
    jobj_frame_text(&f, buf, sizeof buf);
    CHECK(strcmp(buf, "test.Node.m(Node.java:7)") == 0);
    f.file = NULL;
    jobj_frame_text(&f, buf, sizeof buf);
    CHECK(strcmp(buf, "test.Node.m(Unknown Source)") == 0);
}

static uint32_t frame_words[64];
static const void *frame_top;

TEST(jobj_frame_range_scans_live_words)
{
    held_n = 0;
    rl_j_env *e = boot();
    CHECK(e != NULL);
    memset(frame_words, 0, sizeof frame_words);
    rl_j_ref a = node(e, 0, 0), b = node(e, 0, 0), c = node(e, 0, 0), d = node(e, 0, 0), u = node(e, 0, 0);
    frame_words[3] = a;
    frame_words[5] = c;
    frame_words[6] = d + 4;
    frame_words[10] = b;
    memcpy((uint8_t *)&frame_words[20] + 2, &u, sizeof u);
    frame_top = &frame_words[8];
    rl_j_frame_range(e, frame_words, &frame_top);
    rl_j_gc(e);
    CHECK(jobj_is_object(a));
    CHECK(jobj_is_object(c));
    CHECK(!jobj_is_object(d));
    CHECK(!jobj_is_object(b));
    frame_top = &frame_words[24];
    rl_j_gc(e);
    CHECK(!jobj_is_object(u));
    frame_top = &frame_words[4];
    rl_j_gc(e);
    CHECK(jobj_is_object(a));
    CHECK(!jobj_is_object(c));
    frame_top = &frame_words[0];
    rl_j_frame_range(e, &frame_words[2], &frame_top);
    rl_j_gc(e);
    CHECK(!jobj_is_object(a));
    rl_j_ref k = node(e, 0, 0);
    frame_words[1] = k;
    frame_top = &frame_words[2];
    rl_j_frame_range(e, frame_words, &frame_top);
    jobj_g.cfg.scanner = scanner;
    rl_j_ref h = hold(node(e, 0, 0));
    rl_j_gc(e);
    CHECK(jobj_is_object(k) && jobj_is_object(h));
    rl_j_frame_range(e, NULL, NULL);
    rl_j_gc(e);
    CHECK(!jobj_is_object(k));
    CHECK(jobj_is_object(h));
    held_n = 0;
}

static uint32_t env2_words[8];
static const void *env2_top;

TEST(jobj_frame_range_of_thread_outside_java)
{
    held_n = 0;
    rl_j_env *e = boot();
    CHECK(e != NULL);
    CHECK(add_env2());
    rl_j_ref x = node(e, 0, 0);
    env2_words[2] = x;
    env2_top = &env2_words[4];
    rl_j_frame_range(&env2, env2_words, &env2_top);
    rl_j_gc(e);
    CHECK(jobj_is_object(x));
    env2_top = &env2_words[1];
    rl_j_gc(e);
    CHECK(!jobj_is_object(x));
    jobj_env_discard(&env2);
}

static int fr_ready, fr_go;
static rl_j_ref fr_obj;

static void body_frame_range(rl_j_env *e, rl_j_ref self)
{
    (void)self;
    uint32_t words[4] = { 0 };
    const void *top = &words[3];
    rl_j_frame_range(e, words, &top);
    words[1] = node(e, 0, 0);
    fr_obj = words[1];
    st_(&fr_ready, 1);
    while (!ld(&fr_go))
        rl_j_safepoint(e);
    st_(&fr_ready, jobj_is_object(words[1]) ? 2 : 3);
    rl_j_frame_range(e, NULL, NULL);
}

TEST(jobj_frame_range_of_thread_at_safepoint)
{
    held_n = 0;
    rl_j_env *e = boot();
    CHECK(e != NULL);
    rl_j_ref t = new_thread(e, body_frame_range);
    rl_j_thread_start(e, t);
    WAIT_FOR(e, ld(&fr_ready) == 1);
    CHECK_EQ(ld(&fr_ready), 1);
    rl_j_gc(e);
    rl_j_gc(e);
    CHECK(jobj_is_object(fr_obj));
    st_(&fr_go, 1);
    rl_j_thread_join(e, t, 0);
    CHECK_EQ(ld(&fr_ready), 2);
}
