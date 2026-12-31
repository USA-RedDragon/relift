"""Linux: python3 tests/android/integration.py [address|undefined|thread].
Compile the actual presenter in one TU. Interpose only unrelated services,
WSI setup, command recording and platform calls; keep the worker, draw,
receipt registry, teardown and close code intact. No generated source on disk.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

here = Path(__file__).resolve().parent
os.chdir(here.parents[1])
source = Path('present.c').read_text()
start = source.index('#include <android/')
end = source.index('#include <vulkan/', start)
source = source[:start] + '#include "tests/android/platform.h"\n' + source[end:]
start = source.index('static void slot_free(')
source = source[:start] + '#include "tests/android/slots.c"\n' + source[start:]
start = source.index('static bool start_objects(')
source = source[:start] + '#undef rl_setting_enum\n' + source[start:]
start = source.index('static bool draw(')
source = source[:start] + """
#define record(...) true
#define rl_afme_gl_close(...) ((void)0)
#define rl_afme_gl_open() NULL
#define rl_afme_gl_predict(...) false
#define rl_afme_handoff(...) false
#define ov_ready(...) true
#define make_swapchain(...) false
#define make_surface(...) false
#define trace_on(...) false
#define trace_queue(...) ((void)0)
#define pc_capture(...) abort()
#define pc_read(...) ((void)0)
#define rl_setting_bool(...) true
#define rl_setting_source_of(...) RL_SOURCE_DEFAULT
#define pace_pair(...) 0
#define rl_setting_enum(...) 0
#define rl_setting_str(...) ""
#define rl_flashwatch_open(...) ((void)0)
#define rl_flashwatch_close(...) ((void)0)
#define rl_flashwatch_push(...) abort()
#define rl_flashwatch_on(...) false
#define rl_lowlat_active() 0
#define rl_lowlat_wants_present_id() false
#define rl_lowlat_present_begin(...) ((void)0)
#define rl_lowlat_present_end(...) ((void)0)
#define rl_vkdev_queue_lock() ((void)0)
#define rl_vkdev_queue_unlock() ((void)0)
#define rl_vkdev_buf_free(...) ((void)0)
#define rl_vkdev_buf_invalidate(...) abort()
#define rl_post_gpu_free(...) ((void)0)
#define rl_thread_name(...) ((void)0)
#define keep_capture(...) abort()
""" + source[start:] + '\n#include "tests/android/integration.c"\n'
sdl = Path('../host/window_sdl3.c').read_text()
start = sdl.index('    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND ||', sdl.index('static void handle(const SDL_Event *e)\n{'))
source += 'static void lifecycle(const SDL_Event *e) {\n' + sdl[start:sdl.index('#endif', start)] + '}\n'
with tempfile.TemporaryDirectory(dir=Path.cwd()) as tmp:
    (Path(tmp) / 'android').mkdir()
    (Path(tmp) / 'android/hardware_buffer.h').write_text('typedef struct AHardwareBuffer AHardwareBuffer;\n')
    exe = Path(tmp) / 'presenter'
    flags = ['-fsanitize=' + sys.argv[1], '-fno-sanitize-recover=all'] if len(sys.argv)>1 else []
    subprocess.run([os.getenv('CC', 'clang'), '-std=gnu11', '-g', '-O1', '-fno-omit-frame-pointer',
                    '-ffunction-sections', '-Wl,--gc-sections', '-Wl,--export-dynamic-symbol=ASurfaceTransaction_setBufferTransform', '-I.', '-Iinclude', '-I' + tmp, '-pthread', *flags,
                    'framegen.c', 'post_caps.c', 'vkacct.c', '-D_GNU_SOURCE', '-D__ANDROID__', '-x', 'c', '-', '-lm', '-o', exe],
                   input=source, text=True, check=True, env=dict(os.environ, TMPDIR=tmp))
    for case in ('busy', 'ready', 'wsi', 'foreign', 'close', 'missing', 'fence', 'reuse', 'gpu', 'pause', 'generation', 'removed', 'surface'):
        if os.getenv('CASE') and os.environ['CASE'] != case:
            continue
        print(case, flush=True)
        subprocess.run([exe, case], check=True, timeout=5)

    subprocess.run([os.getenv('CC', 'clang'), '-std=gnu11', '-O1', '-ffunction-sections', '-Wl,--gc-sections',
                    '-I.', '-Iinclude', '-pthread', *flags, '-D_GNU_SOURCE', 'tests/android/own_fence.c', 'framegen.c', 'post_caps.c', 'vkacct.c', '-lm', '-o', exe],
                   check=True, env=dict(os.environ, TMPDIR=tmp))
    for case in ('normal', 'early', 'late', 'pump', 'reverse', 'stall', 'unsignaled', 'bound', 'x-expire',
                 'k-skip', 'g-generation', 'a-background', 'destroy', 'quit', 'f-surface', 'timeout', 'w-recover', 'concurrent'):
        if os.getenv('CASE') and os.environ['CASE'] != case:
            continue
        print(case, flush=True)
        subprocess.run([exe, case], check=True, timeout=5)
