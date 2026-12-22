import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

runtime = Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'sdl-stop'
    source = '''
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <stdlib.h>
#define SDL_Vulkan_LoadLibrary(path) true
#define SDL_Vulkan_GetInstanceExtensions(n) NULL
#define calloc(n, size) ((void)(n), (void)(size), (void *)0)
#include "host/window_sdl3.c"
int main(void)
{
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    return sdl_init();
}
'''
    flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', '--libs', 'sdl3'], text=True))
    subprocess.run([*shlex.split(os.environ.get('CC', 'clang')), '-std=gnu11', '-I.', '-Icore/include', '-Icore',
                    '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections', '-x', 'c', '-', '-x', 'none',
                    sys.argv[1], '-pthread', '-ldl', '-lm', *flags, '-o', exe], input=source, text=True, cwd=runtime, check=True)
    result = subprocess.run([exe], env=dict(os.environ, RELIFT_REPORT_DIR=tmp), timeout=10)
    assert result.returncode == 70, result
    files = list(Path(tmp).glob('relift-stop-*.txt'))
    assert len(files) == 1, files
    assert files[0].read_text().splitlines()[1:3] == ['kind: sdl', 'summary: cannot allocate the Vulkan instance extension list']
