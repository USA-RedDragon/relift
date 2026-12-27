"""Rebuild the staged copy-LOD modules from the pinned parallel-rdp archive.

Run with glslangValidator 16.6.0 and SPIRV-Tools 2026.4 on PATH, passing the
archive and a fresh output directory to compare with this directory's .spv
files. The explicit optimizer sequence avoids folding narrow storage types
into arithmetic constants in the storage-only variants.
The renderer and shader sources are MIT; see runtime/guests/n64/rdp/NOTICE.
"""
from hashlib import file_digest
from pathlib import Path
import subprocess
import sys
import tempfile


EXPECTED = "0bced396618af285e7b3a78a20e624d18779f11433ef4b46192a0e2021fe00d5"
VULKAN = 'vulkan1.1'
OPTIMIZE = '''
--wrap-opkill --eliminate-dead-branches --merge-return --eliminate-dead-functions
--eliminate-dead-code-aggressive --private-to-local --eliminate-local-single-block
--eliminate-local-single-store --eliminate-dead-code-aggressive --scalar-replacement=0
--convert-local-access-chains --eliminate-local-single-block --eliminate-local-single-store
--eliminate-dead-code-aggressive --ssa-rewrite --eliminate-dead-code-aggressive
--eliminate-dead-code-aggressive --loop-unroll --eliminate-dead-branches
--redundancy-elimination --combine-access-chains --scalar-replacement=0
--convert-local-access-chains --eliminate-local-single-block --eliminate-local-single-store
--eliminate-dead-code-aggressive --ssa-rewrite --eliminate-dead-code-aggressive
--vector-dce --eliminate-dead-inserts --eliminate-dead-branches --if-conversion
--copy-propagate-arrays --reduce-load-size --eliminate-dead-code-aggressive
--merge-blocks --redundancy-elimination --eliminate-dead-branches --merge-blocks
--strip-debug --compact-ids
'''.split()


def prepare(shader):
    def change(path, old, new):
        source = path.read_text()
        assert source.count(old) == 1, path
        path.write_text(source.replace(old, new, 1))


    change(shader / 'interpolation.h',
           '                         out ivec2 st, out int s_offset)',
           '''                         bool uses_lod, out ivec2 st, out int s_offset,
                         out ivec2 next_st, out ivec2 far_st, inout bool lod_overflow)''')
    change(shader / 'interpolation.h',
           '''	int lerp_dx = (dx >> global_constants.fb_info.dx_shift) * (flip ? 1 : -1);
	ivec3 stw = span.stzw.xyw + (dstzw_dx.xyw & ~0x1f) * lerp_dx;

	if (perspective)
	{
		bool st_overflow;
		st = perspective_divide(stw >> 16, st_overflow);
	}
	else
		st = no_perspective_divide(stw >> 16);''',
           '''	ivec3 delta = (dstzw_dx.xyw & ~0x1f) * (flip ? 1 : -1);
	ivec3 stw = span.stzw.xyw + delta * (dx >> global_constants.fb_info.dx_shift);
	bool unused_overflow = false;
	st = perspective ? perspective_divide(stw >> 16, unused_overflow) : no_perspective_divide(stw >> 16);
	if (uses_lod)
	{
		ivec3 next_stw = (stw + delta) >> 16;
		ivec3 far_stw = (stw + 2 * delta) >> 16;
		if (perspective)
		{
			next_st = perspective_divide(next_stw, lod_overflow);
			far_st = perspective_divide(far_stw, lod_overflow);
		}
		else
		{
			next_st = no_perspective_divide(next_stw);
			far_st = no_perspective_divide(far_stw);
		}
	}''')
    change(shader / 'shading.h',
           '''		int s_offset;
		interpolate_st_copy(span_setup, attr.dstzw_dx, x, perspective, flip, st, s_offset);

		uint tile0 = uint(setup_tile) & 7u;''',
           '''		int s_offset;
		ivec2 next_st, far_st;
		bool lod_overflow = false;
		interpolate_st_copy(span_setup, attr.dstzw_dx, x, perspective, flip, tex_lod_en,
		                    st, s_offset, next_st, far_st, lod_overflow);

		uint tile0 = uint(setup_tile) & 7u;
		if (tex_lod_en)
		{
			uint unused_tile = 0;
			i16 unused_frac;
			compute_lod_2cycle(tile0, unused_tile, unused_frac, uint(setup_tile) >> 3u,
			                   0, next_st, far_st, far_st, lod_overflow, true, false, detail_lod_en);
		}''')
    change(shader / 'shading.h',
           '''		if (alpha_test && global_constants.fb_info.fb_size == 2 && (texel0 & 1) == 0)
			return false;''',
           '''		if (alpha_test)
		{
			uint size = uint(global_constants.fb_info.fb_size);
			if (size == 2u && (texel0 & 1) == 0)
				return false;
			if (size == 1u && !alpha_test_dither && texel0 < int(load_derived_setup(primitive_index).blend_color.a))
				return false;
		}''')


def main():
    archive, out = map(lambda p: Path(p).resolve(), sys.argv[1:])
    with archive.open('rb') as file:
        if file_digest(file, 'sha256').hexdigest() != EXPECTED:
            raise SystemExit('parallel-rdp archive does not match the pinned checksum')
    compiler = 'glslangValidator'
    version = subprocess.check_output([compiler, '--version'], text=True)
    if 'Glslang Version: 11:16.6.0' not in version.splitlines():
        raise SystemExit('glslangValidator 16.6.0 is required')
    optimizer = 'spirv-opt'
    version = subprocess.check_output([optimizer, '--version'], stderr=subprocess.STDOUT, text=True)
    if 'SPIRV-Tools v2026.4 v2026.4.rc2-0-gef96ed763' not in version.splitlines():
        raise SystemExit('spirv-opt 2026.4 (ef96ed763) is required')
    out.mkdir()
    with tempfile.TemporaryDirectory() as tmp:
        subprocess.run(['tar', '-xf', archive, '--strip-components=1', '-C', tmp], check=True)
        shader = Path(tmp, 'parallel-rdp', 'shaders')
        prepare(shader)
        for kind in ('ubershader', 'rasterizer'):
            source = shader / f'{kind}.comp'
            text = source.read_text()
            assert text.startswith('#version 450\n')
            source.write_text(text.replace('#version 450\n', '#version 450\n#extension GL_GOOGLE_include_directive : require\n', 1))
            for small in (0, 1):
                for subgroup in ((0, 1) if kind == 'ubershader' else (None,)):
                    args = [f'-DSMALL_TYPES={small}']
                    if subgroup is not None:
                        args.append(f'-DSUBGROUP={subgroup}')
                    output = out / f'{kind}-{small}-{subgroup}.spv'
                    raw = Path(tmp, 'unoptimized.spv')
                    subprocess.run([compiler, '--target-env', VULKAN, '-V', '-Od', *args, source.name, '-o', raw], cwd=shader, check=True)
                    subprocess.run([optimizer, f'--target-env={VULKAN}', '--validate-after-all', *OPTIMIZE, raw, '-o', output], check=True)
                    subprocess.run(['spirv-val', '--target-env', VULKAN, output], check=True)


if __name__ == '__main__':
    main()