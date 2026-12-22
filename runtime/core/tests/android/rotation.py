"""Check the actual integer overlay shader's pixel mapping without a GPU.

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
using uint = unsigned int;
using std::min;
struct { uint width,height,view_w,view_h,over_w,over_h,turn,swap_rb; } pc;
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
