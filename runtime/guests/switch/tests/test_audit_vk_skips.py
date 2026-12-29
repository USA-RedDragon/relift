#!/usr/bin/env python3
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

from audit_vk_skips import audit


class SkipAudit(unittest.TestCase):
    def assert_finding(self, source, message):
        findings = list(audit(source))
        self.assertTrue(any(message in text for _, text in findings), findings)

    def audit_files(self, files, *entries):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name, source in files.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(source)
            result = subprocess.run([sys.executable, str(Path(__file__).with_name('audit_vk_skips.py')),
                                     *entries], cwd=root, capture_output=True, check=False, text=True)
        self.assertEqual(result.returncode, bool(result.stderr), result.stderr)
        return result.stderr

    def test_included_test_body_and_source_location(self):
        files = {'test_main.c': '#include "outer.h"\n',
                 'outer.h': '#pragma once\n#include "cases/random.inc"\n',
                 'cases/random.inc': 'TEST(t) {\n if (!getenv("OUT")) return;\n puts("case"); CHECK(run());\n}\n'}
        findings = self.audit_files(files, 'test_main.c')
        self.assertRegex(findings, r'cases/random\.inc:2: early return')
        self.assertRegex(findings, r'cases/random\.inc:3: direct console output')
        files['cases/random.inc'] = ('TEST(t) { if (!T_PREREQUISITE("OUT", getenv("OUT") != NULL)) return;'
                                     ' t_note("case"); CHECK(run()); }')
        self.assertEqual(self.audit_files(files, 'test_main.c'), '')

    def test_ci_prerequisite_records_the_missing_host_fixture(self):
        files = {'test_zone.c': '#include "runner.h"\nTEST(zone) {'
                 ' if (!T_CI_PREREQUISITE("zoneinfo", zoneinfo_present)) return; CHECK(run()); }'}
        self.assertEqual(self.audit_files(files, 'test_zone.c'), '')

    def test_shared_header_macro_is_expanded_at_call_site(self):
        files = {'test_external.c': '#include "shared.h"\nTEST(t) { REQUIRE(setup()); CHECK(run()); }',
                 'shared.h': '#include "require.h"\n#define REQUIRE REQUIRE_IMPL\n',
                 'require.h': '#define REQUIRE_IMPL(x) do { if (!(x)) return; } while (0)\n'}
        findings = self.audit_files(files, 'test_external.c')
        self.assertRegex(findings, r'test_external\.c:2: early return')
        files['require.h'] = files['require.h'].replace('!(x)', '!T_CHECK_SETUP(x)')
        self.assertEqual(self.audit_files(files, 'test_external.c'), '')

    def test_cross_file_helper_and_local_symbol_scope(self):
        files = {'test_external.c': '''#include "shared.h"
            static void inner(void) { t_note("not the other file's local helper"); }
            TEST(t) { inner(); external(); CHECK(run()); }''',
                 'shared.h': 'void external(void);\n',
                 'external.c': '''#include <stdio.h>
static void inner(void) { if (!setup()) { puts("not tested"); return; } }
void external(void) { inner(); }
'''}
        findings = self.audit_files(files, 'test_external.c', 'external.c')
        self.assertRegex(findings, r'external\.c:2: early return')
        self.assertRegex(findings, r'external\.c:2: direct console output')
        files['external.c'] = files['external.c'].replace('!setup()', '!T_CHECK_SETUP(setup())').replace('puts(', 't_note(')
        self.assertEqual(self.audit_files(files, 'test_external.c', 'external.c'), '')

    def test_unknown_external_result_does_not_get_a_named_skip(self):
        skip = 'if (!T_NEED_FEATURE("optional", feature())) return; CHECK(run());'
        self.assert_finding(f'extern int prepare(void); TEST(t) {{ prepare(); {skip} }}', 'unchecked')
        self.assert_finding(f'TEST(t) {{ prepare(); {skip} }}', 'unchecked')
        self.assertFalse(list(audit(f'extern int prepare(void); TEST(t) {{ CHECK_EQ(prepare(), 0); {skip} }}')))
        self.assertFalse(list(audit(f'extern void prepare(void); TEST(t) {{ prepare(); {skip} }}')))

    def test_break_cannot_bypass_the_work(self):
        for prior in ('', 'CHECK(first());'):
            for control in ('for (;;) { if (!setup()) break; CHECK(run()); break; }',
                            'switch (setup()) { case 0: break; default: CHECK(run()); }',
                            'switch (setup()) { case 0: return; default: CHECK(run()); }'):
                with self.subTest(prior=prior, control=control):
                    self.assertTrue(list(audit(f'TEST(t) {{ {prior} {control} }}')))
        self.assertFalse(list(audit('TEST(t) { CHECK(first()); for (;;) {'
                                    ' if (!T_CHECK_SETUP(setup())) break; CHECK(run()); break; } }')))
        self.assertFalse(list(audit('TEST(t) { for (;;) { CHECK(run()); break; } }')))
        self.assertFalse(list(audit('TEST(t) { bool ok = setup(); CHECK(first()); for (;;) {'
                                    ' if (!ok) break; CHECK(run()); break; } CHECK(ok); }')))

    def test_goto_cleanup_cannot_bypass_check(self):
        self.assert_finding('TEST(t) { if (!setup()) goto out; CHECK(run()); out: cleanup(); }',
                            'fallthrough')
        self.assertFalse(list(audit('TEST(t) { if (!T_CHECK_SETUP(setup())) goto out;'
                                    ' CHECK(run()); out: cleanup(); }')))

    def test_local_macro_return_is_checked(self):
        self.assert_finding('''#define REQUIRE(x) do { if (!(x)) return; } while (0)
            TEST(t) { REQUIRE(setup()); CHECK(run()); }''', 'early return')
        self.assertFalse(list(audit('''#define REQUIRE(x) do { if (!T_CHECK_SETUP(x)) return; } while (0)
            TEST(t) { REQUIRE(setup()); CHECK(run()); }''')))

    def test_reachable_helpers_are_checked(self):
        source = '''static void helper(void) { if (!prepare()) { puts("not tested"); return; } }
            static void wrapper(void) { helper(); }
            TEST(t) { wrapper(); CHECK(run()); }'''
        self.assert_finding(source, 'direct console output')
        self.assert_finding(source, 'early return')
        self.assert_finding(source.replace('puts("not tested"); ', ''), 'early return')
        self.assertFalse(list(audit('''static void helper(void) { if (!T_CHECK_SETUP(prepare())) return; }
            TEST(t) { helper(); CHECK(run()); }''')))

    def test_skip_arguments_must_classify_the_right_kind_of_result(self):
        for guard in ('T_NEED_VK(device_ready() && feature())',
                      'T_NEED_NVN(&p && feature())',
                      'T_NEED_FEATURE("optional", setup())',
                      'T_NEED_FEATURE("optional", prepared)'):
            with self.subTest(guard=guard):
                self.assert_finding(f'TEST(t) {{ bool prepared = prepare(); if (!{guard}) return; CHECK(run()); }}',
                                    'probe')
        for helper, guard in (
                ('static bool feature(void) { return prepare(); }', 'T_NEED_FEATURE("optional", feature())'),
                ('static int device_ready(void) { return setup() && feature(); }', 'T_NEED_VK(device_ready())')):
            with self.subTest(helper=helper):
                self.assert_finding(f'{helper} TEST(t) {{ if (!{guard}) return; CHECK(run()); }}', 'probe')
        self.assertFalse(list(audit('TEST(t) { if (!T_NEED_VK(device_ready())) return;'
                                    ' if (!T_NEED_FEATURE("optional", feature())) return; CHECK(run()); }')))

    def test_positive_guard_classifies_else_path(self):
        self.assertFalse(list(audit('TEST(t) { if (T_NEED_FEATURE("optional", feature()))'
                                    ' { CHECK(run()); } else { cleanup(); return; } }')))

    def test_successful_child_does_not_classify_later_setup_failure(self):
        self.assert_finding('TEST(t) { T_CHECK_CHILD(status, "nested"); if (!setup()) return; CHECK(run()); }',
                            'early return')
        self.assertFalse(list(audit('TEST(t) { T_CHECK_CHILD(status, "nested"); }')))

    def test_unchecked_setup_can_bypass_work_after_an_assertion(self):
        self.assert_finding('TEST(t) { CHECK(first()); if (!setup()) goto out;'
                            ' CHECK(run()); out: cleanup(); }', 'fallthrough')
        self.assert_finding('''static void helper(void) { bool ok = prepare(); if (!ok) return; }
            TEST(t) { helper(); CHECK(run()); }''', 'early return')
        self.assertFalse(list(audit('TEST(t) { T_CHECK_CHILD(status, "nested"); return; }')))

    def test_helper_cannot_launder_console_stream(self):
        self.assert_finding('''static void report(FILE *out) { fprintf(out, "status"); }
            TEST(t) { report(stderr); CHECK(run()); }''', 'direct console output')
        self.assertFalse(list(audit('''static void report(FILE *out) { fprintf(out, "fixture contents"); }
            TEST(t) { report(file); CHECK(run()); }''')))

    def test_successful_process_exit_is_not_a_runner_outcome(self):
        self.assert_finding('TEST(t) { exit(0); }', 'process exit')
        self.assertFalse(list(audit('TEST(t) { if (fork() == 0) _exit(0); CHECK(wait_ok()); }')))

    def test_platform_width_guard_is_analyzed(self):
        source = '''#if UINTPTR_MAX == UINT64_MAX
            TEST(t) { CHECK(run()); }
            #else
            TEST(t) { return; }
            #endif'''
        try:
            findings = list(audit(source))
        except ValueError as exc:
            self.fail(str(exc))
        self.assertFalse(findings)

    def test_skip_text_is_not_a_runner_result(self):
        self.assertTrue(list(audit('TEST(t) { fprintf(stderr, "capability "\n"skipped\\n"); return; }')))
        self.assertFalse(list(audit('TEST(t) { /* printf("skipped"); */ t_skip("RELIFT_XLATE_KAT is unset"); }')))

    def test_original_and_reworded_early_returns(self):

        cases = {
            'test_nvn_astc_gpu.c:378': '''CHECK(v != NULL);
                if (!v) return;
                if (!v->decoded) {
                    printf("the host samples ASTC itself: nothing is decoded, skipped\\n");
                    CHECK(nvn_vk_flush(&k.r));
                    return;
                }''',
            'test_nvn_astc_gpu.c:560': '''CHECK(v != NULL);
                if (!v) return;
                if (!v->decoded) {
                    printf("the host samples ASTC itself: nothing is decoded, skipped\\n");
                    return;
                }''',
            'test_nvn_astc_gpu.c:641': '''CHECK(va != NULL);
                if (!va || !va->decoded) {
                    printf("the host samples ASTC itself: nothing is decoded, skipped\\n");
                    return;
                }''',
            'test_nvn_texset.c:1388': '''CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 1, hs, k2, d2, s2), RL_OK);
                if (nvn_texset_bind_set_hits == hits0) {
                    printf("skipped: the memo is off\\n");
                    return;
                }''',
        }
        for location, body in cases.items():
            for word in ('skipped', 'omitted'):
                with self.subTest(location=location, word=word):
                    findings = list(audit('TEST(t) { ' + body.replace('skipped', word) + ' }'))
                    self.assertTrue(any('output' in message for _, message in findings), findings)
                    self.assertTrue(any('early return' in message for _, message in findings), findings)

    def test_runner_guard_must_be_the_entire_condition(self):
        for condition in ('!T_NEED_NVN(&p) || !p.timelines',
                          '!p.timelines || !T_NEED_NVN(&p)',
                          'T_NEED_NVN(&p)',
                          '!setup_result',
                          '!T_NEED_NVN(&p) && !p.timelines'):
            with self.subTest(condition=condition):
                self.assertTrue(list(audit(f'TEST(t) {{ if ({condition}) return; }}')))
        self.assertFalse(list(audit('TEST(t) { if (!(T_NEED_NVN(&p))) return; CHECK(run()); }')))
        self.assert_finding('TEST(t) { if (!T_NEED_NVN(&p)) return; }', 'fallthrough')

    def test_check_or_skip_must_cover_the_return(self):
        for body in ('if (ready) { CHECK(true); } return;',
                     'if (ready) t_skip("RELIFT_XLATE_KAT is unset"); else return;',
                     'if (!setup()) { CHECK(cleanup()); return; }',
                     'if (!setup()) { return; CHECK(false); }'):
            with self.subTest(body=body):
                self.assertTrue(list(audit(f'TEST(t) {{ {body} }}')))
        for body in ('if (!setup()) { CHECK(false); return; }',
                     'CHECK(p != NULL); if (!p) return;',
                     'if (disabled) { t_skip("RELIFT_XLATE_KAT is unset"); return; }',
                     'if (!T_CHECK_SETUP(setup())) { cleanup(); return; }'):
            with self.subTest(body=body):
                self.assertFalse(list(audit(f'TEST(t) {{ {body} CHECK(run()); }}')))

    def test_output_is_scoped_to_tests_and_streams(self):
        for call in ('printf(message)', 'fprintf(stderr, message)', 'puts(message)',
                     'fputs(message, stdout)', 'fputc(c, stderr)', 'rl_log(level, tag, message)',
                     'write(STDOUT_FILENO, data, size)', 'dprintf(2, message)',
                     'fwrite(data, 1, size, stdout)'):
            with self.subTest(call=call):
                self.assertTrue(list(audit(f'TEST(t) {{ {call}; }}')))
        self.assertFalse(list(audit(r'''void helper(void) { fprintf(stderr, "not a test"); return; }
            TEST(t) { fprintf(file, "%p", stderr); t_note("runner diagnostic");
                      char *s = "puts(\"skipped\"); return;"; CHECK(run()); }''')))

    def test_setup_alias_does_not_count_cleanup_as_validation(self):
        self.assertTrue(list(audit('TEST(t) { bool up = rig_up(&r); if (!up) { CHECK(close()); return; } }')))
        self.assertFalse(list(audit('TEST(t) { bool up = T_FIXTURE(rig_up(&r)); if (!up) return; CHECK(run()); }')))

    def test_a_submission_result_is_not_a_device_probe(self):
        self.assertTrue(list(audit('TEST(t) { uint64_t seq = nvn_vk_test_submit_batch(); if (!T_NEED_VK(seq)) return; }')))
        self.assertFalse(list(audit('TEST(t) { if (!T_NEED_VK(host_device_ready())) return; CHECK(nvn_vk_test_submit_batch()); }')))

    def test_check_enumeration_before_testing_presence(self):
        self.assertTrue(list(audit('bool offered() { if (VKR(G("vkEnumerateInstanceExtensionProperties")) != VK_SUCCESS) return false; }')))
        self.assertFalse(list(audit('TEST(t) { CHECK_EQ(vi_surface_offered(&got), VK_SUCCESS); if (!T_NEED_FEATURE("surface", got)) return; }')))

    def test_mandatory_features_may_stop_the_whole_test_from_a_loop(self):
        for body in (
                'if (!T_NEED_FEATURE("required for whole test", features[i])) return;',
                'bool ready = T_NEED_FEATURE("required for whole test", features[i]);'
                ' if (!ready) { cleanup(); return; }'):
            with self.subTest(body=body):
                self.assertFalse(list(audit(f'TEST(t) {{ for (int i=0;i<2;i++) {{ {body} }} CHECK(run()); }}')))

    def test_loop_feature_skip_must_not_resume_candidate_work(self):
        guard = '!T_NEED_FEATURE("candidate capability", features[i])'
        for advance in ('continue;', 'break;', 'cleanup();'):
            with self.subTest(advance=advance):
                self.assert_finding(f'TEST(t) {{ CHECK(first()); for (int i=0;i<2;i++) {{'
                                    f' if ({guard}) {{ {advance} }} else CHECK(run()); }} CHECK(last()); }}',
                                    'adapter or variant candidates')
        self.assert_finding('''static bool offered(int i) { return T_NEED_FEATURE("candidate", features[i]); }
            TEST(t) { for (int i=0;i<2;i++) { if (!offered(i)) continue; CHECK(run()); } CHECK(last()); }''',
                            'adapter or variant candidates')

    def test_a_single_adapter_does_not_decide_the_whole_test(self):
        self.assertTrue(list(audit('TEST(t) { for (;;) { if (!matches()) { t_skip("mode"); continue; } ran++; } }')))
        self.assertFalse(list(audit('TEST(t) { for (;;) { if (!matches()) continue; ran++; } (void)T_NEED_FEATURE("mode", ran); }')))


if __name__ == '__main__':
    unittest.main()
