from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SCAN = Path(__file__).with_name("no_comments.py").resolve()


class CommentCheck(unittest.TestCase):
    def git(self, *args):
        return subprocess.check_output(["git", *args], cwd=self.root, text=True).strip()

    def write(self, path, text):
        target = self.root / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="utf-8")

    def scan(self, *args):
        return subprocess.run(
            [sys.executable, str(SCAN), *args],
            cwd=self.root,
            text=True,
            capture_output=True,
            check=False,
        )

    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name)
        self.git("init", "--quiet", "--template=")
        self.write(".gitattributes", "generated/** linguist-generated=true\nmanual.rs -linguist-generated\n")
        self.write("old.rs", "// Staged before the change.\nfn old() {}\n")
        self.git("add", ".")
        self.base = self.git("write-tree")

    def test_added_line_fails_but_unchanged_line_only_appears_in_inventory(self):
        self.write("old.rs", "// Staged before the change.\nfn old() {}\n// New violation.\n")
        result = self.scan("--base", self.base)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("old.rs:3:", result.stdout)
        self.assertNotIn("old.rs:1:", result.stdout)
        result = self.scan("--all")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("old.rs:1:", result.stdout)
        self.assertIn("old.rs:3:", result.stdout)

    def test_edited_existing_comment_is_allowed(self):
        self.write("old.rs", "// Revised existing comment.\nfn old() {}\n")
        result = self.scan("--base", self.base)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_comment_replacing_code_is_reported(self):
        self.write("old.rs", "// Staged before the change.\n// New violation.\n")
        result = self.scan("--base", self.base)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("old.rs:2:", result.stdout)

    def test_extra_comment_cannot_use_removed_comment_twice(self):
        self.write("old.rs", "// Revised comment.\n// New violation.\n")
        result = self.scan("--base", self.base)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("old.rs:2:", result.stdout)

    def test_separate_hunk_comment_is_not_paired(self):
        self.write("old.rs", "// Revised comment.\nfn old() {}\n// New violation.\n")
        result = self.scan("--base", self.base)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertNotIn("old.rs:1:", result.stdout)
        self.assertIn("old.rs:3:", result.stdout)

    def test_doc_comments_strings_and_generated_source_pass(self):
        self.write("generated/nested/code.rs", "// Generated metadata.\n")
        self.write("examples.rs", '//! Module docs.\n/// API docs.\nfn api() {}\nlet _ = r#"\n// Literal.\n"#;\n')
        self.write("examples.c", 'int x; /** API docs. */\nchar *s = "// Literal.";\n')
        self.write("examples.py", '#!/usr/bin/env python3\ntext = """\n# Literal.\n"""\n')
        self.git("add", ".")
        result = self.scan("--base", self.base)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_heredoc_shebang_is_not_a_comment(self):
        self.write("fixture.sh", "cat > tool <<'EOF'\n  #!/usr/bin/env bash\nEOF\n")
        self.git("add", ".")
        result = self.scan("--base", self.base)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_shell_ordinary_comment_is_reported(self):
        self.write("fixture.sh", "#!/usr/bin/env bash\n  # ordinary text\n")
        self.git("add", ".")
        result = self.scan("--base", self.base)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("fixture.sh:2:", result.stdout)

    def test_legacy_python_raw_strings_pass(self):
        self.write("legacy.py", 'text = ur"""\n# Literal.\n"""\n')
        self.git("add", ".")
        result = self.scan("--base", self.base)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_numeric_separator_does_not_swallow_a_cpp_comment(self):
        self.write("number.cpp", "int value = 1'000; // Added violation.\n")
        self.git("add", ".")
        result = self.scan("--base", self.base)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("number.cpp:1:", result.stdout)

    def test_inline_and_block_additions_are_reported(self):
        self.write("manual.rs", "fn main() {} // Inline.\n/* block\n middle\n */\n")
        self.write("example.py", "print('hi') # Inline.\n")
        self.git("add", ".")
        result = self.scan("--base", self.base)
        self.assertEqual(result.returncode, 1, result.stderr)
        for line in ("manual.rs:1:", "manual.rs:2:", "manual.rs:3:", "example.py:1:"):
            self.assertIn(line, result.stdout)

    def test_identical_rename_does_not_flag_old_comment(self):
        self.git("mv", "old.rs", "renamed.rs")
        result = self.scan("--base", self.base)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_new_text_inside_existing_block_is_reported(self):
        self.write("old.rs", "/* Existing block.\n */\nfn old() {}\n")
        self.git("add", "old.rs")
        self.base = self.git("write-tree")
        self.write("old.rs", "/* Existing block.\n New violation.\n */\nfn old() {}\n")
        result = self.scan("--base", self.base)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("old.rs:2:", result.stdout)

    def test_vendored_sources_are_skipped_without_hiding_first_party_comments(self):
        self.write(".gitattributes", "vendor/** linguist-vendored\nruntime/third_party/** linguist-vendored\n")
        self.write("vendor/example/lib.c", "/* Upstream notice. */\n")
        self.write("runtime/third_party/example/lib.c", "/* Upstream notice. */\n")
        self.write("runtime/local.c", "/* First-party comment. */\n")
        self.git("add", ".")
        result = self.scan("--base", self.base)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertNotIn("vendor/example/lib.c:", result.stdout)
        self.assertNotIn("runtime/third_party/example/lib.c:", result.stdout)
        self.assertIn("runtime/local.c:1:", result.stdout)

    def test_generated_attribute_overrides_are_honored(self):
        self.write("generated/.gitattributes", "manual.rs -linguist-generated\n")
        self.write("generated/manual.rs", "//// Not a doc comment.\n")
        self.git("add", ".")
        result = self.scan("--base", self.base)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("generated/manual.rs:1:", result.stdout)


if __name__ == "__main__":
    unittest.main()
