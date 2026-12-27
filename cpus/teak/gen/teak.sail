default Order dec

union instruction = {
    T000_nop : unit,
    T001_norm : (bits(1), bits(3), bits(2)),
    T002_swap : bits(4),
    T003_trap : unit,
    T004_alm : (bits(4), bits(8), bits(1)),
    T005_alm : (bits(4), bits(3), bits(2), bits(1)),
    T006_alm : (bits(4), bits(5), bits(1)),
    T007_alm_r6 : bits(1),
    T008_alm_r6 : bits(1),
    T009_alm_r6 : bits(1),
    T010_alm_r6 : bits(1),
    T011_alm_r6 : bits(1),
    T012_alm_r6 : bits(1),
    T013_alm_r6 : bits(1),
    T014_alm_r6 : bits(1),
    T015_alm_r6 : bits(1),
    T016_alm_r6 : bits(1),
    T017_alm_r6 : bits(1),
    T018_alm_r6 : bits(1),
    T019_alm_r6 : bits(1),
    T020_alm_r6 : unit,
    T021_alm_r6 : (bits(1), bits(1)),
    T022_alm_r6 : bits(1),
    T023_alu : (bits(3), bits(16), bits(1)),
    T024_alu : (bits(3), bits(16), bits(1)),
    T025_alu : (bits(3), bits(16), bits(1)),
    T026_alu : (bits(3), bits(8), bits(1)),
    T027_alu : (bits(3), bits(7), bits(1)),
    T028_or_ : (bits(2), bits(1), bits(1)),
    T029_or_ : (bits(1), bits(1), bits(1)),
    T030_or_ : (bits(1), bits(1), bits(1)),
    T031_alb : (bits(3), bits(16), bits(8)),
    T032_alb : (bits(3), bits(16), bits(3), bits(2)),
    T033_alb : (bits(3), bits(16), bits(5)),
    T034_alb_r6 : (bits(3), bits(16)),
    T035_alb : (bits(16), bits(3)),
    T036_alb : (bits(16), bits(3)),
    T037_alb : (bits(16), bits(3)),
    T038_alb : (bits(16), bits(3)),
    T039_alb : (bits(16), bits(3)),
    T040_add : (bits(2), bits(1)),
    T041_add : (bits(1), bits(1)),
    T042_add_p1 : bits(1),
    T043_add : (bits(1), bits(1)),
    T044_sub : (bits(2), bits(1)),
    T045_sub : (bits(1), bits(1)),
    T046_sub_p1 : bits(1),
    T047_sub : (bits(1), bits(1)),
    T048_app : bits(2),
    T049_app : bits(2),
    T050_app : bits(2),
    T051_app : bits(2),
    T052_app : bits(2),
    T053_app : bits(2),
    T054_app : bits(2),
    T055_app : bits(2),
    T056_app : bits(2),
    T057_app : bits(2),
    T058_app : bits(2),
    T059_app : bits(2),
    T060_app : bits(2),
    T061_app : bits(2),
    T062_add_add : (bits(1), bits(1), bits(1), bits(2)),
    T063_add_sub : (bits(1), bits(1), bits(1), bits(2)),
    T064_sub_add : (bits(1), bits(1), bits(1), bits(2)),
    T065_sub_sub : (bits(1), bits(1), bits(1), bits(2)),
    T066_add_sub_sv : (bits(1), bits(1), bits(2)),
    T067_sub_add_sv : (bits(1), bits(1), bits(2)),
    T068_sub_add_i_mov_j_sv : (bits(1), bits(1), bits(1), bits(2)),
    T069_sub_add_j_mov_i_sv : (bits(1), bits(1), bits(1), bits(2)),
    T070_add_sub_i_mov_j : (bits(1), bits(1), bits(1), bits(2)),
    T071_add_sub_j_mov_i : (bits(1), bits(1), bits(1), bits(2)),
    T072_mul : (bits(3), bits(3), bits(2), bits(16), bits(1)),
    T073_mul_y0 : (bits(3), bits(3), bits(2), bits(1)),
    T074_mul_y0 : (bits(3), bits(5), bits(1)),
    T075_mul : (bits(3), bits(1), bits(2), bits(2), bits(2), bits(1)),
    T076_mul_y0_r6 : (bits(3), bits(1)),
    T077_mul_y0 : (bits(2), bits(8), bits(1)),
    T078_mpyi : bits(8),
    T079_msu : (bits(1), bits(2), bits(2), bits(2), bits(1)),
    T080_msu : (bits(3), bits(2), bits(16), bits(1)),
    T081_msusu : (bits(2), bits(2), bits(1)),
    T082_mac_x1to0 : (bits(1), bits(1)),
    T083_mac1 : (bits(1), bits(1), bits(1), bits(1)),
    T084_moda4 : (bits(4), bits(1), bits(4)),
    T085_moda3 : (bits(3), bits(1), bits(4)),
    T086_pacr1 : bits(1),
    T087_clr : (bits(2), bits(2)),
    T088_clrr : (bits(2), bits(2)),
    T089_bkrep : (bits(8), bits(16)),
    T090_bkrep : (bits(5), bits(16), bits(2)),
    T091_bkrep_r6 : (bits(16), bits(2)),
    T092_bkreprst : bits(2),
    T093_bkreprst_memsp : (bits(1), bits(1)),
    T094_bkrepsto : (bits(2), bits(1)),
    T095_bkrepsto_memsp : (bits(1), bits(1), bits(1)),
    T096_banke : bits(6),
    T097_bankr : unit,
    T098_bankr : bits(1),
    T099_bankr : (bits(1), bits(2)),
    T100_bankr : bits(2),
    T101_bitrev : bits(3),
    T102_bitrev_dbrv : bits(3),
    T103_bitrev_ebrv : bits(3),
    T104_br : (bits(16), bits(2), bits(4)),
    T105_brr : (bits(7), bits(4)),
    T106_break_ : unit,
    T107_call : (bits(16), bits(2), bits(4)),
    T108_calla : bits(1),
    T109_calla : bits(1),
    T110_callr : (bits(7), bits(4)),
    T111_cntx_s : unit,
    T112_cntx_r : unit,
    T113_ret : bits(4),
    T114_retd : unit,
    T115_reti : bits(4),
    T116_retic : bits(4),
    T117_retid : unit,
    T118_retidc : unit,
    T119_rets : bits(8),
    T120_load_ps : bits(2),
    T121_load_stepi : bits(7),
    T122_load_stepj : bits(7),
    T123_load_page : bits(8),
    T124_load_modi : bits(9),
    T125_load_modj : bits(9),
    T126_load_movpd : (bits(2), bits(1)),
    T127_load_ps01 : bits(4),
    T128_push : bits(16),
    T129_push : bits(5),
    T130_push : (bits(2), bits(1)),
    T131_push : bits(4),
    T132_push_prpage : (bits(1), bits(1)),
    T133_push : (bits(1), bits(1)),
    T134_push_r6 : bits(1),
    T135_push_repc : (bits(1), bits(1)),
    T136_push_x0 : bits(1),
    T137_push_x1 : bits(1),
    T138_push_y1 : bits(1),
    T139_pusha : (bits(1), bits(1), bits(1)),
    T140_pusha : (bits(1), bits(1)),
    T141_pop : bits(5),
    T142_pop : bits(2),
    T143_pop : bits(4),
    T144_pop : (bits(1), bits(1)),
    T145_pop_prpage : (bits(1), bits(1)),
    T146_pop : bits(1),
    T147_pop_r6 : bits(1),
    T148_pop_repc : (bits(1), bits(1)),
    T149_pop_x0 : unit,
    T150_pop_x1 : unit,
    T151_pop_y1 : bits(1),
    T152_popa : bits(2),
    T153_rep : bits(8),
    T154_rep : bits(5),
    T155_rep_r6 : bits(1),
    T156_shfc : (bits(2), bits(2), bits(4)),
    T157_shfi : (bits(2), bits(2), bits(6)),
    T158_tst4b : (bits(2), bits(2)),
    T159_tst4b : (bits(2), bits(2), bits(1)),
    T160_tstb : (bits(8), bits(4)),
    T161_tstb : (bits(3), bits(2), bits(4)),
    T162_tstb : (bits(5), bits(4)),
    T163_tstb_r6 : bits(4),
    T164_tstb : (bits(3), bits(16)),
    T165_and_ : (bits(2), bits(2), bits(1)),
    T166_dint : unit,
    T167_eint : unit,
    T168_exp : bits(1),
    T169_exp : (bits(1), bits(1)),
    T170_exp : (bits(3), bits(2)),
    T171_exp : (bits(3), bits(2), bits(1)),
    T172_exp : bits(5),
    T173_exp : (bits(5), bits(1)),
    T174_exp_r6 : unit,
    T175_exp_r6 : bits(1),
    T176_modr : (bits(3), bits(2)),
    T177_modr_dmod : (bits(3), bits(2)),
    T178_modr_i2 : bits(3),
    T179_modr_i2_dmod : bits(3),
    T180_modr_d2 : bits(3),
    T181_modr_d2_dmod : bits(3),
    T182_modr_eemod : (bits(2), bits(2), bits(2)),
    T183_modr_edmod : (bits(2), bits(2), bits(2)),
    T184_modr_demod : (bits(2), bits(2), bits(2)),
    T185_modr_ddmod : (bits(2), bits(2), bits(2)),
    T186_mov : (bits(2), bits(2)),
    T187_mov_dvm : bits(2),
    T188_mov_x0 : bits(2),
    T189_mov_x1 : bits(2),
    T190_mov_y1 : bits(2),
    T191_mov : (bits(3), bits(8)),
    T192_mov : (bits(1), bits(16)),
    T193_mov : (bits(1), bits(16)),
    T194_mov : (bits(1), bits(7)),
    T195_mov : (bits(16), bits(1)),
    T196_mov : (bits(8), bits(2)),
    T197_mov : (bits(8), bits(3)),
    T198_mov_eu : (bits(8), bits(1)),
    T199_mov : (bits(8), bits(3)),
    T200_mov_sv : bits(8),
    T201_mov_dvm_to : bits(2),
    T202_mov_icr_to : bits(2),
    T203_mov : (bits(16), bits(1)),
    T204_mov : (bits(16), bits(5)),
    T205_mov_icr : bits(5),
    T206_mov : (bits(8), bits(1)),
    T207_mov_ext0 : bits(8),
    T208_mov_ext1 : bits(8),
    T209_mov_ext2 : bits(8),
    T210_mov_ext3 : bits(8),
    T211_mov : (bits(8), bits(3)),
    T212_mov_sv : bits(8),
    T213_mov : (bits(8), bits(1)),
    T214_mov : (bits(16), bits(1)),
    T215_mov : (bits(7), bits(1)),
    T216_mov : (bits(3), bits(2), bits(1)),
    T217_mov : (bits(3), bits(2), bits(5)),
    T218_mov_memsp_to : bits(5),
    T219_mov_mixp_to : bits(5),
    T220_mov : (bits(3), bits(8)),
    T221_mov_icr : bits(5),
    T222_mov_mixp : bits(5),
    T223_mov : (bits(5), bits(3), bits(2)),
    T224_mov : (bits(5), bits(1)),
    T225_mov : (bits(5), bits(5)),
    T226_mov_repc_to : bits(2),
    T227_mov_sv_to : bits(8),
    T228_mov_x0_to : bits(2),
    T229_mov_x1_to : bits(2),
    T230_mov_y1_to : bits(2),
    T231_mov : (bits(16), bits(3)),
    T232_mov_r6 : bits(16),
    T233_mov_repc : bits(16),
    T234_mov_stepi0 : bits(16),
    T235_mov_stepj0 : bits(16),
    T236_mov : (bits(16), bits(3)),
    T237_mov_prpage : bits(4),
    T238_movd : (bits(2), bits(2), bits(1), bits(2)),
    T239_movp : (bits(1), bits(5)),
    T240_movp : (bits(1), bits(5)),
    T241_movp : (bits(3), bits(2), bits(2), bits(2)),
    T242_movpdw : bits(1),
    T243_mov_a0h_stepi0 : unit,
    T244_mov_a0h_stepj0 : unit,
    T245_mov_stepi0_a0h : unit,
    T246_mov_stepj0_a0h : unit,
    T247_mov_prpage : bits(2),
    T248_mov_repc : bits(2),
    T249_mov : (bits(2), bits(3)),
    T250_mov : (bits(2), bits(3)),
    T251_mov_prpage_to : bits(2),
    T252_mov_repc_to : bits(2),
    T253_mov : (bits(3), bits(2)),
    T254_mov : (bits(3), bits(2)),
    T255_mov_repc_to : (bits(1), bits(1)),
    T256_mov : (bits(3), bits(1), bits(1)),
    T257_mov : (bits(3), bits(1), bits(1)),
    T258_mov_repc : (bits(1), bits(1)),
    T259_mov : (bits(1), bits(1), bits(3)),
    T260_mov : (bits(1), bits(1), bits(3)),
    T261_mov_repc_to : (bits(16), bits(1), bits(1), bits(1)),
    T262_mov : (bits(4), bits(16)),
    T263_mov_repc : (bits(16), bits(1), bits(1), bits(1)),
    T264_mov : (bits(16), bits(4)),
    T265_mov_pc : bits(1),
    T266_mov_pc : bits(1),
    T267_mov_mixp_to : bits(1),
    T268_mov_mixp_r6 : unit,
    T269_mov_p0h_to : bits(1),
    T270_mov_p0h_r6 : unit,
    T271_mov_p0h_to : bits(5),
    T272_mov_p0 : bits(2),
    T273_mov_p1_to : bits(2),
    T274_mov2 : (bits(1), bits(2), bits(2)),
    T275_mov2s : (bits(1), bits(2), bits(2)),
    T276_mov2 : (bits(2), bits(2), bits(1)),
    T277_mova : (bits(2), bits(2), bits(2)),
    T278_mova : (bits(2), bits(2), bits(2)),
    T279_mov_r6_to : bits(1),
    T280_mov_r6_mixp : unit,
    T281_mov_r6_to : bits(5),
    T282_mov_r6 : bits(5),
    T283_mov_memsp_r6 : (bits(1), bits(1), bits(1)),
    T284_mov_r6_to : (bits(3), bits(2)),
    T285_mov_r6 : (bits(3), bits(2)),
    T286_movs : (bits(8), bits(2)),
    T287_movs : (bits(3), bits(2), bits(2)),
    T288_movs : (bits(5), bits(2)),
    T289_movs_r6_to : bits(1),
    T290_movsi : (bits(3), bits(2), bits(5)),
    T291_mov2_axh_m_y0_m : (bits(1), bits(2), bits(2)),
    T292_mov2_ax_mij : (bits(2), bits(1), bits(1), bits(1)),
    T293_mov2_ax_mji : (bits(2), bits(1), bits(1), bits(1)),
    T294_mov2_mij_ax : (bits(1), bits(1), bits(1), bits(2)),
    T295_mov2_mji_ax : (bits(1), bits(1), bits(1), bits(2)),
    T296_mov2_abh_m : (bits(2), bits(2), bits(1), bits(1)),
    T297_exchange_iaj : (bits(1), bits(2), bits(2), bits(2)),
    T298_exchange_riaj : (bits(1), bits(2), bits(2), bits(2)),
    T299_exchange_jai : (bits(1), bits(2), bits(2), bits(2)),
    T300_exchange_rjai : (bits(1), bits(2), bits(2), bits(2)),
    T301_movr : (bits(2), bits(2), bits(2)),
    T302_movr : (bits(3), bits(2), bits(1)),
    T303_movr : (bits(5), bits(1)),
    T304_movr : (bits(1), bits(1)),
    T305_movr_r6_to : bits(1),
    T306_lim : (bits(1), bits(1)),
    T307_vtrclr0 : unit,
    T308_vtrclr1 : unit,
    T309_vtrclr : unit,
    T310_vtrmov0 : bits(1),
    T311_vtrmov1 : bits(1),
    T312_vtrmov : bits(1),
    T313_vtrshr : unit,
    T314_clrp0 : unit,
    T315_clrp1 : unit,
    T316_clrp : unit,
    T317_max_ge : (bits(1), bits(2)),
    T318_max_gt : (bits(1), bits(2)),
    T319_min_le : (bits(1), bits(2)),
    T320_min_lt : (bits(1), bits(2)),
    T321_max_ge_r0 : (bits(1), bits(2)),
    T322_max_gt_r0 : (bits(1), bits(2)),
    T323_min_le_r0 : (bits(1), bits(2)),
    T324_min_lt_r0 : (bits(1), bits(2)),
    T325_divs : (bits(8), bits(1)),
    T326_sqr_sqr_add3 : (bits(2), bits(2)),
    T327_sqr_sqr_add3 : (bits(2), bits(2), bits(2)),
    T328_sqr_mpysu_add3a : (bits(2), bits(2)),
    T329_cmp : (bits(1), bits(1)),
    T330_cmp_b0_b1 : unit,
    T331_cmp_b1_b0 : unit,
    T332_cmp : (bits(1), bits(1)),
    T333_cmp_p1_to : bits(1),
    T334_max2_vtr : bits(1),
    T335_min2_vtr : bits(1),
    T336_max2_vtr : (bits(1), bits(1)),
    T337_min2_vtr : (bits(1), bits(1)),
    T338_max2_vtr_movl : (bits(1), bits(1), bits(1), bits(1)),
    T339_max2_vtr_movh : (bits(1), bits(1), bits(1), bits(1)),
    T340_max2_vtr_movl : (bits(1), bits(1), bits(1), bits(1)),
    T341_max2_vtr_movh : (bits(1), bits(1), bits(1), bits(1)),
    T342_min2_vtr_movl : (bits(1), bits(1), bits(1), bits(1)),
    T343_min2_vtr_movh : (bits(1), bits(1), bits(1), bits(1)),
    T344_min2_vtr_movl : (bits(1), bits(1), bits(1), bits(1)),
    T345_min2_vtr_movh : (bits(1), bits(1), bits(1), bits(1)),
    T346_max2_vtr_movij : (bits(1), bits(1), bits(1), bits(1), bits(1)),
    T347_max2_vtr_movji : (bits(1), bits(1), bits(1), bits(1), bits(1)),
    T348_min2_vtr_movij : (bits(1), bits(1), bits(1), bits(1), bits(1)),
    T349_min2_vtr_movji : (bits(1), bits(1), bits(1), bits(1), bits(1)),
    T350_mov_sv_app : (bits(1), bits(1), bits(1)),
    T351_mov_sv_app : (bits(1), bits(1), bits(1)),
    T352_mov_sv_app : (bits(1), bits(1), bits(1)),
    T353_mov_sv_app : (bits(1), bits(1), bits(1)),
    T354_mov_sv_app : (bits(1), bits(1)),
    T355_mov_sv_app : (bits(1), bits(1)),
    T356_mov_sv_app : (bits(1), bits(1), bits(1)),
    T357_mov_sv_app : (bits(1), bits(1)),
    T358_mov_sv_app : (bits(1), bits(1)),
    T359_mov_sv_app : (bits(1), bits(1), bits(1)),
    T360_cbs : (bits(1), bits(1)),
    T361_cbs : (bits(1), bits(1), bits(1)),
    T362_cbs : (bits(1), bits(1), bits(1), bits(1)),
    T363_mma : bits(1),
    T364_mma : bits(1),
    T365_mma : bits(2),
    T366_mma : bits(2),
    T367_mma : bits(2),
    T368_mma : bits(2),
    T369_mma : bits(2),
    T370_mma : bits(2),
    T371_mma : bits(2),
    T372_mma : bits(1),
    T373_mma : bits(1),
    T374_mma : bits(2),
    T375_mma : bits(2),
    T376_mma : bits(2),
    T377_mma : bits(2),
    T378_mma : bits(2),
    T379_mma : bits(2),
    T380_mma : bits(2),
    T381_mma : (bits(1), bits(1), bits(1), bits(2)),
    T382_mma : (bits(1), bits(1), bits(1), bits(2)),
    T383_mma : (bits(1), bits(1), bits(1), bits(2)),
    T384_mma : (bits(1), bits(1), bits(1), bits(2)),
    T385_mma : (bits(1), bits(1), bits(1), bits(2)),
    T386_mma : (bits(1), bits(1), bits(1), bits(2)),
    T387_mma : (bits(1), bits(1), bits(1), bits(2)),
    T388_mma : (bits(1), bits(1), bits(1), bits(2)),
    T389_mma : (bits(1), bits(1), bits(1), bits(2)),
    T390_mma : (bits(1), bits(1), bits(1), bits(2)),
    T391_mma : (bits(1), bits(1), bits(1), bits(2)),
    T392_mma : (bits(1), bits(1), bits(1), bits(2)),
    T393_mma : (bits(1), bits(1), bits(1), bits(2)),
    T394_mma : (bits(1), bits(1), bits(1), bits(2)),
    T395_mma : (bits(1), bits(1), bits(1), bits(2)),
    T396_mma : (bits(1), bits(1), bits(1), bits(2)),
    T397_mma : (bits(1), bits(1), bits(1), bits(1)),
    T398_mma : (bits(1), bits(1), bits(1), bits(1)),
    T399_mma : (bits(1), bits(1), bits(1), bits(1)),
    T400_mma : (bits(1), bits(1), bits(1), bits(1)),
    T401_mma : (bits(1), bits(1), bits(1), bits(1)),
    T402_mma : (bits(1), bits(1), bits(1), bits(1)),
    T403_mma : (bits(1), bits(1), bits(1), bits(1)),
    T404_mma : (bits(1), bits(1), bits(1), bits(1)),
    T405_mma : (bits(1), bits(1), bits(1), bits(1)),
    T406_mma : (bits(1), bits(1), bits(1), bits(2)),
    T407_mma : (bits(1), bits(1), bits(1), bits(2)),
    T408_mma : (bits(1), bits(1), bits(1), bits(2)),
    T409_mma : (bits(1), bits(1), bits(1), bits(2)),
    T410_mma : (bits(1), bits(1), bits(1), bits(2)),
    T411_mma : (bits(1), bits(1), bits(1), bits(2)),
    T412_mma : (bits(1), bits(1), bits(1), bits(2)),
    T413_mma : (bits(1), bits(1), bits(1), bits(2)),
    T414_mma : (bits(1), bits(1), bits(1), bits(1)),
    T415_mma : (bits(1), bits(1), bits(1), bits(1)),
    T416_mma : (bits(2), bits(2), bits(2), bits(2)),
    T417_mma : (bits(2), bits(2), bits(2), bits(2)),
    T418_mma_mx_xy : (bits(1), bits(1), bits(1)),
    T419_mma_mx_xy : (bits(1), bits(1), bits(1)),
    T420_mma_xy_mx : (bits(1), bits(1), bits(1)),
    T421_mma_xy_mx : (bits(1), bits(1), bits(1)),
    T422_mma_my_my : (bits(1), bits(1), bits(1)),
    T423_mma_my_my : (bits(1), bits(1), bits(1)),
    T424_mma_my_my : (bits(1), bits(1), bits(1)),
    T425_mma_my_my : (bits(1), bits(1), bits(1)),
    T426_mma_my_my : (bits(1), bits(1), bits(1)),
    T427_mma_my_my : (bits(1), bits(1), bits(1)),
    T428_mma_my_my : (bits(1), bits(1), bits(1)),
    T429_mma_my_my : (bits(1), bits(1), bits(1)),
    T430_mma_my_my : (bits(1), bits(1), bits(1)),
    T431_mma_my_my : (bits(1), bits(1), bits(1)),
    T432_mma_my_my : (bits(1), bits(1), bits(1)),
    T433_mma_my_my : (bits(1), bits(1), bits(1)),
    T434_mma_mov : (bits(1), bits(1), bits(1), bits(1), bits(2)),
    T435_mma_mov : (bits(1), bits(1), bits(1), bits(1), bits(2)),
    T436_mma_mov : (bits(1), bits(1), bits(1), bits(1), bits(1)),
    T437_mma_mov : (bits(1), bits(1), bits(1), bits(1), bits(1)),
    T438_mma_mov : (bits(1), bits(1), bits(1), bits(1), bits(1)),
    T439_mma_mov : (bits(1), bits(1), bits(1), bits(1), bits(1)),
    T440_mma_mov : (bits(2), bits(1), bits(1)),
    T441_mma_mov : (bits(2), bits(1), bits(1)),
    T442_addhp : (bits(2), bits(2), bits(1), bits(1))
}

val encdec16 : instruction <-> bits(16)
scattered mapping encdec16
mapping clause encdec16 = T000_nop() <-> 0b0000000000000000
mapping clause encdec16 = T001_norm(ax8, rn0, stepzids3) <-> 0b1001010 @ ax8 : bits(1) @ 0b110 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T002_swap(swaptype0) <-> 0b010010011000 @ swaptype0 : bits(4)
mapping clause encdec16 = T003_trap() <-> 0b0000000000100000
mapping clause encdec16 = T004_alm(alm9, memimm80, ax8) <-> 0b101 @ alm9 : bits(4) @ ax8 : bits(1) @ memimm80 : bits(8)
mapping clause encdec16 = T005_alm(alm9, rn0, stepzids3, ax8) <-> 0b100 @ alm9 : bits(4) @ ax8 : bits(1) @ 0b100 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T006_alm(alm9, register0, ax8) <-> 0b100 @ alm9 : bits(4) @ ax8 : bits(1) @ 0b101 @ register0 : bits(5)
mapping clause encdec16 = T007_alm_r6(ax4) <-> 0b11010011100 @ ax4 : bits(1) @ 0b1000
mapping clause encdec16 = T008_alm_r6(ax4) <-> 0b11010011100 @ ax4 : bits(1) @ 0b1001
mapping clause encdec16 = T009_alm_r6(ax4) <-> 0b11010011100 @ ax4 : bits(1) @ 0b1010
mapping clause encdec16 = T010_alm_r6(ax4) <-> 0b11010011100 @ ax4 : bits(1) @ 0b1011
mapping clause encdec16 = T011_alm_r6(ax4) <-> 0b11010011100 @ ax4 : bits(1) @ 0b1100
mapping clause encdec16 = T012_alm_r6(ax4) <-> 0b11010011100 @ ax4 : bits(1) @ 0b1101
mapping clause encdec16 = T013_alm_r6(ax4) <-> 0b11010011100 @ ax4 : bits(1) @ 0b1110
mapping clause encdec16 = T014_alm_r6(ax4) <-> 0b11010011100 @ ax4 : bits(1) @ 0b1111
mapping clause encdec16 = T015_alm_r6(ax0) <-> 0b100101000110001 @ ax0 : bits(1)
mapping clause encdec16 = T016_alm_r6(ax0) <-> 0b100101000110010 @ ax0 : bits(1)
mapping clause encdec16 = T017_alm_r6(ax0) <-> 0b100101000110011 @ ax0 : bits(1)
mapping clause encdec16 = T018_alm_r6(ax8) <-> 0b0101111 @ ax8 : bits(1) @ 0b00100011
mapping clause encdec16 = T019_alm_r6(ax8) <-> 0b0101111 @ ax8 : bits(1) @ 0b00100010
mapping clause encdec16 = T020_alm_r6() <-> 0b0101111101000001
mapping clause encdec16 = T021_alm_r6(ax8, unused0) <-> 0b1001000 @ ax8 : bits(1) @ 0b0110001 @ unused0 : bits(1)
mapping clause encdec16 = T022_alm_r6(ax3) <-> 0b100010100110 @ ax3 : bits(1) @ 0b011
mapping clause encdec16 = T026_alu(0b000, imm80, ax8) <-> 0b1100 @ 0b000 @ ax8 : bits(1) @ imm80 : bits(8)
mapping clause encdec16 = T026_alu(0b001, imm80, ax8) <-> 0b1100 @ 0b001 @ ax8 : bits(1) @ imm80 : bits(8)
mapping clause encdec16 = T026_alu(0b010, imm80, ax8) <-> 0b1100 @ 0b010 @ ax8 : bits(1) @ imm80 : bits(8)
mapping clause encdec16 = T026_alu(0b011, imm80, ax8) <-> 0b1100 @ 0b011 @ ax8 : bits(1) @ imm80 : bits(8)
mapping clause encdec16 = T026_alu(0b110, imm80, ax8) <-> 0b1100 @ 0b110 @ ax8 : bits(1) @ imm80 : bits(8)
mapping clause encdec16 = T026_alu(0b111, imm80, ax8) <-> 0b1100 @ 0b111 @ ax8 : bits(1) @ imm80 : bits(8)
mapping clause encdec16 = T027_alu(0b000, memr7imm7s0, ax8) <-> 0b0100 @ 0b000 @ ax8 : bits(1) @ 0b0 @ memr7imm7s0 : bits(7)
mapping clause encdec16 = T027_alu(0b001, memr7imm7s0, ax8) <-> 0b0100 @ 0b001 @ ax8 : bits(1) @ 0b0 @ memr7imm7s0 : bits(7)
mapping clause encdec16 = T027_alu(0b010, memr7imm7s0, ax8) <-> 0b0100 @ 0b010 @ ax8 : bits(1) @ 0b0 @ memr7imm7s0 : bits(7)
mapping clause encdec16 = T027_alu(0b011, memr7imm7s0, ax8) <-> 0b0100 @ 0b011 @ ax8 : bits(1) @ 0b0 @ memr7imm7s0 : bits(7)
mapping clause encdec16 = T027_alu(0b110, memr7imm7s0, ax8) <-> 0b0100 @ 0b110 @ ax8 : bits(1) @ 0b0 @ memr7imm7s0 : bits(7)
mapping clause encdec16 = T027_alu(0b111, memr7imm7s0, ax8) <-> 0b0100 @ 0b111 @ ax8 : bits(1) @ 0b0 @ memr7imm7s0 : bits(7)
mapping clause encdec16 = T028_or_(ab10, ax6, ax5) <-> 0b1101 @ ab10 : bits(2) @ 0b101 @ ax6 : bits(1) @ ax5 : bits(1) @ 0b10001
mapping clause encdec16 = T029_or_(ax8, bx1, ax0) <-> 0b1101010 @ ax8 : bits(1) @ 0b101001 @ bx1 : bits(1) @ ax0 : bits(1)
mapping clause encdec16 = T030_or_(bx10, bx1, ax0) <-> 0b11010 @ bx10 : bits(1) @ 0b11110001 @ bx1 : bits(1) @ ax0 : bits(1)
mapping clause encdec16 = T040_add(ab10, bx0) <-> 0b1101 @ ab10 : bits(2) @ 0b101101101 @ bx0 : bits(1)
mapping clause encdec16 = T041_add(bx1, ax0) <-> 0b01011101111100 @ bx1 : bits(1) @ ax0 : bits(1)
mapping clause encdec16 = T042_add_p1(ax0) <-> 0b110101111000001 @ ax0 : bits(1)
mapping clause encdec16 = T043_add(px1, bx0) <-> 0b01011101111110 @ px1 : bits(1) @ bx0 : bits(1)
mapping clause encdec16 = T044_sub(ab3, bx8) <-> 0b1000101 @ bx8 : bits(1) @ 0b011 @ ab3 : bits(2) @ 0b001
mapping clause encdec16 = T045_sub(bx4, ax3) <-> 0b10001000011 @ bx4 : bits(1) @ ax3 : bits(1) @ 0b001
mapping clause encdec16 = T046_sub_p1(ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b10111001
mapping clause encdec16 = T047_sub(px1, bx0) <-> 0b10001111110100 @ px1 : bits(1) @ bx0 : bits(1)
mapping clause encdec16 = T048_app(ab2) <-> 0b010111011100 @ ab2 : bits(2) @ 0b00
mapping clause encdec16 = T049_app(ab2) <-> 0b010111011100 @ ab2 : bits(2) @ 0b01
mapping clause encdec16 = T050_app(ab2) <-> 0b010001011001 @ ab2 : bits(2) @ 0b00
mapping clause encdec16 = T051_app(ab2) <-> 0b010001011001 @ ab2 : bits(2) @ 0b10
mapping clause encdec16 = T052_app(ab2) <-> 0b010001011001 @ ab2 : bits(2) @ 0b11
mapping clause encdec16 = T053_app(ab2) <-> 0b010111011100 @ ab2 : bits(2) @ 0b10
mapping clause encdec16 = T054_app(ab2) <-> 0b010111011100 @ ab2 : bits(2) @ 0b11
mapping clause encdec16 = T055_app(ab10) <-> 0b1000 @ ab10 : bits(2) @ 0b0011000110
mapping clause encdec16 = T056_app(ab10) <-> 0b1000 @ ab10 : bits(2) @ 0b1011000110
mapping clause encdec16 = T057_app(ab10) <-> 0b1000 @ ab10 : bits(2) @ 0b1111000110
mapping clause encdec16 = T058_app(ab0) <-> 0b10010000011011 @ ab0 : bits(2)
mapping clause encdec16 = T059_app(ab4) <-> 0b0100100111 @ ab4 : bits(2) @ 0b0010
mapping clause encdec16 = T060_app(ab0) <-> 0b10010001011011 @ ab0 : bits(2)
mapping clause encdec16 = T061_app(ab4) <-> 0b0100100111 @ ab4 : bits(2) @ 0b0011
mapping clause encdec16 = T062_add_add(arprn12, arpstep10, arpstep11, ab3) <-> 0b01101111100 @ ab3 : bits(2) @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T063_add_sub(arprn12, arpstep10, arpstep11, ab3) <-> 0b01101111101 @ ab3 : bits(2) @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T064_sub_add(arprn12, arpstep10, arpstep11, ab3) <-> 0b01101111110 @ ab3 : bits(2) @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T065_sub_sub(arprn12, arpstep10, arpstep11, ab3) <-> 0b01101111111 @ ab3 : bits(2) @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T066_add_sub_sv(arrn11, arstep10, ab2) <-> 0b010111011011 @ ab2 : bits(2) @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T067_sub_add_sv(arrn11, arstep10, ab2) <-> 0b010111011110 @ ab2 : bits(2) @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T068_sub_add_i_mov_j_sv(arprn18, arpstep10, arpstep11, ab3) <-> 0b1000000 @ arprn18 : bits(1) @ 0b011 @ ab3 : bits(2) @ 0b1 @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T069_sub_add_j_mov_i_sv(arprn12, arpstep10, arpstep11, ab3) <-> 0b01011101100 @ ab3 : bits(2) @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T070_add_sub_i_mov_j(arprn18, arpstep10, arpstep11, ab2) <-> 0b1001000 @ arprn18 : bits(1) @ 0b0111 @ ab2 : bits(2) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T071_add_sub_j_mov_i(arprn18, arpstep10, arpstep11, ab2) <-> 0b0101111 @ arprn18 : bits(1) @ 0b0011 @ ab2 : bits(2) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T073_mul_y0(mul38, rn0, stepzids3, ax11) <-> 0b1000 @ ax11 : bits(1) @ mul38 : bits(3) @ 0b001 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T074_mul_y0(mul38, register0, ax11) <-> 0b1000 @ ax11 : bits(1) @ mul38 : bits(3) @ 0b010 @ register0 : bits(5)
mapping clause encdec16 = T075_mul(mul38, r452, stepzids5, r01230, stepzids3, ax11) <-> 0b1101 @ ax11 : bits(1) @ mul38 : bits(3) @ 0b0 @ stepzids5 : bits(2) @ stepzids3 : bits(2) @ r452 : bits(1) @ r01230 : bits(2)
mapping clause encdec16 = T076_mul_y0_r6(mul31, ax0) <-> 0b010111101010 @ mul31 : bits(3) @ ax0 : bits(1)
mapping clause encdec16 = T077_mul_y0(mul29, memimm80, ax11) <-> 0b1110 @ ax11 : bits(1) @ mul29 : bits(2) @ 0b0 @ memimm80 : bits(8)
mapping clause encdec16 = T078_mpyi(imm8s0) <-> 0b00001000 @ imm8s0 : bits(8)
mapping clause encdec16 = T079_msu(r452, stepzids5, r01230, stepzids3, ax8) <-> 0b1101000 @ ax8 : bits(1) @ 0b1 @ stepzids5 : bits(2) @ stepzids3 : bits(2) @ r452 : bits(1) @ r01230 : bits(2)
mapping clause encdec16 = T081_msusu(arrn23, arstep20, ax8) <-> 0b1000001 @ ax8 : bits(1) @ 0b011 @ arrn23 : bits(2) @ 0b1 @ arstep20 : bits(2)
mapping clause encdec16 = T082_mac_x1to0(ax1, unused0) <-> 0b01001101100001 @ ax1 : bits(1) @ unused0 : bits(1)
mapping clause encdec16 = T083_mac1(arprn12, arpstep10, arpstep11, ax8) <-> 0b0101111 @ ax8 : bits(1) @ 0b00101 @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T084_moda4(0b0000, ax12, cond0) <-> 0b011 @ ax12 : bits(1) @ 0b0111 @ 0b0000 @ cond0 : bits(4)
mapping clause encdec16 = T084_moda4(0b0001, ax12, cond0) <-> 0b011 @ ax12 : bits(1) @ 0b0111 @ 0b0001 @ cond0 : bits(4)
mapping clause encdec16 = T084_moda4(0b0010, ax12, cond0) <-> 0b011 @ ax12 : bits(1) @ 0b0111 @ 0b0010 @ cond0 : bits(4)
mapping clause encdec16 = T084_moda4(0b0011, ax12, cond0) <-> 0b011 @ ax12 : bits(1) @ 0b0111 @ 0b0011 @ cond0 : bits(4)
mapping clause encdec16 = T084_moda4(0b0100, ax12, cond0) <-> 0b011 @ ax12 : bits(1) @ 0b0111 @ 0b0100 @ cond0 : bits(4)
mapping clause encdec16 = T084_moda4(0b0101, ax12, cond0) <-> 0b011 @ ax12 : bits(1) @ 0b0111 @ 0b0101 @ cond0 : bits(4)
mapping clause encdec16 = T084_moda4(0b0110, ax12, cond0) <-> 0b011 @ ax12 : bits(1) @ 0b0111 @ 0b0110 @ cond0 : bits(4)
mapping clause encdec16 = T084_moda4(0b1000, ax12, cond0) <-> 0b011 @ ax12 : bits(1) @ 0b0111 @ 0b1000 @ cond0 : bits(4)
mapping clause encdec16 = T084_moda4(0b1001, ax12, cond0) <-> 0b011 @ ax12 : bits(1) @ 0b0111 @ 0b1001 @ cond0 : bits(4)
mapping clause encdec16 = T084_moda4(0b1010, ax12, cond0) <-> 0b011 @ ax12 : bits(1) @ 0b0111 @ 0b1010 @ cond0 : bits(4)
mapping clause encdec16 = T084_moda4(0b1011, ax12, cond0) <-> 0b011 @ ax12 : bits(1) @ 0b0111 @ 0b1011 @ cond0 : bits(4)
mapping clause encdec16 = T084_moda4(0b1100, ax12, cond0) <-> 0b011 @ ax12 : bits(1) @ 0b0111 @ 0b1100 @ cond0 : bits(4)
mapping clause encdec16 = T084_moda4(0b1101, ax12, cond0) <-> 0b011 @ ax12 : bits(1) @ 0b0111 @ 0b1101 @ cond0 : bits(4)
mapping clause encdec16 = T084_moda4(0b1110, ax12, cond0) <-> 0b011 @ ax12 : bits(1) @ 0b0111 @ 0b1110 @ cond0 : bits(4)
mapping clause encdec16 = T084_moda4(0b1111, ax12, cond0) <-> 0b011 @ ax12 : bits(1) @ 0b0111 @ 0b1111 @ cond0 : bits(4)
mapping clause encdec16 = T085_moda3(moda34, bx12, cond0) <-> 0b011 @ bx12 : bits(1) @ 0b11110 @ moda34 : bits(3) @ cond0 : bits(4)
mapping clause encdec16 = T086_pacr1(ax0) <-> 0b110101111100001 @ ax0 : bits(1)
mapping clause encdec16 = T087_clr(ab2, ab0) <-> 0b100011101101 @ ab2 : bits(2) @ ab0 : bits(2)
mapping clause encdec16 = T088_clrr(ab2, ab0) <-> 0b100011011101 @ ab2 : bits(2) @ ab0 : bits(2)
mapping clause encdec16 = T092_bkreprst(arrn20) <-> 0b11011010100111 @ arrn20 : bits(2)
mapping clause encdec16 = T093_bkreprst_memsp(unused0, unused1) <-> 0b01011111010010 @ unused1 : bits(1) @ unused0 : bits(1)
mapping clause encdec16 = T094_bkrepsto(arrn20, unused10) <-> 0b11011 @ unused10 : bits(1) @ 0b10110111 @ arrn20 : bits(2)
mapping clause encdec16 = T095_bkrepsto_memsp(unused0, unused1, unused2) <-> 0b1001010001101 @ unused2 : bits(1) @ unused1 : bits(1) @ unused0 : bits(1)
mapping clause encdec16 = T096_banke(bankflags0) <-> 0b0100101110 @ bankflags0 : bits(6)
mapping clause encdec16 = T097_bankr() <-> 0b1000110011011111
mapping clause encdec16 = T098_bankr(ar0) <-> 0b100011001101110 @ ar0 : bits(1)
mapping clause encdec16 = T099_bankr(ar2, arp0) <-> 0b1000110011010 @ ar2 : bits(1) @ arp0 : bits(2)
mapping clause encdec16 = T100_bankr(arp0) <-> 0b10001100110110 @ arp0 : bits(2)
mapping clause encdec16 = T101_bitrev(rn0) <-> 0b0101111010111 @ rn0 : bits(3)
mapping clause encdec16 = T102_bitrev_dbrv(rn0) <-> 0b1101011111101 @ rn0 : bits(3)
mapping clause encdec16 = T103_bitrev_ebrv(rn0) <-> 0b1101011111100 @ rn0 : bits(3)
mapping clause encdec16 = T105_brr(reladdr74, cond0) <-> 0b01010 @ reladdr74 : bits(7) @ cond0 : bits(4)
mapping clause encdec16 = T106_break_() <-> 0b1101001111000000
mapping clause encdec16 = T108_calla(axl8) <-> 0b1101010 @ axl8 : bits(1) @ 0b10000000
mapping clause encdec16 = T109_calla(ax4) <-> 0b11010011100 @ ax4 : bits(1) @ 0b0001
mapping clause encdec16 = T110_callr(reladdr74, cond0) <-> 0b00010 @ reladdr74 : bits(7) @ cond0 : bits(4)
mapping clause encdec16 = T111_cntx_s() <-> 0b1101001110000000
mapping clause encdec16 = T112_cntx_r() <-> 0b1101001110010000
mapping clause encdec16 = T113_ret(cond0) <-> 0b010001011000 @ cond0 : bits(4)
mapping clause encdec16 = T114_retd() <-> 0b1101011110000000
mapping clause encdec16 = T115_reti(cond0) <-> 0b010001011100 @ cond0 : bits(4)
mapping clause encdec16 = T116_retic(cond0) <-> 0b010001011101 @ cond0 : bits(4)
mapping clause encdec16 = T117_retid() <-> 0b1101011111000000
mapping clause encdec16 = T118_retidc() <-> 0b1101001111000011
mapping clause encdec16 = T119_rets(imm80) <-> 0b00001001 @ imm80 : bits(8)
mapping clause encdec16 = T120_load_ps(imm20) <-> 0b01001101100000 @ imm20 : bits(2)
mapping clause encdec16 = T121_load_stepi(imm7s0) <-> 0b110110111 @ imm7s0 : bits(7)
mapping clause encdec16 = T122_load_stepj(imm7s0) <-> 0b110111111 @ imm7s0 : bits(7)
mapping clause encdec16 = T123_load_page(imm80) <-> 0b00000100 @ imm80 : bits(8)
mapping clause encdec16 = T124_load_modi(imm90) <-> 0b0000001 @ imm90 : bits(9)
mapping clause encdec16 = T125_load_modj(imm90) <-> 0b0000101 @ imm90 : bits(9)
mapping clause encdec16 = T126_load_movpd(imm21, unused0) <-> 0b1101011111011 @ imm21 : bits(2) @ unused0 : bits(1)
mapping clause encdec16 = T127_load_ps01(imm40) <-> 0b000000000001 @ imm40 : bits(4)
mapping clause encdec16 = T129_push(register0) <-> 0b01011110010 @ register0 : bits(5)
mapping clause encdec16 = T130_push(abe1, unused0) <-> 0b1101011111001 @ abe1 : bits(2) @ unused0 : bits(1)
mapping clause encdec16 = T131_push(ararpsttmod0) <-> 0b110100111101 @ ararpsttmod0 : bits(4)
mapping clause encdec16 = T132_push_prpage(unused0, unused1) <-> 0b11010111111111 @ unused1 : bits(1) @ unused0 : bits(1)
mapping clause encdec16 = T133_push(px1, unused0) <-> 0b11010111100011 @ px1 : bits(1) @ unused0 : bits(1)
mapping clause encdec16 = T134_push_r6(unused5) <-> 0b1101010011 @ unused5 : bits(1) @ 0b10111
mapping clause encdec16 = T135_push_repc(unused0, unused1) <-> 0b11010111111110 @ unused1 : bits(1) @ unused0 : bits(1)
mapping clause encdec16 = T136_push_x0(unused5) <-> 0b1101010011 @ unused5 : bits(1) @ 0b10100
mapping clause encdec16 = T137_push_x1(unused5) <-> 0b1101010011 @ unused5 : bits(1) @ 0b10101
mapping clause encdec16 = T138_push_y1(unused5) <-> 0b1101010011 @ unused5 : bits(1) @ 0b10110
mapping clause encdec16 = T139_pusha(ax6, unused0, unused1) <-> 0b010000111 @ ax6 : bits(1) @ 0b0001 @ unused1 : bits(1) @ unused0 : bits(1)
mapping clause encdec16 = T140_pusha(bx1, unused0) <-> 0b11010111100010 @ bx1 : bits(1) @ unused0 : bits(1)
mapping clause encdec16 = T141_pop(register0) <-> 0b01011110011 @ register0 : bits(5)
mapping clause encdec16 = T142_pop(abe0) <-> 0b01000111101101 @ abe0 : bits(2)
mapping clause encdec16 = T143_pop(ararpsttmod8) <-> 0b1000 @ ararpsttmod8 : bits(4) @ 0b11000111
mapping clause encdec16 = T144_pop(bx5, unused0) <-> 0b0000000000 @ bx5 : bits(1) @ 0b0011 @ unused0 : bits(1)
mapping clause encdec16 = T145_pop_prpage(unused0, unused1) <-> 0b11010111111101 @ unused1 : bits(1) @ unused0 : bits(1)
mapping clause encdec16 = T146_pop(px0) <-> 0b110101001001011 @ px0 : bits(1)
mapping clause encdec16 = T147_pop_r6(unused0) <-> 0b000000000010010 @ unused0 : bits(1)
mapping clause encdec16 = T148_pop_repc(unused0, unused1) <-> 0b11010111111100 @ unused1 : bits(1) @ unused0 : bits(1)
mapping clause encdec16 = T149_pop_x0() <-> 0b1101010010010100
mapping clause encdec16 = T150_pop_x1() <-> 0b1101010010010101
mapping clause encdec16 = T151_pop_y1(unused0) <-> 0b000000000000010 @ unused0 : bits(1)
mapping clause encdec16 = T152_popa(ab0) <-> 0b01000111101100 @ ab0 : bits(2)
mapping clause encdec16 = T153_rep(imm80) <-> 0b00001100 @ imm80 : bits(8)
mapping clause encdec16 = T154_rep(register0) <-> 0b00001101000 @ register0 : bits(5)
mapping clause encdec16 = T155_rep_r6(unused0) <-> 0b000000000000001 @ unused0 : bits(1)
mapping clause encdec16 = T156_shfc(ab10, ab5, cond0) <-> 0b1101 @ ab10 : bits(2) @ 0b101 @ ab5 : bits(2) @ 0b0 @ cond0 : bits(4)
mapping clause encdec16 = T157_shfi(ab10, ab7, imm6s0) <-> 0b1001 @ ab10 : bits(2) @ 0b1 @ ab7 : bits(2) @ 0b1 @ imm6s0 : bits(6)
mapping clause encdec16 = T158_tst4b(arrn210, arstep28) <-> 0b1000 @ arrn210 : bits(2) @ arstep28 : bits(2) @ 0b11000001
mapping clause encdec16 = T159_tst4b(arrn22, arstep20, ax4) <-> 0b01000111100 @ ax4 : bits(1) @ arrn22 : bits(2) @ arstep20 : bits(2)
mapping clause encdec16 = T160_tstb(memimm80, imm48) <-> 0b1111 @ imm48 : bits(4) @ memimm80 : bits(8)
mapping clause encdec16 = T161_tstb(rn0, stepzids3, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b001 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T162_tstb(0b00000, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b00000
mapping clause encdec16 = T162_tstb(0b00001, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b00001
mapping clause encdec16 = T162_tstb(0b00010, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b00010
mapping clause encdec16 = T162_tstb(0b00011, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b00011
mapping clause encdec16 = T162_tstb(0b00100, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b00100
mapping clause encdec16 = T162_tstb(0b00101, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b00101
mapping clause encdec16 = T162_tstb(0b00110, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b00110
mapping clause encdec16 = T162_tstb(0b00111, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b00111
mapping clause encdec16 = T162_tstb(0b01000, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b01000
mapping clause encdec16 = T162_tstb(0b01001, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b01001
mapping clause encdec16 = T162_tstb(0b01010, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b01010
mapping clause encdec16 = T162_tstb(0b01011, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b01011
mapping clause encdec16 = T162_tstb(0b01100, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b01100
mapping clause encdec16 = T162_tstb(0b01101, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b01101
mapping clause encdec16 = T162_tstb(0b01110, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b01110
mapping clause encdec16 = T162_tstb(0b01111, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b01111
mapping clause encdec16 = T162_tstb(0b10000, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b10000
mapping clause encdec16 = T162_tstb(0b10001, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b10001
mapping clause encdec16 = T162_tstb(0b10010, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b10010
mapping clause encdec16 = T162_tstb(0b10011, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b10011
mapping clause encdec16 = T162_tstb(0b10100, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b10100
mapping clause encdec16 = T162_tstb(0b10101, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b10101
mapping clause encdec16 = T162_tstb(0b10110, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b10110
mapping clause encdec16 = T162_tstb(0b10111, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b10111
mapping clause encdec16 = T162_tstb(0b11001, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b11001
mapping clause encdec16 = T162_tstb(0b11010, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b11010
mapping clause encdec16 = T162_tstb(0b11011, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b11011
mapping clause encdec16 = T162_tstb(0b11100, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b11100
mapping clause encdec16 = T162_tstb(0b11101, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b11101
mapping clause encdec16 = T162_tstb(0b11110, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b11110
mapping clause encdec16 = T162_tstb(0b11111, imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b000 @ 0b11111
mapping clause encdec16 = T163_tstb_r6(imm48) <-> 0b1001 @ imm48 : bits(4) @ 0b00011000
mapping clause encdec16 = T165_and_(ab2, ab0, ax12) <-> 0b011 @ ax12 : bits(1) @ 0b01110111 @ ab2 : bits(2) @ ab0 : bits(2)
mapping clause encdec16 = T166_dint() <-> 0b0100001111000000
mapping clause encdec16 = T167_eint() <-> 0b0100001110000000
mapping clause encdec16 = T168_exp(bx0) <-> 0b100101000110000 @ bx0 : bits(1)
mapping clause encdec16 = T169_exp(bx0, ax8) <-> 0b1001000 @ ax8 : bits(1) @ 0b0110000 @ bx0 : bits(1)
mapping clause encdec16 = T170_exp(rn0, stepzids3) <-> 0b10011100010 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T171_exp(rn0, stepzids3, ax8) <-> 0b1001100 @ ax8 : bits(1) @ 0b010 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T172_exp(register0) <-> 0b10010100010 @ register0 : bits(5)
mapping clause encdec16 = T173_exp(register0, ax8) <-> 0b1001000 @ ax8 : bits(1) @ 0b010 @ register0 : bits(5)
mapping clause encdec16 = T174_exp_r6() <-> 0b1101011111000001
mapping clause encdec16 = T175_exp_r6(ax4) <-> 0b11010011100 @ ax4 : bits(1) @ 0b0010
mapping clause encdec16 = T176_modr(rn0, stepzids3) <-> 0b00000000100 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T177_modr_dmod(rn0, stepzids3) <-> 0b00000000101 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T178_modr_i2(rn0) <-> 0b0100100110010 @ rn0 : bits(3)
mapping clause encdec16 = T179_modr_i2_dmod(rn0) <-> 0b0100100110011 @ rn0 : bits(3)
mapping clause encdec16 = T180_modr_d2(rn0) <-> 0b0101110110100 @ rn0 : bits(3)
mapping clause encdec16 = T181_modr_d2_dmod(rn0) <-> 0b0101110110101 @ rn0 : bits(3)
mapping clause encdec16 = T182_modr_eemod(arprn210, arpstep20, arpstep25) <-> 0b1101 @ arprn210 : bits(2) @ 0b101 @ arpstep25 : bits(2) @ 0b101 @ arpstep20 : bits(2)
mapping clause encdec16 = T183_modr_edmod(arprn25, arpstep21, arpstep23) <-> 0b000011011 @ arprn25 : bits(2) @ arpstep23 : bits(2) @ arpstep21 : bits(2) @ 0b0
mapping clause encdec16 = T184_modr_demod(arprn28, arpstep20, arpstep23) <-> 0b100001 @ arprn28 : bits(2) @ 0b011 @ arpstep23 : bits(2) @ 0b1 @ arpstep20 : bits(2)
mapping clause encdec16 = T185_modr_ddmod(arprn25, arpstep21, arpstep23) <-> 0b000011011 @ arprn25 : bits(2) @ arpstep23 : bits(2) @ arpstep21 : bits(2) @ 0b1
mapping clause encdec16 = T186_mov(ab10, ab5) <-> 0b1101 @ ab10 : bits(2) @ 0b101 @ ab5 : bits(2) @ 0b10000
mapping clause encdec16 = T187_mov_dvm(abl10) <-> 0b1101 @ abl10 : bits(2) @ 0b1010011000
mapping clause encdec16 = T188_mov_x0(abl10) <-> 0b1101 @ abl10 : bits(2) @ 0b1011011000
mapping clause encdec16 = T189_mov_x1(abl0) <-> 0b11010011100101 @ abl0 : bits(2)
mapping clause encdec16 = T190_mov_y1(abl0) <-> 0b11010011100001 @ abl0 : bits(2)
mapping clause encdec16 = T191_mov(ablh9, memimm80) <-> 0b0011 @ ablh9 : bits(3) @ 0b0 @ memimm80 : bits(8)
mapping clause encdec16 = T194_mov(axl8, memr7imm7s0) <-> 0b1101110 @ axl8 : bits(1) @ 0b1 @ memr7imm7s0 : bits(7)
mapping clause encdec16 = T196_mov(memimm80, ab11) <-> 0b011 @ ab11 : bits(2) @ 0b001 @ memimm80 : bits(8)
mapping clause encdec16 = T197_mov(memimm80, ablh10) <-> 0b011 @ ablh10 : bits(3) @ 0b10 @ memimm80 : bits(8)
mapping clause encdec16 = T198_mov_eu(memimm80, axh12) <-> 0b011 @ axh12 : bits(1) @ 0b0101 @ memimm80 : bits(8)
mapping clause encdec16 = T199_mov(memimm80, rnold10) <-> 0b011 @ rnold10 : bits(3) @ 0b00 @ memimm80 : bits(8)
mapping clause encdec16 = T200_mov_sv(memimm80) <-> 0b01101101 @ memimm80 : bits(8)
mapping clause encdec16 = T201_mov_dvm_to(ab5) <-> 0b110101001 @ ab5 : bits(2) @ 0b10001
mapping clause encdec16 = T202_mov_icr_to(ab5) <-> 0b110101001 @ ab5 : bits(2) @ 0b10010
mapping clause encdec16 = T205_mov_icr(imm50) <-> 0b01001111100 @ imm50 : bits(5)
mapping clause encdec16 = T206_mov(imm8s0, axh12) <-> 0b001 @ axh12 : bits(1) @ 0b0101 @ imm8s0 : bits(8)
mapping clause encdec16 = T207_mov_ext0(imm8s0) <-> 0b00101001 @ imm8s0 : bits(8)
mapping clause encdec16 = T208_mov_ext1(imm8s0) <-> 0b00101101 @ imm8s0 : bits(8)
mapping clause encdec16 = T209_mov_ext2(imm8s0) <-> 0b00111001 @ imm8s0 : bits(8)
mapping clause encdec16 = T210_mov_ext3(imm8s0) <-> 0b00111101 @ imm8s0 : bits(8)
mapping clause encdec16 = T211_mov(imm8s0, rnold10) <-> 0b001 @ rnold10 : bits(3) @ 0b11 @ imm8s0 : bits(8)
mapping clause encdec16 = T212_mov_sv(imm8s0) <-> 0b00000101 @ imm8s0 : bits(8)
mapping clause encdec16 = T213_mov(imm80, axl12) <-> 0b001 @ axl12 : bits(1) @ 0b0001 @ imm80 : bits(8)
mapping clause encdec16 = T215_mov(memr7imm7s0, ax8) <-> 0b1101100 @ ax8 : bits(1) @ 0b1 @ memr7imm7s0 : bits(7)
mapping clause encdec16 = T216_mov(rn0, stepzids3, bx8) <-> 0b1001100 @ bx8 : bits(1) @ 0b110 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T217_mov(rn0, stepzids3, register5) <-> 0b000111 @ register5 : bits(5) @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T218_mov_memsp_to(register0) <-> 0b01000111111 @ register0 : bits(5)
mapping clause encdec16 = T219_mov_mixp_to(register0) <-> 0b01000111110 @ register0 : bits(5)
mapping clause encdec16 = T220_mov(rnold9, memimm80) <-> 0b0010 @ rnold9 : bits(3) @ 0b0 @ memimm80 : bits(8)
mapping clause encdec16 = T221_mov_icr(register0) <-> 0b01001111110 @ register0 : bits(5)
mapping clause encdec16 = T222_mov_mixp(register0) <-> 0b01011110100 @ register0 : bits(5)
mapping clause encdec16 = T223_mov(0b00000, rn0, stepzids3) <-> 0b000110 @ 0b00000 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b00001, rn0, stepzids3) <-> 0b000110 @ 0b00001 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b00010, rn0, stepzids3) <-> 0b000110 @ 0b00010 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b00011, rn0, stepzids3) <-> 0b000110 @ 0b00011 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b00100, rn0, stepzids3) <-> 0b000110 @ 0b00100 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b00101, rn0, stepzids3) <-> 0b000110 @ 0b00101 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b00110, rn0, stepzids3) <-> 0b000110 @ 0b00110 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b00111, rn0, stepzids3) <-> 0b000110 @ 0b00111 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b01000, rn0, stepzids3) <-> 0b000110 @ 0b01000 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b01001, rn0, stepzids3) <-> 0b000110 @ 0b01001 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b01010, rn0, stepzids3) <-> 0b000110 @ 0b01010 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b01011, rn0, stepzids3) <-> 0b000110 @ 0b01011 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b01100, rn0, stepzids3) <-> 0b000110 @ 0b01100 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b01101, rn0, stepzids3) <-> 0b000110 @ 0b01101 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b01110, rn0, stepzids3) <-> 0b000110 @ 0b01110 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b01111, rn0, stepzids3) <-> 0b000110 @ 0b01111 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b10000, rn0, stepzids3) <-> 0b000110 @ 0b10000 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b10001, rn0, stepzids3) <-> 0b000110 @ 0b10001 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b10010, rn0, stepzids3) <-> 0b000110 @ 0b10010 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b10011, rn0, stepzids3) <-> 0b000110 @ 0b10011 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b10100, rn0, stepzids3) <-> 0b000110 @ 0b10100 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b10101, rn0, stepzids3) <-> 0b000110 @ 0b10101 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b10110, rn0, stepzids3) <-> 0b000110 @ 0b10110 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b10111, rn0, stepzids3) <-> 0b000110 @ 0b10111 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b11010, rn0, stepzids3) <-> 0b000110 @ 0b11010 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b11011, rn0, stepzids3) <-> 0b000110 @ 0b11011 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b11100, rn0, stepzids3) <-> 0b000110 @ 0b11100 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b11101, rn0, stepzids3) <-> 0b000110 @ 0b11101 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b11110, rn0, stepzids3) <-> 0b000110 @ 0b11110 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T223_mov(0b11111, rn0, stepzids3) <-> 0b000110 @ 0b11111 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T224_mov(register0, bx5) <-> 0b0101111011 @ bx5 : bits(1) @ register0 : bits(5)
mapping clause encdec16 = T225_mov(0b00000, register5) <-> 0b010110 @ register5 : bits(5) @ 0b00000
mapping clause encdec16 = T225_mov(0b00001, register5) <-> 0b010110 @ register5 : bits(5) @ 0b00001
mapping clause encdec16 = T225_mov(0b00010, register5) <-> 0b010110 @ register5 : bits(5) @ 0b00010
mapping clause encdec16 = T225_mov(0b00011, register5) <-> 0b010110 @ register5 : bits(5) @ 0b00011
mapping clause encdec16 = T225_mov(0b00100, register5) <-> 0b010110 @ register5 : bits(5) @ 0b00100
mapping clause encdec16 = T225_mov(0b00101, register5) <-> 0b010110 @ register5 : bits(5) @ 0b00101
mapping clause encdec16 = T225_mov(0b00110, register5) <-> 0b010110 @ register5 : bits(5) @ 0b00110
mapping clause encdec16 = T225_mov(0b00111, register5) <-> 0b010110 @ register5 : bits(5) @ 0b00111
mapping clause encdec16 = T225_mov(0b01000, register5) <-> 0b010110 @ register5 : bits(5) @ 0b01000
mapping clause encdec16 = T225_mov(0b01001, register5) <-> 0b010110 @ register5 : bits(5) @ 0b01001
mapping clause encdec16 = T225_mov(0b01010, register5) <-> 0b010110 @ register5 : bits(5) @ 0b01010
mapping clause encdec16 = T225_mov(0b01011, register5) <-> 0b010110 @ register5 : bits(5) @ 0b01011
mapping clause encdec16 = T225_mov(0b01100, register5) <-> 0b010110 @ register5 : bits(5) @ 0b01100
mapping clause encdec16 = T225_mov(0b01101, register5) <-> 0b010110 @ register5 : bits(5) @ 0b01101
mapping clause encdec16 = T225_mov(0b01110, register5) <-> 0b010110 @ register5 : bits(5) @ 0b01110
mapping clause encdec16 = T225_mov(0b01111, register5) <-> 0b010110 @ register5 : bits(5) @ 0b01111
mapping clause encdec16 = T225_mov(0b10000, register5) <-> 0b010110 @ register5 : bits(5) @ 0b10000
mapping clause encdec16 = T225_mov(0b10001, register5) <-> 0b010110 @ register5 : bits(5) @ 0b10001
mapping clause encdec16 = T225_mov(0b10010, register5) <-> 0b010110 @ register5 : bits(5) @ 0b10010
mapping clause encdec16 = T225_mov(0b10011, register5) <-> 0b010110 @ register5 : bits(5) @ 0b10011
mapping clause encdec16 = T225_mov(0b10100, register5) <-> 0b010110 @ register5 : bits(5) @ 0b10100
mapping clause encdec16 = T225_mov(0b10101, register5) <-> 0b010110 @ register5 : bits(5) @ 0b10101
mapping clause encdec16 = T225_mov(0b10110, register5) <-> 0b010110 @ register5 : bits(5) @ 0b10110
mapping clause encdec16 = T225_mov(0b10111, register5) <-> 0b010110 @ register5 : bits(5) @ 0b10111
mapping clause encdec16 = T225_mov(0b11010, register5) <-> 0b010110 @ register5 : bits(5) @ 0b11010
mapping clause encdec16 = T225_mov(0b11011, register5) <-> 0b010110 @ register5 : bits(5) @ 0b11011
mapping clause encdec16 = T225_mov(0b11100, register5) <-> 0b010110 @ register5 : bits(5) @ 0b11100
mapping clause encdec16 = T225_mov(0b11101, register5) <-> 0b010110 @ register5 : bits(5) @ 0b11101
mapping clause encdec16 = T225_mov(0b11110, register5) <-> 0b010110 @ register5 : bits(5) @ 0b11110
mapping clause encdec16 = T225_mov(0b11111, register5) <-> 0b010110 @ register5 : bits(5) @ 0b11111
mapping clause encdec16 = T226_mov_repc_to(ab5) <-> 0b110101001 @ ab5 : bits(2) @ 0b10000
mapping clause encdec16 = T227_mov_sv_to(memimm80) <-> 0b01111101 @ memimm80 : bits(8)
mapping clause encdec16 = T228_mov_x0_to(ab5) <-> 0b110101001 @ ab5 : bits(2) @ 0b10011
mapping clause encdec16 = T229_mov_x1_to(ab4) <-> 0b0100100111 @ ab4 : bits(2) @ 0b0001
mapping clause encdec16 = T230_mov_y1_to(ab10) <-> 0b1101 @ ab10 : bits(2) @ 0b1010011001
mapping clause encdec16 = T237_mov_prpage(imm40) <-> 0b010111011101 @ imm40 : bits(4)
mapping clause encdec16 = T238_movd(r01230, stepzids3, r452, stepzids5) <-> 0b010111111 @ stepzids5 : bits(2) @ stepzids3 : bits(2) @ r452 : bits(1) @ r01230 : bits(2)
mapping clause encdec16 = T239_movp(axl5, register0) <-> 0b0000000001 @ axl5 : bits(1) @ register0 : bits(5)
mapping clause encdec16 = T240_movp(ax5, register0) <-> 0b0000110101 @ ax5 : bits(1) @ register0 : bits(5)
mapping clause encdec16 = T241_movp(rn0, stepzids3, r01235, stepzids7) <-> 0b0000011 @ stepzids7 : bits(2) @ r01235 : bits(2) @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T242_movpdw(ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b10011001
mapping clause encdec16 = T243_mov_a0h_stepi0() <-> 0b1101010010011011
mapping clause encdec16 = T244_mov_a0h_stepj0() <-> 0b1101010110011011
mapping clause encdec16 = T245_mov_stepi0_a0h() <-> 0b1101010010000010
mapping clause encdec16 = T246_mov_stepj0_a0h() <-> 0b1101010110000010
mapping clause encdec16 = T247_mov_prpage(abl0) <-> 0b10010001011001 @ abl0 : bits(2)
mapping clause encdec16 = T248_mov_repc(abl0) <-> 0b10010000011001 @ abl0 : bits(2)
mapping clause encdec16 = T249_mov(abl3, ararp0) <-> 0b10010101010 @ abl3 : bits(2) @ ararp0 : bits(3)
mapping clause encdec16 = T250_mov(abl3, sttmod0) <-> 0b10011100011 @ abl3 : bits(2) @ sttmod0 : bits(3)
mapping clause encdec16 = T251_mov_prpage_to(abl0) <-> 0b01011110101100 @ abl0 : bits(2)
mapping clause encdec16 = T252_mov_repc_to(abl10) <-> 0b1101 @ abl10 : bits(2) @ 0b1011011001
mapping clause encdec16 = T253_mov(ararp0, abl3) <-> 0b10010101011 @ abl3 : bits(2) @ ararp0 : bits(3)
mapping clause encdec16 = T254_mov(sttmod0, abl10) <-> 0b1101 @ abl10 : bits(2) @ 0b1011111 @ sttmod0 : bits(3)
mapping clause encdec16 = T255_mov_repc_to(arrn11, arstep10) <-> 0b11010111110100 @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T256_mov(ararp0, arrn18, arstep15) <-> 0b1101010 @ arrn18 : bits(1) @ 0b10 @ arstep15 : bits(1) @ 0b01 @ ararp0 : bits(3)
mapping clause encdec16 = T257_mov(sttmod0, arrn14, arstep13) <-> 0b01001001101 @ arrn14 : bits(1) @ arstep13 : bits(1) @ sttmod0 : bits(3)
mapping clause encdec16 = T258_mov_repc(arrn11, arstep10) <-> 0b11010111110101 @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T259_mov(arrn14, arstep13, ararp8) <-> 0b10000 @ ararp8 : bits(3) @ 0b011 @ arrn14 : bits(1) @ arstep13 : bits(1) @ 0b010
mapping clause encdec16 = T260_mov(arrn14, arstep13, sttmod8) <-> 0b10000 @ sttmod8 : bits(3) @ 0b011 @ arrn14 : bits(1) @ arstep13 : bits(1) @ 0b011
mapping clause encdec16 = T265_mov_pc(ax8) <-> 0b1000100 @ ax8 : bits(1) @ 0b01101011
mapping clause encdec16 = T266_mov_pc(bx8) <-> 0b1000100 @ bx8 : bits(1) @ 0b01100011
mapping clause encdec16 = T267_mov_mixp_to(bx3) <-> 0b100010100111 @ bx3 : bits(1) @ 0b011
mapping clause encdec16 = T268_mov_mixp_r6() <-> 0b0100001110000001
mapping clause encdec16 = T269_mov_p0h_to(bx0) <-> 0b010000111000001 @ bx0 : bits(1)
mapping clause encdec16 = T270_mov_p0h_r6() <-> 0b1101001111000010
mapping clause encdec16 = T271_mov_p0h_to(register0) <-> 0b01001011011 @ register0 : bits(5)
mapping clause encdec16 = T272_mov_p0(ab0) <-> 0b10001111110101 @ ab0 : bits(2)
mapping clause encdec16 = T273_mov_p1_to(ab0) <-> 0b10001111110110 @ ab0 : bits(2)
mapping clause encdec16 = T274_mov2(px1, arrn28, arstep22) <-> 0b100010 @ arrn28 : bits(2) @ 0b1101 @ arstep22 : bits(2) @ px1 : bits(1) @ 0b0
mapping clause encdec16 = T275_mov2s(px1, arrn28, arstep22) <-> 0b100010 @ arrn28 : bits(2) @ 0b1101 @ arstep22 : bits(2) @ px1 : bits(1) @ 0b1
mapping clause encdec16 = T276_mov2(arrn210, arstep25, px0) <-> 0b1101 @ arrn210 : bits(2) @ 0b101 @ arstep25 : bits(2) @ 0b1001 @ px0 : bits(1)
mapping clause encdec16 = T277_mova(ab4, arrn22, arstep20) <-> 0b0100110111 @ ab4 : bits(2) @ arrn22 : bits(2) @ arstep20 : bits(2)
mapping clause encdec16 = T278_mova(arrn22, arstep20, ab4) <-> 0b0100101111 @ ab4 : bits(2) @ arrn22 : bits(2) @ arstep20 : bits(2)
mapping clause encdec16 = T279_mov_r6_to(bx8) <-> 0b1101010 @ bx8 : bits(1) @ 0b10000001
mapping clause encdec16 = T280_mov_r6_mixp() <-> 0b0100001111000001
mapping clause encdec16 = T281_mov_r6_to(register0) <-> 0b01011111000 @ register0 : bits(5)
mapping clause encdec16 = T282_mov_r6(register0) <-> 0b01011111011 @ register0 : bits(5)
mapping clause encdec16 = T283_mov_memsp_r6(unused0, unused1, unused10) <-> 0b11010 @ unused10 : bits(1) @ 0b10100111 @ unused1 : bits(1) @ unused0 : bits(1)
mapping clause encdec16 = T284_mov_r6_to(rn0, stepzids3) <-> 0b00011011000 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T285_mov_r6(rn0, stepzids3) <-> 0b00011011001 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T286_movs(memimm80, ab11) <-> 0b011 @ ab11 : bits(2) @ 0b011 @ memimm80 : bits(8)
mapping clause encdec16 = T287_movs(rn0, stepzids3, ab5) <-> 0b000000011 @ ab5 : bits(2) @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T288_movs(register0, ab5) <-> 0b000000010 @ ab5 : bits(2) @ register0 : bits(5)
mapping clause encdec16 = T289_movs_r6_to(ax0) <-> 0b010111110100001 @ ax0 : bits(1)
mapping clause encdec16 = T290_movsi(rnold9, ab5, imm5s0) <-> 0b0100 @ rnold9 : bits(3) @ 0b01 @ ab5 : bits(2) @ imm5s0 : bits(5)
mapping clause encdec16 = T291_mov2_axh_m_y0_m(axh6, arrn22, arstep20) <-> 0b010000111 @ axh6 : bits(1) @ 0b01 @ arrn22 : bits(2) @ arstep20 : bits(2)
mapping clause encdec16 = T292_mov2_ax_mij(ab3, arprn12, arpstep10, arpstep11) <-> 0b01000011101 @ ab3 : bits(2) @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T293_mov2_ax_mji(ab3, arprn12, arpstep10, arpstep11) <-> 0b01000011111 @ ab3 : bits(2) @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T294_mov2_mij_ax(arprn19, arpstep10, arpstep18, ab10) <-> 0b1000 @ ab10 : bits(2) @ arprn19 : bits(1) @ arpstep18 : bits(1) @ 0b1100010 @ arpstep10 : bits(1)
mapping clause encdec16 = T295_mov2_mji_ax(arprn15, arpstep10, arpstep11, ab2) <-> 0b1101010011 @ arprn15 : bits(1) @ 0b0 @ ab2 : bits(2) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T296_mov2_abh_m(abh4, abh2, arrn11, arstep10) <-> 0b1001110101 @ abh4 : bits(2) @ abh2 : bits(2) @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T297_exchange_iaj(axh4, arprn28, arpstep20, arpstep22) <-> 0b100011 @ arprn28 : bits(2) @ 0b011 @ axh4 : bits(1) @ arpstep22 : bits(2) @ arpstep20 : bits(2)
mapping clause encdec16 = T298_exchange_riaj(axh6, arprn24, arpstep20, arpstep22) <-> 0b011111111 @ axh6 : bits(1) @ arprn24 : bits(2) @ arpstep22 : bits(2) @ arpstep20 : bits(2)
mapping clause encdec16 = T299_exchange_jai(axh6, arprn24, arpstep20, arpstep22) <-> 0b010010010 @ axh6 : bits(1) @ arprn24 : bits(2) @ arpstep22 : bits(2) @ arpstep20 : bits(2)
mapping clause encdec16 = T300_exchange_rjai(axh6, arprn24, arpstep20, arpstep22) <-> 0b010010000 @ axh6 : bits(1) @ arprn24 : bits(2) @ arpstep22 : bits(2) @ arpstep20 : bits(2)
mapping clause encdec16 = T301_movr(arrn23, arstep20, abh8) <-> 0b100010 @ abh8 : bits(2) @ 0b011 @ arrn23 : bits(2) @ 0b1 @ arstep20 : bits(2)
mapping clause encdec16 = T302_movr(rn0, stepzids3, ax8) <-> 0b1001110 @ ax8 : bits(1) @ 0b111 @ stepzids3 : bits(2) @ rn0 : bits(3)
mapping clause encdec16 = T303_movr(register0, ax8) <-> 0b1001110 @ ax8 : bits(1) @ 0b110 @ register0 : bits(5)
mapping clause encdec16 = T304_movr(bx1, ax0) <-> 0b01011101111101 @ bx1 : bits(1) @ ax0 : bits(1)
mapping clause encdec16 = T305_movr_r6_to(ax3) <-> 0b100010010110 @ ax3 : bits(1) @ 0b001
mapping clause encdec16 = T306_lim(ax5, ax4) <-> 0b0100100111 @ ax5 : bits(1) @ ax4 : bits(1) @ 0b0000
mapping clause encdec16 = T307_vtrclr0() <-> 0b0101111101000101
mapping clause encdec16 = T308_vtrclr1() <-> 0b0101111101000110
mapping clause encdec16 = T309_vtrclr() <-> 0b0101111101000111
mapping clause encdec16 = T310_vtrmov0(axl0) <-> 0b110100101001101 @ axl0 : bits(1)
mapping clause encdec16 = T311_vtrmov1(axl0) <-> 0b110101101001101 @ axl0 : bits(1)
mapping clause encdec16 = T312_vtrmov(axl4) <-> 0b11010011100 @ axl4 : bits(1) @ 0b0011
mapping clause encdec16 = T313_vtrshr() <-> 0b1101011110000001
mapping clause encdec16 = T314_clrp0() <-> 0b0101110111111110
mapping clause encdec16 = T315_clrp1() <-> 0b0101110111111101
mapping clause encdec16 = T316_clrp() <-> 0b0101110111111111
mapping clause encdec16 = T317_max_ge(ax8, stepzids3) <-> 0b1000010 @ ax8 : bits(1) @ 0b011 @ stepzids3 : bits(2) @ 0b000
mapping clause encdec16 = T318_max_gt(ax8, stepzids3) <-> 0b1000011 @ ax8 : bits(1) @ 0b011 @ stepzids3 : bits(2) @ 0b000
mapping clause encdec16 = T319_min_le(ax8, stepzids3) <-> 0b1000100 @ ax8 : bits(1) @ 0b011 @ stepzids3 : bits(2) @ 0b000
mapping clause encdec16 = T320_min_lt(ax8, stepzids3) <-> 0b1000101 @ ax8 : bits(1) @ 0b011 @ stepzids3 : bits(2) @ 0b000
mapping clause encdec16 = T321_max_ge_r0(ax8, stepzids3) <-> 0b1000000 @ ax8 : bits(1) @ 0b011 @ stepzids3 : bits(2) @ 0b000
mapping clause encdec16 = T322_max_gt_r0(ax8, stepzids3) <-> 0b1000001 @ ax8 : bits(1) @ 0b011 @ stepzids3 : bits(2) @ 0b000
mapping clause encdec16 = T323_min_le_r0(ax3, stepzids0) <-> 0b010001111010 @ ax3 : bits(1) @ 0b0 @ stepzids0 : bits(2)
mapping clause encdec16 = T324_min_lt_r0(ax3, stepzids0) <-> 0b010001111010 @ ax3 : bits(1) @ 0b1 @ stepzids0 : bits(2)
mapping clause encdec16 = T325_divs(memimm80, ax8) <-> 0b0000111 @ ax8 : bits(1) @ memimm80 : bits(8)
mapping clause encdec16 = T326_sqr_sqr_add3(ab2, ab0) <-> 0b110101111001 @ ab2 : bits(2) @ ab0 : bits(2)
mapping clause encdec16 = T327_sqr_sqr_add3(arrn24, arstep22, ab0) <-> 0b0100101100 @ arrn24 : bits(2) @ arstep22 : bits(2) @ ab0 : bits(2)
mapping clause encdec16 = T328_sqr_mpysu_add3a(ab4, ab0) <-> 0b0100100111 @ ab4 : bits(2) @ 0b01 @ ab0 : bits(2)
mapping clause encdec16 = T329_cmp(ax1, bx0) <-> 0b01001101100011 @ ax1 : bits(1) @ bx0 : bits(1)
mapping clause encdec16 = T330_cmp_b0_b1() <-> 0b1101010010000011
mapping clause encdec16 = T331_cmp_b1_b0() <-> 0b1101010110000011
mapping clause encdec16 = T332_cmp(bx10, ax0) <-> 0b11011 @ bx10 : bits(1) @ 0b101001101 @ ax0 : bits(1)
mapping clause encdec16 = T333_cmp_p1_to(ax4) <-> 0b10001011011 @ ax4 : bits(1) @ 0b0011
mapping clause encdec16 = T334_max2_vtr(ax8) <-> 0b0101111 @ ax8 : bits(1) @ 0b00100001
mapping clause encdec16 = T335_min2_vtr(ax0) <-> 0b010000111100001 @ ax0 : bits(1)
mapping clause encdec16 = T336_max2_vtr(ax1, bx0) <-> 0b11010111100001 @ ax1 : bits(1) @ bx0 : bits(1)
mapping clause encdec16 = T337_min2_vtr(ax8, bx0) <-> 0b1101010 @ ax8 : bits(1) @ 0b1011101 @ bx0 : bits(1)
mapping clause encdec16 = T338_max2_vtr_movl(ax3, bx4, arrn11, arstep10) <-> 0b01001010010 @ bx4 : bits(1) @ ax3 : bits(1) @ 0b0 @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T339_max2_vtr_movh(ax3, bx4, arrn11, arstep10) <-> 0b01001010010 @ bx4 : bits(1) @ ax3 : bits(1) @ 0b1 @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T340_max2_vtr_movl(bx4, ax3, arrn11, arstep10) <-> 0b01001010011 @ bx4 : bits(1) @ ax3 : bits(1) @ 0b0 @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T341_max2_vtr_movh(bx4, ax3, arrn11, arstep10) <-> 0b01001010011 @ bx4 : bits(1) @ ax3 : bits(1) @ 0b1 @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T342_min2_vtr_movl(ax3, bx4, arrn11, arstep10) <-> 0b01001010000 @ bx4 : bits(1) @ ax3 : bits(1) @ 0b0 @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T343_min2_vtr_movh(ax3, bx4, arrn11, arstep10) <-> 0b01001010000 @ bx4 : bits(1) @ ax3 : bits(1) @ 0b1 @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T344_min2_vtr_movl(bx4, ax3, arrn11, arstep10) <-> 0b01001010001 @ bx4 : bits(1) @ ax3 : bits(1) @ 0b0 @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T345_min2_vtr_movh(bx4, ax3, arrn11, arstep10) <-> 0b01001010001 @ bx4 : bits(1) @ ax3 : bits(1) @ 0b1 @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T346_max2_vtr_movij(ax6, bx5, arprn12, arpstep10, arpstep11) <-> 0b110101011 @ ax6 : bits(1) @ bx5 : bits(1) @ 0b10 @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T347_max2_vtr_movji(ax4, bx3, arprn12, arpstep10, arpstep11) <-> 0b01000101101 @ ax4 : bits(1) @ bx3 : bits(1) @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T348_min2_vtr_movij(ax11, bx10, arprn12, arpstep10, arpstep11) <-> 0b1101 @ ax11 : bits(1) @ bx10 : bits(1) @ 0b1010111 @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T349_min2_vtr_movji(ax4, bx3, arprn12, arpstep10, arpstep11) <-> 0b01000101111 @ ax4 : bits(1) @ bx3 : bits(1) @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T350_mov_sv_app(arrn13, arstep12, bx0) <-> 0b010010110100 @ arrn13 : bits(1) @ arstep12 : bits(1) @ 0b0 @ bx0 : bits(1)
mapping clause encdec16 = T351_mov_sv_app(arrn14, arstep1alt3, bx2) <-> 0b10011001011 @ arrn14 : bits(1) @ arstep1alt3 : bits(1) @ bx2 : bits(1) @ 0b00
mapping clause encdec16 = T352_mov_sv_app(arrn13, arstep12, bx0) <-> 0b010010110100 @ arrn13 : bits(1) @ arstep12 : bits(1) @ 0b1 @ bx0 : bits(1)
mapping clause encdec16 = T353_mov_sv_app(arrn14, arstep1alt3, bx2) <-> 0b10011001111 @ arrn14 : bits(1) @ arstep1alt3 : bits(1) @ bx2 : bits(1) @ 0b00
mapping clause encdec16 = T354_mov_sv_app(arrn11, arstep10) <-> 0b01011111010011 @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T355_mov_sv_app(arrn18, arstep13) <-> 0b1000100 @ arrn18 : bits(1) @ 0b0111 @ arstep13 : bits(1) @ 0b011
mapping clause encdec16 = T356_mov_sv_app(arrn14, arstep1alt3, bx2) <-> 0b10011000011 @ arrn14 : bits(1) @ arstep1alt3 : bits(1) @ bx2 : bits(1) @ 0b00
mapping clause encdec16 = T357_mov_sv_app(arrn11, arstep10) <-> 0b11011110100111 @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T358_mov_sv_app(arrn11, arstep10) <-> 0b11010100101101 @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T359_mov_sv_app(arrn14, arstep1alt3, bx2) <-> 0b10011000111 @ arrn14 : bits(1) @ arstep1alt3 : bits(1) @ bx2 : bits(1) @ 0b00
mapping clause encdec16 = T360_cbs(axh0, cbscond8) <-> 0b1001000 @ cbscond8 : bits(1) @ 0b0110100 @ axh0 : bits(1)
mapping clause encdec16 = T361_cbs(axh8, bxh5, cbscond0) <-> 0b1101010 @ axh8 : bits(1) @ 0b10 @ bxh5 : bits(1) @ 0b1111 @ cbscond0 : bits(1)
mapping clause encdec16 = T362_cbs(arprn12, arpstep10, arpstep11, cbscond3) <-> 0b110101011100 @ cbscond3 : bits(1) @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T363_mma(ax1) <-> 0b01001101100010 @ ax1 : bits(1) @ 0b0
mapping clause encdec16 = T364_mma(bx5) <-> 0b1101010010 @ bx5 : bits(1) @ 0b11101
mapping clause encdec16 = T365_mma(ab0) <-> 0b01011110001001 @ ab0 : bits(2)
mapping clause encdec16 = T366_mma(ab8) <-> 0b100000 @ ab8 : bits(2) @ 0b01100001
mapping clause encdec16 = T367_mma(ab8) <-> 0b100000 @ ab8 : bits(2) @ 0b01110001
mapping clause encdec16 = T368_mma(ab8) <-> 0b100001 @ ab8 : bits(2) @ 0b01100001
mapping clause encdec16 = T369_mma(ab8) <-> 0b100001 @ ab8 : bits(2) @ 0b01110001
mapping clause encdec16 = T370_mma(ab0) <-> 0b11010100100001 @ ab0 : bits(2)
mapping clause encdec16 = T371_mma(ab0) <-> 0b11010100101000 @ ab0 : bits(2)
mapping clause encdec16 = T372_mma(ax1) <-> 0b01001101100010 @ ax1 : bits(1) @ 0b1
mapping clause encdec16 = T373_mma(bx5) <-> 0b1101010110 @ bx5 : bits(1) @ 0b11101
mapping clause encdec16 = T374_mma(ab0) <-> 0b01011111001001 @ ab0 : bits(2)
mapping clause encdec16 = T375_mma(ab8) <-> 0b100000 @ ab8 : bits(2) @ 0b01101001
mapping clause encdec16 = T376_mma(ab8) <-> 0b100000 @ ab8 : bits(2) @ 0b01111001
mapping clause encdec16 = T377_mma(ab8) <-> 0b100001 @ ab8 : bits(2) @ 0b01101001
mapping clause encdec16 = T378_mma(ab8) <-> 0b100001 @ ab8 : bits(2) @ 0b01111001
mapping clause encdec16 = T379_mma(ab0) <-> 0b11010101100001 @ ab0 : bits(2)
mapping clause encdec16 = T380_mma(ab0) <-> 0b11010101101000 @ ab0 : bits(2)
mapping clause encdec16 = T381_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001010 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b000
mapping clause encdec16 = T382_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001010 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b001
mapping clause encdec16 = T383_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001010 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b010
mapping clause encdec16 = T384_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001010 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b011
mapping clause encdec16 = T385_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001010 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b100
mapping clause encdec16 = T386_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001010 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b101
mapping clause encdec16 = T387_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001010 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b110
mapping clause encdec16 = T388_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001010 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b111
mapping clause encdec16 = T389_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001011 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b000
mapping clause encdec16 = T390_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001011 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b001
mapping clause encdec16 = T391_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001011 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b010
mapping clause encdec16 = T392_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001011 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b011
mapping clause encdec16 = T393_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001011 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b100
mapping clause encdec16 = T394_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001011 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b101
mapping clause encdec16 = T395_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001011 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b110
mapping clause encdec16 = T396_mma(arprn15, arpstep13, arpstep14, ab6) <-> 0b11001011 @ ab6 : bits(2) @ arprn15 : bits(1) @ arpstep14 : bits(1) @ arpstep13 : bits(1) @ 0b111
mapping clause encdec16 = T397_mma(arprn13, arpstep11, arpstep12, ax0) <-> 0b000011010011 @ arprn13 : bits(1) @ arpstep12 : bits(1) @ arpstep11 : bits(1) @ ax0 : bits(1)
mapping clause encdec16 = T398_mma(arprn13, arpstep11, arpstep12, ax0) <-> 0b000011010010 @ arprn13 : bits(1) @ arpstep12 : bits(1) @ arpstep11 : bits(1) @ ax0 : bits(1)
mapping clause encdec16 = T399_mma(arprn13, arpstep11, arpstep12, ax0) <-> 0b010010110101 @ arprn13 : bits(1) @ arpstep12 : bits(1) @ arpstep11 : bits(1) @ ax0 : bits(1)
mapping clause encdec16 = T400_mma(arprn14, arpstep12, arpstep13, ax8) <-> 0b1001100 @ ax8 : bits(1) @ 0b011 @ arprn14 : bits(1) @ arpstep13 : bits(1) @ arpstep12 : bits(1) @ 0b01
mapping clause encdec16 = T401_mma(arprn14, arpstep12, arpstep13, ax8) <-> 0b1001100 @ ax8 : bits(1) @ 0b011 @ arprn14 : bits(1) @ arpstep13 : bits(1) @ arpstep12 : bits(1) @ 0b10
mapping clause encdec16 = T402_mma(arprn14, arpstep12, arpstep13, ax8) <-> 0b1001100 @ ax8 : bits(1) @ 0b011 @ arprn14 : bits(1) @ arpstep13 : bits(1) @ arpstep12 : bits(1) @ 0b11
mapping clause encdec16 = T403_mma(arprn14, arpstep12, arpstep13, ax8) <-> 0b1001100 @ ax8 : bits(1) @ 0b111 @ arprn14 : bits(1) @ arpstep13 : bits(1) @ arpstep12 : bits(1) @ 0b01
mapping clause encdec16 = T404_mma(arprn14, arpstep12, arpstep13, ax8) <-> 0b1001100 @ ax8 : bits(1) @ 0b111 @ arprn14 : bits(1) @ arpstep13 : bits(1) @ arpstep12 : bits(1) @ 0b10
mapping clause encdec16 = T405_mma(arprn14, arpstep12, arpstep13, ax8) <-> 0b1001100 @ ax8 : bits(1) @ 0b111 @ arprn14 : bits(1) @ arpstep13 : bits(1) @ arpstep12 : bits(1) @ 0b11
mapping clause encdec16 = T406_mma(arprn12, arpstep10, arpstep11, ab10) <-> 0b1000 @ ab10 : bits(2) @ 0b0011001 @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T407_mma(arprn12, arpstep10, arpstep11, ab10) <-> 0b1000 @ ab10 : bits(2) @ 0b0111001 @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T408_mma(arprn12, arpstep10, arpstep11, ab10) <-> 0b1000 @ ab10 : bits(2) @ 0b1011001 @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T409_mma(arprn12, arpstep10, arpstep11, ab10) <-> 0b1000 @ ab10 : bits(2) @ 0b1111001 @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T410_mma(arprn10, arpstep18, arpstep19, ab10) <-> 0b1000 @ ab10 : bits(2) @ arpstep19 : bits(1) @ arpstep18 : bits(1) @ 0b1100001 @ arprn10 : bits(1)
mapping clause encdec16 = T411_mma(arprn12, arpstep10, arpstep11, ab4) <-> 0b0100100111 @ ab4 : bits(2) @ 0b1 @ arprn12 : bits(1) @ arpstep11 : bits(1) @ arpstep10 : bits(1)
mapping clause encdec16 = T412_mma(arprn13, arpstep11, arpstep12, ab4) <-> 0b0000000011 @ ab4 : bits(2) @ arprn13 : bits(1) @ arpstep12 : bits(1) @ arpstep11 : bits(1) @ 0b0
mapping clause encdec16 = T413_mma(arprn13, arpstep11, arpstep12, ab4) <-> 0b0000000011 @ ab4 : bits(2) @ arprn13 : bits(1) @ arpstep12 : bits(1) @ arpstep11 : bits(1) @ 0b1
mapping clause encdec16 = T414_mma(arprn13, arpstep11, arpstep12, ax4) <-> 0b11010111101 @ ax4 : bits(1) @ arprn13 : bits(1) @ arpstep12 : bits(1) @ arpstep11 : bits(1) @ 0b0
mapping clause encdec16 = T415_mma(arprn13, arpstep11, arpstep12, ax4) <-> 0b11010111101 @ ax4 : bits(1) @ arprn13 : bits(1) @ arpstep12 : bits(1) @ arpstep11 : bits(1) @ 0b1
mapping clause encdec16 = T416_mma(arprn24, arpstep20, arpstep22, ab6) <-> 0b11001000 @ ab6 : bits(2) @ arprn24 : bits(2) @ arpstep22 : bits(2) @ arpstep20 : bits(2)
mapping clause encdec16 = T417_mma(arprn24, arpstep20, arpstep22, ab6) <-> 0b11001001 @ ab6 : bits(2) @ arprn24 : bits(2) @ arpstep22 : bits(2) @ arpstep20 : bits(2)
mapping clause encdec16 = T418_mma_mx_xy(arrn11, arstep10, ax3) <-> 0b110101011110 @ ax3 : bits(1) @ 0b0 @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T419_mma_mx_xy(arrn11, arstep10, ax3) <-> 0b110101011110 @ ax3 : bits(1) @ 0b1 @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T420_mma_xy_mx(arrn14, arstep13, ax8) <-> 0b1000100 @ ax8 : bits(1) @ 0b011 @ arrn14 : bits(1) @ arstep13 : bits(1) @ 0b010
mapping clause encdec16 = T421_mma_xy_mx(arrn14, arstep13, ax8) <-> 0b1000101 @ ax8 : bits(1) @ 0b011 @ arrn14 : bits(1) @ arstep13 : bits(1) @ 0b010
mapping clause encdec16 = T422_mma_my_my(arrn13, arstep12, ax4) <-> 0b01001101101 @ ax4 : bits(1) @ arrn13 : bits(1) @ arstep12 : bits(1) @ 0b00
mapping clause encdec16 = T423_mma_my_my(arrn13, arstep12, ax4) <-> 0b01001101101 @ ax4 : bits(1) @ arrn13 : bits(1) @ arstep12 : bits(1) @ 0b01
mapping clause encdec16 = T424_mma_my_my(arrn13, arstep12, ax4) <-> 0b01001101101 @ ax4 : bits(1) @ arrn13 : bits(1) @ arstep12 : bits(1) @ 0b10
mapping clause encdec16 = T425_mma_my_my(arrn13, arstep12, ax4) <-> 0b01001101101 @ ax4 : bits(1) @ arrn13 : bits(1) @ arstep12 : bits(1) @ 0b11
mapping clause encdec16 = T426_mma_my_my(arrn14, arstep13, ax8) <-> 0b1001010 @ ax8 : bits(1) @ 0b111 @ arrn14 : bits(1) @ arstep13 : bits(1) @ 0b000
mapping clause encdec16 = T427_mma_my_my(arrn14, arstep13, ax8) <-> 0b1001010 @ ax8 : bits(1) @ 0b111 @ arrn14 : bits(1) @ arstep13 : bits(1) @ 0b001
mapping clause encdec16 = T428_mma_my_my(arrn14, arstep13, ax8) <-> 0b1001010 @ ax8 : bits(1) @ 0b111 @ arrn14 : bits(1) @ arstep13 : bits(1) @ 0b010
mapping clause encdec16 = T429_mma_my_my(arrn14, arstep13, ax8) <-> 0b1001010 @ ax8 : bits(1) @ 0b111 @ arrn14 : bits(1) @ arstep13 : bits(1) @ 0b011
mapping clause encdec16 = T430_mma_my_my(arrn14, arstep13, ax8) <-> 0b1001010 @ ax8 : bits(1) @ 0b111 @ arrn14 : bits(1) @ arstep13 : bits(1) @ 0b100
mapping clause encdec16 = T431_mma_my_my(arrn14, arstep13, ax8) <-> 0b1001010 @ ax8 : bits(1) @ 0b111 @ arrn14 : bits(1) @ arstep13 : bits(1) @ 0b101
mapping clause encdec16 = T432_mma_my_my(arrn14, arstep13, ax8) <-> 0b1001010 @ ax8 : bits(1) @ 0b111 @ arrn14 : bits(1) @ arstep13 : bits(1) @ 0b110
mapping clause encdec16 = T433_mma_my_my(arrn14, arstep13, ax8) <-> 0b1001010 @ ax8 : bits(1) @ 0b111 @ arrn14 : bits(1) @ arstep13 : bits(1) @ 0b111
mapping clause encdec16 = T434_mma_mov(axh6, bxh2, arrn11, arstep10, ab3) <-> 0b010011111 @ axh6 : bits(1) @ 0b1 @ ab3 : bits(2) @ bxh2 : bits(1) @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T435_mma_mov(axh6, bxh2, arrn11, arstep10, ab3) <-> 0b110100111 @ axh6 : bits(1) @ 0b1 @ ab3 : bits(2) @ bxh2 : bits(1) @ arrn11 : bits(1) @ arstep10 : bits(1)
mapping clause encdec16 = T436_mma_mov(axh9, bxh8, arrn13, arstep12, ax10) <-> 0b10000 @ ax10 : bits(1) @ axh9 : bits(1) @ bxh8 : bits(1) @ 0b1101 @ arrn13 : bits(1) @ arstep12 : bits(1) @ 0b00
mapping clause encdec16 = T437_mma_mov(axh9, bxh8, arrn13, arstep12, ax10) <-> 0b10000 @ ax10 : bits(1) @ axh9 : bits(1) @ bxh8 : bits(1) @ 0b1101 @ arrn13 : bits(1) @ arstep12 : bits(1) @ 0b01
mapping clause encdec16 = T438_mma_mov(axh9, bxh8, arrn13, arstep12, ax10) <-> 0b10000 @ ax10 : bits(1) @ axh9 : bits(1) @ bxh8 : bits(1) @ 0b1101 @ arrn13 : bits(1) @ arstep12 : bits(1) @ 0b10
mapping clause encdec16 = T439_mma_mov(axh9, bxh8, arrn13, arstep12, ax10) <-> 0b10000 @ ax10 : bits(1) @ axh9 : bits(1) @ bxh8 : bits(1) @ 0b1101 @ arrn13 : bits(1) @ arstep12 : bits(1) @ 0b11
mapping clause encdec16 = T440_mma_mov(arrn27, arstep16, ax0) <-> 0b0101100 @ arrn27 : bits(2) @ arstep16 : bits(1) @ 0b01100 @ ax0 : bits(1)
mapping clause encdec16 = T441_mma_mov(arrn27, arstep16, ax0) <-> 0b0101100 @ arrn27 : bits(2) @ arstep16 : bits(1) @ 0b11100 @ ax0 : bits(1)
mapping clause encdec16 = T442_addhp(arrn22, arstep20, px4, ax8) <-> 0b1001000 @ ax8 : bits(1) @ 0b111 @ px4 : bits(1) @ arrn22 : bits(2) @ arstep20 : bits(2)
end encdec16

val encdec32 : instruction <-> bits(32)
scattered mapping encdec32
mapping clause encdec32 = T023_alu(0b000, memimm1616, ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b11111 @ 0b000 @ memimm1616 : bits(16)
mapping clause encdec32 = T023_alu(0b001, memimm1616, ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b11111 @ 0b001 @ memimm1616 : bits(16)
mapping clause encdec32 = T023_alu(0b010, memimm1616, ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b11111 @ 0b010 @ memimm1616 : bits(16)
mapping clause encdec32 = T023_alu(0b011, memimm1616, ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b11111 @ 0b011 @ memimm1616 : bits(16)
mapping clause encdec32 = T023_alu(0b110, memimm1616, ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b11111 @ 0b110 @ memimm1616 : bits(16)
mapping clause encdec32 = T023_alu(0b111, memimm1616, ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b11111 @ 0b111 @ memimm1616 : bits(16)
mapping clause encdec32 = T024_alu(0b000, memr7imm1616, ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b11011 @ 0b000 @ memr7imm1616 : bits(16)
mapping clause encdec32 = T024_alu(0b001, memr7imm1616, ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b11011 @ 0b001 @ memr7imm1616 : bits(16)
mapping clause encdec32 = T024_alu(0b010, memr7imm1616, ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b11011 @ 0b010 @ memr7imm1616 : bits(16)
mapping clause encdec32 = T024_alu(0b011, memr7imm1616, ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b11011 @ 0b011 @ memr7imm1616 : bits(16)
mapping clause encdec32 = T024_alu(0b110, memr7imm1616, ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b11011 @ 0b110 @ memr7imm1616 : bits(16)
mapping clause encdec32 = T024_alu(0b111, memr7imm1616, ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b11011 @ 0b111 @ memr7imm1616 : bits(16)
mapping clause encdec32 = T025_alu(0b000, imm1616, ax8) <-> 0b1000 @ 0b000 @ ax8 : bits(1) @ 0b11000000 @ imm1616 : bits(16)
mapping clause encdec32 = T025_alu(0b001, imm1616, ax8) <-> 0b1000 @ 0b001 @ ax8 : bits(1) @ 0b11000000 @ imm1616 : bits(16)
mapping clause encdec32 = T025_alu(0b010, imm1616, ax8) <-> 0b1000 @ 0b010 @ ax8 : bits(1) @ 0b11000000 @ imm1616 : bits(16)
mapping clause encdec32 = T025_alu(0b011, imm1616, ax8) <-> 0b1000 @ 0b011 @ ax8 : bits(1) @ 0b11000000 @ imm1616 : bits(16)
mapping clause encdec32 = T025_alu(0b110, imm1616, ax8) <-> 0b1000 @ 0b110 @ ax8 : bits(1) @ 0b11000000 @ imm1616 : bits(16)
mapping clause encdec32 = T025_alu(0b111, imm1616, ax8) <-> 0b1000 @ 0b111 @ ax8 : bits(1) @ 0b11000000 @ imm1616 : bits(16)
mapping clause encdec32 = T031_alb(alb9, imm1616, memimm80) <-> 0b1110 @ alb9 : bits(3) @ 0b1 @ memimm80 : bits(8) @ imm1616 : bits(16)
mapping clause encdec32 = T032_alb(alb9, imm1616, rn0, stepzids3) <-> 0b1000 @ alb9 : bits(3) @ 0b0111 @ stepzids3 : bits(2) @ rn0 : bits(3) @ imm1616 : bits(16)
mapping clause encdec32 = T033_alb(alb9, imm1616, register0) <-> 0b1000 @ alb9 : bits(3) @ 0b1111 @ register0 : bits(5) @ imm1616 : bits(16)
mapping clause encdec32 = T034_alb_r6(alb0, imm1616) <-> 0b0100011110111 @ alb0 : bits(3) @ imm1616 : bits(16)
mapping clause encdec32 = T035_alb(imm1616, sttmod0) <-> 0b0100001111001 @ sttmod0 : bits(3) @ imm1616 : bits(16)
mapping clause encdec32 = T036_alb(imm1616, sttmod0) <-> 0b0100001110001 @ sttmod0 : bits(3) @ imm1616 : bits(16)
mapping clause encdec32 = T037_alb(imm1616, sttmod0) <-> 0b0000000000111 @ sttmod0 : bits(3) @ imm1616 : bits(16)
mapping clause encdec32 = T038_alb(imm1616, sttmod0) <-> 0b1001010001110 @ sttmod0 : bits(3) @ imm1616 : bits(16)
mapping clause encdec32 = T039_alb(imm1616, sttmod0) <-> 0b1001010001111 @ sttmod0 : bits(3) @ imm1616 : bits(16)
mapping clause encdec32 = T072_mul(mul38, rn0, stepzids3, imm1616, ax11) <-> 0b1000 @ ax11 : bits(1) @ mul38 : bits(3) @ 0b000 @ stepzids3 : bits(2) @ rn0 : bits(3) @ imm1616 : bits(16)
mapping clause encdec32 = T080_msu(rn0, stepzids3, imm1616, ax8) <-> 0b1001000 @ ax8 : bits(1) @ 0b110 @ stepzids3 : bits(2) @ rn0 : bits(3) @ imm1616 : bits(16)
mapping clause encdec32 = T089_bkrep(imm80, address1616) <-> 0b01011100 @ imm80 : bits(8) @ address1616 : bits(16)
mapping clause encdec32 = T090_bkrep(register0, address18_1616, address18_25) <-> 0b010111010 @ address18_25 : bits(2) @ register0 : bits(5) @ address18_1616 : bits(16)
mapping clause encdec32 = T091_bkrep_r6(address18_1616, address18_20) <-> 0b10001111110111 @ address18_20 : bits(2) @ address18_1616 : bits(16)
mapping clause encdec32 = T104_br(address18_1616, address18_24, cond0) <-> 0b0100000110 @ address18_24 : bits(2) @ cond0 : bits(4) @ address18_1616 : bits(16)
mapping clause encdec32 = T107_call(address18_1616, address18_24, cond0) <-> 0b0100000111 @ address18_24 : bits(2) @ cond0 : bits(4) @ address18_1616 : bits(16)
mapping clause encdec32 = T128_push(imm1616) <-> 0b0101111101000000 @ imm1616 : bits(16)
mapping clause encdec32 = T164_tstb(sttmod0, imm1616) <-> 0b0000000000101 @ sttmod0 : bits(3) @ imm1616 : bits(16)
mapping clause encdec32 = T192_mov(axl8, memimm1616) <-> 0b1101010 @ axl8 : bits(1) @ 0b10111100 @ memimm1616 : bits(16)
mapping clause encdec32 = T193_mov(axl8, memr7imm1616) <-> 0b1101010 @ axl8 : bits(1) @ 0b10011100 @ memr7imm1616 : bits(16)
mapping clause encdec32 = T195_mov(memimm1616, ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b10111000 @ memimm1616 : bits(16)
mapping clause encdec32 = T203_mov(imm1616, bx8) <-> 0b0101111 @ bx8 : bits(1) @ 0b00100000 @ imm1616 : bits(16)
mapping clause encdec32 = T204_mov(imm1616, register0) <-> 0b01011110000 @ register0 : bits(5) @ imm1616 : bits(16)
mapping clause encdec32 = T214_mov(memr7imm1616, ax8) <-> 0b1101010 @ ax8 : bits(1) @ 0b10011000 @ memr7imm1616 : bits(16)
mapping clause encdec32 = T231_mov(imm1616, ararp0) <-> 0b0000000000001 @ ararp0 : bits(3) @ imm1616 : bits(16)
mapping clause encdec32 = T232_mov_r6(imm1616) <-> 0b0000000000100011 @ imm1616 : bits(16)
mapping clause encdec32 = T233_mov_repc(imm1616) <-> 0b0000000000000001 @ imm1616 : bits(16)
mapping clause encdec32 = T234_mov_stepi0(imm1616) <-> 0b1000100101110001 @ imm1616 : bits(16)
mapping clause encdec32 = T235_mov_stepj0(imm1616) <-> 0b1000100101111001 @ imm1616 : bits(16)
mapping clause encdec32 = T236_mov(imm1616, sttmod0) <-> 0b0000000000110 @ sttmod0 : bits(3) @ imm1616 : bits(16)
mapping clause encdec32 = T261_mov_repc_to(memr7imm1616, unused0, unused1, unused2) <-> 0b1101001111001 @ unused2 : bits(1) @ unused1 : bits(1) @ unused0 : bits(1) @ memr7imm1616 : bits(16)
mapping clause encdec32 = T262_mov(ararpsttmod0, memr7imm1616) <-> 0b010111110101 @ ararpsttmod0 : bits(4) @ memr7imm1616 : bits(16)
mapping clause encdec32 = T263_mov_repc(memr7imm1616, unused0, unused1, unused10) <-> 0b11010 @ unused10 : bits(1) @ 0b10110111 @ unused1 : bits(1) @ unused0 : bits(1) @ memr7imm1616 : bits(16)
mapping clause encdec32 = T264_mov(memr7imm1616, ararpsttmod0) <-> 0b010011011001 @ ararpsttmod0 : bits(4) @ memr7imm1616 : bits(16)
end encdec32
