from pathlib import Path
import os
import shlex
import subprocess
import tempfile
import unittest


class MacMenuNotices(unittest.TestCase):
    def test_bundle_precedes_bare_executable_sidecar(self):
        source = (Path(__file__).resolve().parents[1] / 'window_sdl3.c').read_text()
        body = source.split('static void menu_notices(void)\n', 1)[1].split('\nstatic int sdl_init(void)', 1)[0]
        fixture = r'''
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#undef __linux__
#undef __APPLE__
#define __APPLE__ 1
#define TARGET_OS_IPHONE 0
static const char *executable;
static char seen[32];
static bool rl_exe_path(char *path, size_t n) {
    return snprintf(path, n, "%s", executable) < (int)n;
}
static bool rl_menu_load_notices(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    bool loaded = fgets(seen, sizeof seen, f) != NULL;
    fclose(f);
    return loaded;
}
static void menu_notices(void)
''' + body + r'''
int main(int argc, char **argv) {
    if (argc != 2)
        return 2;
    executable = argv[1];
    menu_notices();
    puts(seen);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='menu-notices-') as tmp:
            root = Path(tmp)
            exe = root / 'MacOS' / 'sample'
            adjacent = exe.parent / 'licenses' / 'runtime-NOTICES'
            bundle = root / 'Resources' / 'licenses' / 'runtime-NOTICES'
            for path in (adjacent, bundle):
                path.parent.mkdir(parents=True)
            adjacent.write_text('sidecar')
            c = root / 'fixture.c'
            c.write_text(fixture)
            program = root / 'fixture'
            subprocess.run(shlex.split(os.getenv('CC', 'cc')) + ['-Wall', '-Werror', str(c), '-o', str(program)],
                           check=True)
            read = lambda: subprocess.check_output([program, exe], text=True).strip()
            self.assertEqual(read(), 'sidecar')
            bundle.write_text('bundle')
            self.assertEqual(read(), 'bundle')


if __name__ == '__main__':
    unittest.main()
