v_lshlrev_b32 v1, 6, s2
v_or_b32 v1, v1, v0
v_lshlrev_b32 v2, 3, v1
v_lshlrev_b32 v1, 4, v1
v_add_nc_u32 v1, v1, v2
global_load_dwordx2 v[2:3], v1, s[0:1]
s_getreg_b32 s3, hwreg(HW_REG_MODE)
s_waitcnt vmcnt(0)
v_mov_b32 v4, s3
v_cos_f32_e32 v5, v2
v_cos_f32_e32 v6, v3
v_xor_b32_e32 v7, 0x12345678, v2
global_store_dwordx4 v1, v[4:7], s[0:1] offset:8
s_waitcnt_vscnt null, 0
s_endpgm
.p2align 9,0
