//! The OpenGL-family path for the 64-bit guests (x86-64 and AArch64)
//! against a small synthetic registry: argument registers and stack
//! slots by calling convention, nothing converted, handles passed as they
//! are, buffer offsets, hand commands and the refusals.

use relift_gpu_apigen::{Config, generate_from};

const XML: &str = r#"<registry>
<types>
  <type>typedef unsigned int <name>GLenum</name>;</type>
  <type>typedef int <name>GLsizei</name>;</type>
  <type>typedef float <name>GLfloat</name>;</type>
  <type>typedef double <name>GLdouble</name>;</type>
  <type requires="khrplatform">typedef khronos_ssize_t <name>GLsizeiptr</name>;</type>
  <type>typedef void *<name>EGLDisplay</name>;</type>
</types>
<enums><enum value="0x8894" name="GL_ARRAY_BUFFER_BINDING"/></enums>
<commands>
  <command><proto>void <name>glNine</name></proto>
    <param><ptype>GLenum</ptype> <name>a</name></param><param><ptype>GLenum</ptype> <name>b</name></param><param><ptype>GLenum</ptype> <name>c</name></param>
    <param><ptype>GLenum</ptype> <name>d</name></param><param><ptype>GLenum</ptype> <name>e</name></param><param><ptype>GLenum</ptype> <name>f</name></param>
    <param><ptype>GLenum</ptype> <name>g</name></param><param><ptype>GLenum</ptype> <name>h</name></param><param>const void *<name>i</name></param></command>
  <command><proto>void <name>glMixed</name></proto><param><ptype>GLenum</ptype> <name>a</name></param><param><ptype>GLfloat</ptype> <name>x</name></param><param><ptype>GLdouble</ptype> <name>y</name></param></command>
  <command><proto>void <name>glVertexPointer</name></proto><param><ptype>GLsizei</ptype> <name>stride</name></param><param>const void *<name>pointer</name></param></command>
  <command><proto><ptype>EGLDisplay</ptype> <name>eglCurrent</name></proto><param><ptype>EGLDisplay</ptype> <name>dpy</name></param></command>
  <command><proto>void *<name>glMapBuffer</name></proto><param><ptype>GLenum</ptype> <name>target</name></param></command>
</commands>
<feature api="gl" name="GL_VERSION_1_0"><require>
  <command name="glNine"/><command name="glMixed"/><command name="glVertexPointer"/><command name="eglCurrent"/><command name="glMapBuffer"/>
</require></feature>
</registry>"#;

fn config(abi: &str) -> Config {
    let mut c = Config::default();
    c.merge(&format!(
        r#"[target]
abi = "{abi}"
api = "gl"
soname = "libGL.so.1"
proc_address = "glXGetProcAddressARB"
[registry]
file = "gl.xml"
[api]
name = "gl"
features = ["GL_VERSION_1_0"]
[thunks]
hand_commands = ["glMapBuffer"]
[thunks.offsets]
GL_ARRAY_BUFFER_BINDING = ["glVertexPointer.pointer"]
"#
    ))
    .unwrap();
    c
}

fn generated(abi: &str) -> String {
    generate_from(&[XML.to_string()], &config(abi))
        .unwrap()
        .remove(0)
        .text
}

#[test]
fn sysv_has_six_integer_registers_then_the_stack() {
    let c = generated("x86_64");
    assert!(c.contains("uint32_t a5 = (uint32_t)tg64_ai(k, 5);"));
    assert!(c.contains("uint32_t a6 = (uint32_t)tg64_as(k, 0);"));
    assert!(c.contains("uint32_t a7 = (uint32_t)tg64_as(k, 1);"));
    assert!(c.contains("uint64_t g8 = tg64_as(k, 2);"));
}

#[test]
fn aapcs64_has_eight_integer_registers() {
    let c = generated("aarch64");
    assert!(c.contains("uint32_t a7 = (uint32_t)tg64_ai(k, 7);"));
    assert!(c.contains("uint64_t g8 = tg64_as(k, 0);"));
}

#[test]
fn floats_take_vector_registers_and_pointers_are_not_converted() {
    for abi in ["x86_64", "aarch64"] {
        let c = generated(abi);
        assert!(c.contains("uint32_t b = (uint32_t)tg64_af(k, 0);"), "{abi}");
        assert!(c.contains("uint64_t b = tg64_af(k, 1);"), "{abi}");
        assert!(c.contains("const void *a1 = tg64_gl_offset(k, g1, 0x8894);"));
        assert!(c.contains("void *a0 = (void *)(uintptr_t)tg64_ai(k, 0);"));
        assert!(c.contains("tg64_set_ret(c, (uint64_t)(uintptr_t)r);"));
        assert!(c.contains("uint64_t tgh_glMapBuffer(rl_ctx *c, uint8_t *mem);"));
        assert!(c.contains("const tg64_lib tg_lib_gl = {\"libGL.so.1\", 5, tg64_gl_table, 0, NULL, 0, NULL, tg64_gl_load};"));
    }
}

#[test]
fn refusals() {
    let e = generate_from(&[XML.to_string()], &config("riscv64"));
    assert!(e.unwrap_err().0.contains("riscv64"));
    let mut c = Config::default();
    c.merge(
        "[target]\nabi = \"x86_64\"\napi = \"gl\"\nsoname = \"libGL.so.1\"\n[registry]\nfile = \"gl.xml\"\n[api]\nname = \"gl\"\nfeatures = [\"GL_VERSION_1_0\"]\n"
    )
    .unwrap();
    let e = generate_from(&[XML.to_string()], &c);
    assert!(e.unwrap_err().0.contains("glMapBuffer: pointer result"));
}

/// Every entry point of GLX 1.0 to 1.4 (the spec's list: what libGL exports) has a thunk in the x86-64 table and a
/// hand-written body, so `glXGetProcAddress` and a link against libGL resolve each to a non-NULL address.
#[test]
fn every_glx_1_4_entry_point_has_a_thunk_and_a_body() {
    const GLX_1_4: [&str; 39] = [
        "glXChooseVisual",
        "glXCreateContext",
        "glXDestroyContext",
        "glXMakeCurrent",
        "glXCopyContext",
        "glXSwapBuffers",
        "glXCreateGLXPixmap",
        "glXDestroyGLXPixmap",
        "glXQueryExtension",
        "glXQueryVersion",
        "glXIsDirect",
        "glXGetConfig",
        "glXGetCurrentContext",
        "glXGetCurrentDrawable",
        "glXWaitGL",
        "glXWaitX",
        "glXUseXFont",
        "glXQueryExtensionsString",
        "glXQueryServerString",
        "glXGetClientString",
        "glXGetCurrentDisplay",
        "glXChooseFBConfig",
        "glXGetFBConfigAttrib",
        "glXGetFBConfigs",
        "glXGetVisualFromFBConfig",
        "glXCreateWindow",
        "glXDestroyWindow",
        "glXCreatePixmap",
        "glXDestroyPixmap",
        "glXCreatePbuffer",
        "glXDestroyPbuffer",
        "glXQueryDrawable",
        "glXCreateNewContext",
        "glXMakeContextCurrent",
        "glXGetCurrentReadDrawable",
        "glXQueryContext",
        "glXSelectEvent",
        "glXGetSelectedEvent",
        "glXGetProcAddress",
    ];
    let root = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../runtime/gpuapi");
    let table = std::fs::read_to_string(root.join("gl/gen/x86_64/gl.c")).expect("gl.c");
    let hand = std::fs::read_to_string(root.join("lp64/egl_hand.c")).expect("egl_hand.c")
        + &std::fs::read_to_string(root.join("lp64/gl_hand.c")).expect("gl_hand.c");
    for name in GLX_1_4 {
        assert!(
            table.contains(&format!("\"{name}\",")),
            "{name} has no entry in the thunk table"
        );
        assert!(
            hand.contains(&format!("uint64_t tgh_{name}(")),
            "{name} has no hand-written body"
        );
    }
}
