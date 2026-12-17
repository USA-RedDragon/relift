#!/usr/bin/env python3
"""Compare real NVN replays on a headless Vulkan device, never a model of the merge."""
import os
from pathlib import Path
import subprocess
import sys

BUILD = Path(sys.argv[1]).resolve()
ENV = os.environ.copy()
ENV.pop('RELIFT_NVN_SYNC', None)
ENV.update(RELIFT_VIDEO='headless', RELIFT_AUDIO='null', RELIFT_VK_REQUIRE='1', LP_NUM_THREADS='1',
           RELIFT_WARM_THREADS='1', MESA_SHADER_CACHE_DISABLE='true', RELIFT_NVN_CHUNK_NS='0')


def run(name, *, vk=False, sync=False, **extra):
    env = dict(ENV, RELIFT_TEST_ONE=name, **extra)
    if sync:
        env['RELIFT_NVN_SYNC'] = '1'
    return subprocess.run([BUILD / ('switch_vk_tests' if vk else 'switch_tests')], env=env,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)


def regressions():
    # Keep these independent: the old merge stopped the scheduler on the first one.
    failures = []
    for case, name in [
        ('payload', 'nvn_array_multidraw_on_the_worker_matches_serial_pixels'),
        ('chunk', 'nvn_a_chunk_due_inside_a_replay_range_is_split_at_the_ranges_end'),
        ('sync', 'nvn_replay_ranges_prepared_on_a_worker_thread_make_the_calls_of_the_ranges_in_place'),
        ('bank', 'nvn_range_copies_of_a_queues_state_own_their_host_bank_buffers'),
    ]:
        result = run(name, sync=case == 'sync')
        if result.returncode:
            failures.append(case)
            print(result.stdout.decode(errors='replace'))
        print(case, result.returncode, flush=True)
    if failures:
        raise SystemExit('differential regressions: ' + ', '.join(failures))


if __name__ == '__main__':
    regressions()
