"""Check the actual integer overlay shader's pixel mapping without a GPU.

HDR and screen effects stay off here; their helpers abort when reached.

The landscape copy is the screenshot source. A portrait target occupies the
second half of the same storage buffer; writing it must not race an input read.
"""
import os
from pathlib import Path
import subprocess
import tempfile

core = Path(__file__).resolve().parents[2]
shader = (core / 'shaders/overlay.comp').read_text().split('void main()')[1]
source = '''
#include <algorithm>
#include <cassert>
#include <cstdlib>
using uint = unsigned int;
using std::min;
struct { uint width,height,view_w,view_h,over_w,over_h,turn,swap_rb; float peak,paper;
         uint fx_x,fx_y,fx_w,fx_h; float fx_strength; } pc;
struct vec3 { float r,g,b; explicit vec3(float v) : r(v), g(v), b(v) {} };
struct vec4 { vec3 rgb; float a; };
[[noreturn]] void outside() { std::abort(); }
vec3 operator/(vec3, float) { outside(); }
vec3 operator*(float, vec3) { outside(); }
vec3 min(vec3, vec3) { outside(); }
vec3 mix(vec3, vec3, float) { outside(); }
vec4 mix(vec4, vec4, float) { outside(); }
vec4 unpackUnorm4x8(uint) { outside(); }
uint packUnorm4x8(vec4) { outside(); }
vec3 linear709(vec3) { outside(); }
vec3 expand(vec3) { outside(); }
uint hdr10(vec3) { outside(); }
struct { uint x,y; } gl_GlobalInvocationID;
uint frame[12], overlay[6];
void invocation()''' + shader + '''
int main() {
    for (uint output : {0u, 1u, 3u}) {
        for (uint capture : {0u, 1u}) {
            pc = {3,2,3,2,3,2,0,(output << 1) | (capture << 3)};
            for (uint i = 0; i < 6; ++i) {
                frame[i] = i+1;
                frame[i+6] = 0;
                overlay[i] = i == 2 ? 0xff00000au : 0;
            }
            for (uint i : {3u,4u,5u,0u,1u,2u}) {
                gl_GlobalInvocationID = {i%3, i/3};
                invocation();
            }
            uint right[] = {4,1,5,2,6,10};
            uint left[] = {10,6,2,5,1,4};
            for (uint i = 0; i < 6; ++i) {
                uint input = i == 2 ? 10 : i+1;
                if (output) assert(frame[6+i] == (0xff000000u | (output == 1 ? right[i] : left[i])));
                assert(frame[i] == ((!output || capture) ? (0xff000000u | input) : i+1));
            }
        }
    }
}
'''
with tempfile.TemporaryDirectory(dir=core) as directory:
    exe = Path(directory) / 'mapping'
    subprocess.run([os.getenv('CXX', 'c++'), '-std=c++17', '-x', 'c++', '-', '-o', exe],
                   input=source, text=True, check=True, env=dict(os.environ, TMPDIR=directory))
    subprocess.run([exe], check=True)
