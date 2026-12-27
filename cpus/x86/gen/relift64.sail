val relift_zen2_rcp : dword -> dword
val relift_zen2_rsqrt : dword -> dword
function __f32_rcp(a) = relift_zen2_rcp(a)
function __f32_rsqrt(a) = relift_zen2_rsqrt(a)

val relift_reciprocal4 : (bool, xmmword) -> xmmword
function relift_reciprocal4(sq, a) = {
  if sq then packed_unop(PU_FRsqrt, 32, a)
  else packed_unop(PU_FRcp, 32, a)
}

$relift patch dispatch_vex_0f_fp op if 81 <= op & op <= 95 => { ==> op if op == 82 | op == 83 => {\n    let modrm = fetch(1);\n    let dst = modrm_xreg(modrm, pfx);\n    let src = modrm_xrm(modrm, pfx);\n    let sq = op == 82;\n    match mp {\n      MP_NONE => {\n        if pfx.vex_vvvv != 0 then raise_UD();\n        if pfx.vex_l then {\n          let a : ymmword = decode_vex_src(256, src);\n          let lo = relift_reciprocal4(sq, a[127..0]);\n          let hi = relift_reciprocal4(sq, a[255..128]);\n          write_simd(256, dst, hi @ lo)\n        } else {\n          let a : xmmword = decode_vex_src(128, src);\n          write_simd(128, dst, relift_reciprocal4(sq, a))\n        }\n      },\n      MP_F3 => {\n        let src1 : xmmword = read_simd(128, pfx.vex_vvvv);\n        let a : dword = decode_scalar_src(32, src);\n        let r = if sq then fp_rsqrt(a) else fp_rcp(a);\n        write_simd(128, dst, src1[127..32] @ r)\n      },\n      _ => raise_UD(),\n    }\n  },\n  op if 81 <= op & op <= 95 => {
