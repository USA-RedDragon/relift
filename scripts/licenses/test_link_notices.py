#!/usr/bin/env python3
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import zipfile

import link_notices as ln


@unittest.skipUnless(all(shutil.which(c) for c in ('cc', 'llvm-ar', 'llvm-readobj')), 'needs local C/link tools')
class LinkNotices(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.root.joinpath('runtime/third_party/example').mkdir(parents=True)
        self.src = self.root / 'runtime/third_party/example/example.c'
        self.src.write_text('int symbol(void) { return 0; }\n')
        self.obj = self.root / 'example.o'
        self.lib = self.root / 'libexample.a'
        self.call('cc', '-fPIC', '-c', self.src, '-o', self.obj)
        self.call('llvm-ar', 'rcs', self.lib, self.obj)
        self.dso = self.root / 'libexample.so'
        self.call('cc', '-shared', '-Wl,-soname,libexample.so', '-o', self.dso, self.obj)
        self.apk = self.root / 'demo.apk'
        with zipfile.ZipFile(self.apk, 'w') as apk:
            apk.write(self.dso, 'lib/x86_64/libexample.so')
        self.db = self.root / 'compile_commands.json'
        self.db.write_text(json.dumps([{'directory': str(self.root), 'file': str(self.src),
                                       'output': str(self.obj), 'arguments': ['cc']}]))

    def call(self, *args):
        subprocess.run(args, check=True, cwd=self.root)

    def inspect(self, rules, database=True):
        return ln.audit(self.root, [self.db] if database else [], [self.lib], [], [self.apk], [],
                        rules, {'example'})

    def test_real_archive_and_apk_dso_require_notice(self):
        result = self.inspect({'sources': {'runtime/third_party/example/': 'example'},
                               'bundled': {'libexample.so': 'example'}, 'system': ['libc.so.6']})
        self.assertEqual(result['unknown'], [])
        self.assertTrue(any(row['object'] == 'example.o' and row['notice'] == 'example'
                            for row in result['archive_members']))
        self.assertTrue(any(row['path'] == 'lib/x86_64/libexample.so' and row['notice'] == 'example'
                            for row in result['bundled_libraries']))

    def test_lld_map_reports_only_retained_members(self):
        if shutil.which('ld.lld') is None:
            self.skipTest('needs LLD')
        link_map = self.root / 'runtime.map'
        self.call('ld.lld', '-e', 'symbol', '-u', 'symbol', f'-Map={link_map}', self.lib,
                  '-o', self.root / 'fixture-bin')
        result = ln.audit(self.root, [self.db], [], [], [], [link_map],
                          {'sources': {'runtime/third_party/example/': 'example'}}, {'example'})
        linked = result['linked_archive_members']
        self.assertTrue(any(row['object'] == 'example.o' and row['notice'] == 'example' for row in linked))
        self.assertEqual(result['unknown'], [])

    def test_lld_map_checks_direct_objects_separately_from_archive_members(self):
        if shutil.which('ld.lld') is None:
            self.skipTest('needs LLD')
        direct = self.root / 'entry.c'
        direct.write_text('int symbol(void); int entry(void) { return symbol(); }\n')
        obj = self.root / 'entry.o'
        self.call('cc', '-c', direct, '-o', obj)
        map_path = self.root / 'linked.map'
        self.call('ld.lld', '-e', 'entry', f'-Map={map_path}', obj, self.lib, '-o', self.root/'linked')
        rules = {'sources': {'runtime/third_party/example/': 'example'}}
        result = ln.audit(self.root, [(self.lib.name, self.db)], [], [], [], [map_path], rules, {'example'})
        self.assertEqual([row['object'] for row in result['linked_objects']], [str(obj)])
        self.assertEqual(result['unknown_by_artifact'], {str(map_path): 1})

    def test_scoped_compdb_does_not_attribute_a_same_named_foreign_member(self):
        foreign = self.root / 'libforeign.a'
        self.call('llvm-ar', 'rcs', foreign, self.obj)
        report = ln.audit(self.root, [(self.lib.name, self.db)], [self.lib, foreign], [], [], [],
                          {'sources': {'runtime/third_party/example/': 'example'}}, {'example'})
        self.assertEqual(report['unknown_by_artifact'], {str(foreign): 1})
        self.assertTrue(report['unknown'][0].endswith('libforeign.a(example.o): unattributed'))

    @unittest.skipUnless(shutil.which('clang'), 'needs Clang compile database fragments')
    def test_real_clang_compdb_fragment_keeps_the_source_and_output(self):
        fragment = self.root / 'example.json'
        self.call('clang', '-MJ', fragment, '-c', self.src, '-o', self.obj)
        tool = Path(__file__).with_name('clang-compdb.py')
        subprocess.run(['python3', '-B', tool, self.db, fragment], check=True)
        by_object, _ = ln.compilation_sources(self.root, [self.db])
        self.assertEqual(by_object['example.o'], {'runtime/third_party/example/example.c'})

    @unittest.skipUnless(shutil.which('clang'), 'needs Clang')
    def test_driver_compile_receipt_keeps_final_assembly_object_not_temporary_input(self):
        source = self.root / 'startup.S'
        source.write_text('.text\n.globl startup\nstartup:\n')
        obj = self.root / 'startup.o'
        command = ['clang', '-c', str(source), '-o', str(obj)]
        self.call(*command)
        fragment = self.root / 'startup.json'
        tool = Path(__file__).with_name('clang-compdb.py')
        subprocess.run(['python3', '-B', tool, '--driver-record', fragment, self.root,
                        source, obj, *command], check=True)
        subprocess.run(['python3', '-B', tool, self.db, fragment], check=True)
        by_object, _ = ln.compilation_sources(self.root, [self.db])
        self.assertEqual(by_object['startup.o'], {'startup.S'})

    @unittest.skipUnless(all(shutil.which(c) for c in ('mksquashfs', 'unsquashfs')), 'needs SquashFS tools')
    def test_extracts_type2_appimage_without_executing_its_stub(self):
        import importlib.util
        spec = importlib.util.spec_from_file_location('audit-release', Path(__file__).with_name('audit-release.py'))
        release = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(release)
        appdir = self.root / 'fixture-appdir'
        files = appdir / 'usr/share/licenses/fixture'
        files.mkdir(parents=True)
        expected = b'fixture licenses\n'
        (files / 'runtime-NOTICES').write_bytes(expected)
        squashfs = self.root / 'payload.squashfs'
        self.call('mksquashfs', appdir, squashfs, '-noappend', '-no-progress', '-processors', '1')
        runtime = self.dso.read_bytes()
        image = self.root / 'fixture.AppImage'
        image.write_bytes(runtime[:8] + b'AI\x02' + runtime[11:] + squashfs.read_bytes())
        with release.appimage_dir(image) as unpacked:
            release.verify_staging('appimage', unpacked, expected)
            with self.assertRaisesRegex(ValueError, 'byte-exact'):
                release.verify_staging('appimage', unpacked, b'modified')

    @unittest.skipUnless(shutil.which('ninja'), 'needs the real Ninja archive query')
    def test_archive_provenance_requires_the_recipe_member_order(self):
        other = self.root / 'another.o'
        self.call('cc', '-c', self.src, '-o', other)
        pair = self.root / 'libpair.a'
        self.call('llvm-ar', 'rcs', pair, self.obj, other)
        rows = json.loads(self.db.read_text())
        rows.append({**rows[0], 'output': str(other)})
        self.db.write_text(json.dumps(rows))
        plan = self.root / 'build.ninja'
        plan.write_text('rule archive\n  command = llvm-ar rcs $out $in\n'
                        'build libpair.a: archive example.o another.o\n')
        import hashlib
        import tarfile
        source_archive = self.root / 'source.tar.gz'
        with tarfile.open(source_archive, 'w:gz') as bundle:
            bundle.add(self.src, arcname=f'fixture/{self.src.relative_to(self.root)}')
        source_sha = hashlib.sha256(source_archive.read_bytes()).hexdigest()
        output = self.root / 'proof.json'
        tool = Path(__file__).with_name('archive-provenance.py')
        cmd = ['python3', '-B', tool, '--archive', pair, '--build', self.root, '--target', pair.name,
               '--source-root', self.root, '--profile', 'wasi-libc', '--out', output,
               '--source-archive', source_archive, '--source-sha256', source_sha]
        subprocess.run(cmd, check=True)
        records = json.loads(output.read_text())['members']
        self.assertEqual([r['name'] for r in records], ['example.o', 'another.o'])
        self.assertEqual({r['source'] for r in records}, {'runtime/third_party/example/example.c'})
        result = ln.audit(self.root, [], [pair], [], [], [], {}, {'wasi-libc-apache-llvm'},
                          provenance={str(pair): output})
        self.assertEqual(result['unknown'], [])
        with self.assertRaisesRegex(ValueError, 'not audited'):
            ln.audit(self.root, [], [], [], [], [], {}, set(), provenance={str(pair): output})
        proof = json.loads(output.read_bytes())
        proof['members'][0]['notice'] = '@relift'
        output.write_text(json.dumps(proof))
        with self.assertRaisesRegex(ValueError, 'source provenance'):
            ln.audit(self.root, [], [pair], [], [], [], {}, set(), provenance={str(pair): output})
        self.src.write_text('int different(void) { return 1; }\n')
        changed = subprocess.run(cmd, capture_output=True, text=True)
        self.assertNotEqual(changed.returncode, 0)
        self.assertIn('compiled source differs', changed.stderr)
        plan.write_text(plan.read_text().replace('archive example.o another.o', 'archive another.o example.o'))
        red = subprocess.run(cmd, capture_output=True, text=True)
        self.assertNotEqual(red.returncode, 0)
        self.assertIn('archive order', red.stderr)

    @unittest.skipUnless(shutil.which('ld.lld'), 'needs LLD')
    def test_receipt_verifies_package_contents_and_bound_ps4_inventory(self):
        tool = Path(__file__).with_name('audit-release.py')
        repo = tool.resolve().parents[2]
        lock = repo / 'gpus/flipperc/Cargo.lock'
        shutil.copyfile(lock, self.root / 'Cargo.lock')
        package = (repo / 'relift/licenses/runtime-NOTICES').read_bytes()
        source = self.root / 'runtime/core'
        source.mkdir()
        self.src.rename(source / self.src.name)
        rows = json.loads(self.db.read_bytes())
        rows[0]['file'] = str(source / self.src.name)
        self.db.write_text(json.dumps(rows))
        self.call('ld.lld', '-e', 'symbol', '-u', 'symbol', f'-Map={self.root / "runtime.map"}',
                  self.lib, '-o', self.root / 'fixture-bin')
        (self.root / 'sysroot').mkdir()
        shutil.copyfile(self.lib, self.root / 'sysroot/fixture.a')
        paths = {'macos': 'Contents/Resources/licenses', 'apk': 'assets/licenses'}
        for kind, directory in paths.items():
            with zipfile.ZipFile(self.root / (kind + '.zip'), 'w') as archive:
                archive.writestr(directory + '/runtime-NOTICES', package)
                archive.write(self.root / 'fixture-bin', 'fixture-bin')
        dest = self.root / 'AppDir/usr/share/licenses/app'
        dest.mkdir(parents=True)
        (dest / 'runtime-NOTICES').write_bytes(package)
        shutil.copyfile(self.root / 'fixture-bin', self.root / 'AppDir/fixture-bin')
        receipt = dict(compilation_source_root=str(self.root), compile_databases=[self.db.name],
                       executables=['fixture-bin'], archives=[self.lib.name], link_maps=['runtime.map'],
                       wasi_sysroot='sysroot', ps4_flipper_lock='Cargo.lock',
                       packages=dict(appimage='AppDir', apk='apk.zip', macos='macos.zip'))
        (self.root / 'receipt.json').write_text(json.dumps(receipt))
        cmd = ['python3', '-B', tool, self.root]
        result = json.loads(subprocess.check_output(cmd))
        self.assertIn('ps4_flipper', result)
        self.assertIn('hashbrown', result['ps4_flipper']['candidates'])
        (self.root / 'Cargo.lock').write_bytes(lock.read_bytes() + b'\n')
        stale = subprocess.run(cmd, capture_output=True, text=True)
        self.assertNotEqual(stale.returncode, 0)
        self.assertIn('stale PS4', stale.stderr)
        shutil.copyfile(lock, self.root / 'Cargo.lock')
        (dest / 'runtime-NOTICES').write_bytes(package[:-1])
        stale = subprocess.run(cmd, capture_output=True, text=True)
        self.assertNotEqual(stale.returncode, 0)
        self.assertIn('byte-exact', stale.stderr)

    def test_unknown_scope_fails_instead_of_guessing(self):
        result = self.inspect({'sources': {}, 'bundled': {}}, database=False)
        self.assertTrue(any('example.o' in row for row in result['unknown']))
        self.assertTrue(any('libexample.so' in row for row in result['unknown']))

    def test_dependency_without_matched_entry_fails(self):
        result = self.inspect({'sources': {'runtime/third_party/example/': 'not-in-page'},
                               'bundled': {'libexample.so': 'example'}})
        self.assertTrue(any('not-in-page' in row for row in result['unknown']))


if __name__ == '__main__':
    unittest.main()