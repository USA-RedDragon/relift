use super::*;
use relift_ir::{BinOp, CmpOp};

pub(super) fn control(b: &mut Builder, id: usize, word: u32, next: &mut Next) -> bool {
    let w = u128::from(word);
    match id {
        0 => {}
        1 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            alu::State::new(b).norm(s1, s3, s2);
        }
        2 => {
            let s1: u128 = w & 0xf;
            alu::State::new(b).swap(s1);
        }
        4 if w & 0xfe00 == 0xa000 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.bin(BinOp::Or, v8, v6);
            let v10 = b.get(FLAGS);
            let v11 = b.konst(Width::new(64), 0x0);
            let v12 = b.cmp(CmpOp::Eq, v9, v11);
            let v13 = b.extract(v9, 0, Width::new(32));
            let v14 = b.sext(v13, Width::new(64));
            let v15 = b.cmp(CmpOp::Ne, v9, v14);
            let v16 = b.not(v15);
            let v17 = b.extract(v9, 31, Width::new(1));
            let v18 = b.extract(v9, 30, Width::new(1));
            let v19 = b.cmp(CmpOp::Ne, v17, v18);
            let v20 = b.and(v16, v19);
            let v21 = b.or(v12, v20);
            let v22 = b.extract(v10, 6, Width::new(10));
            let v24 = b.konst(Width::new(1), 0x1);
            let v25 = b.konst(Width::new(1), 0x0);
            let v26 = b.select(v15, v24, v25);
            let v27 = b.extract(v10, 3, Width::new(2));
            let v29 = b.konst(Width::new(1), 0x1);
            let v30 = b.konst(Width::new(1), 0x0);
            let v31 = b.select(v21, v29, v30);
            let v32 = b.extract(v9, 39, Width::new(1));
            let v34 = b.konst(Width::new(1), 0x1);
            let v35 = b.konst(Width::new(1), 0x0);
            let v36 = b.select(v12, v34, v35);
            let v37 = b.concat(v32, v36);
            let v38 = b.concat(v31, v37);
            let v39 = b.concat(v27, v38);
            let v40 = b.concat(v26, v39);
            let v41 = b.concat(v22, v40);
            b.set(FLAGS, v41);
            b.set(alu::ACC[s7 as usize], v9);
        }
        4 if w & 0xfe00 == 0xa200 => {
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (w >> 8) & 0x3;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.bin(BinOp::And, v8, v6);
            let v10 = b.get(FLAGS);
            let v11 = b.konst(Width::new(64), 0x0);
            let v12 = b.cmp(CmpOp::Eq, v9, v11);
            let v13 = b.extract(v9, 0, Width::new(32));
            let v14 = b.sext(v13, Width::new(64));
            let v15 = b.cmp(CmpOp::Ne, v9, v14);
            let v16 = b.not(v15);
            let v17 = b.extract(v9, 31, Width::new(1));
            let v18 = b.extract(v9, 30, Width::new(1));
            let v19 = b.cmp(CmpOp::Ne, v17, v18);
            let v20 = b.and(v16, v19);
            let v21 = b.or(v12, v20);
            let v22 = b.extract(v10, 6, Width::new(10));
            let v24 = b.konst(Width::new(1), 0x1);
            let v25 = b.konst(Width::new(1), 0x0);
            let v26 = b.select(v15, v24, v25);
            let v27 = b.extract(v10, 3, Width::new(2));
            let v29 = b.konst(Width::new(1), 0x1);
            let v30 = b.konst(Width::new(1), 0x0);
            let v31 = b.select(v21, v29, v30);
            let v32 = b.extract(v9, 39, Width::new(1));
            let v34 = b.konst(Width::new(1), 0x1);
            let v35 = b.konst(Width::new(1), 0x0);
            let v36 = b.select(v12, v34, v35);
            let v37 = b.concat(v32, v36);
            let v38 = b.concat(v31, v37);
            let v39 = b.concat(v27, v38);
            let v40 = b.concat(v26, v39);
            let v41 = b.concat(v22, v40);
            b.set(FLAGS, v41);
            b.set(alu::ACC[s7 as usize], v9);
        }
        4 if w & 0xfe00 == 0xa400 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.bin(BinOp::Xor, v8, v6);
            let v10 = b.get(FLAGS);
            let v11 = b.konst(Width::new(64), 0x0);
            let v12 = b.cmp(CmpOp::Eq, v9, v11);
            let v13 = b.extract(v9, 0, Width::new(32));
            let v14 = b.sext(v13, Width::new(64));
            let v15 = b.cmp(CmpOp::Ne, v9, v14);
            let v16 = b.not(v15);
            let v17 = b.extract(v9, 31, Width::new(1));
            let v18 = b.extract(v9, 30, Width::new(1));
            let v19 = b.cmp(CmpOp::Ne, v17, v18);
            let v20 = b.and(v16, v19);
            let v21 = b.or(v12, v20);
            let v22 = b.extract(v10, 6, Width::new(10));
            let v24 = b.konst(Width::new(1), 0x1);
            let v25 = b.konst(Width::new(1), 0x0);
            let v26 = b.select(v15, v24, v25);
            let v27 = b.extract(v10, 3, Width::new(2));
            let v29 = b.konst(Width::new(1), 0x1);
            let v30 = b.konst(Width::new(1), 0x0);
            let v31 = b.select(v21, v29, v30);
            let v32 = b.extract(v9, 39, Width::new(1));
            let v34 = b.konst(Width::new(1), 0x1);
            let v35 = b.konst(Width::new(1), 0x0);
            let v36 = b.select(v12, v34, v35);
            let v37 = b.concat(v32, v36);
            let v38 = b.concat(v31, v37);
            let v39 = b.concat(v27, v38);
            let v40 = b.concat(v26, v39);
            let v41 = b.concat(v22, v40);
            b.set(FLAGS, v41);
            b.set(alu::ACC[s7 as usize], v9);
        }
        4 if w & 0xfe00 == 0xa600 => {
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.sext(v5, Width::new(64));
            let s7: u128 = (w >> 8) & 0x3;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v8, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.extract(v6, 0, Width::new(40));
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.concat(v14, v13);
            let v16 = b.bin(BinOp::Add, v12, v15);
            let v17 = b.bin(BinOp::Xor, v12, v15);
            let v18 = b.not(v17);
            let v19 = b.bin(BinOp::Xor, v12, v16);
            let v20 = b.bin(BinOp::And, v18, v19);
            let v21 = b.extract(v9, 7, Width::new(1));
            let v22 = b.extract(v20, 39, Width::new(1));
            let v23 = b.bin(BinOp::Or, v21, v22);
            let v24 = b.extract(v16, 0, Width::new(40));
            let v25 = b.sext(v24, Width::new(64));
            let v26 = b.extract(v9, 8, Width::new(8));
            let v27 = b.extract(v9, 5, Width::new(2));
            let v28 = b.extract(v20, 39, Width::new(1));
            let v29 = b.extract(v16, 40, Width::new(1));
            let v30 = b.extract(v9, 0, Width::new(3));
            let v31 = b.concat(v29, v30);
            let v32 = b.concat(v28, v31);
            let v33 = b.concat(v27, v32);
            let v34 = b.concat(v23, v33);
            let v35 = b.concat(v26, v34);
            let v36 = b.get(M0);
            let v37 = b.konst(Width::new(64), 0x0);
            let v38 = b.cmp(CmpOp::Eq, v25, v37);
            let v39 = b.extract(v25, 0, Width::new(32));
            let v40 = b.sext(v39, Width::new(64));
            let v41 = b.cmp(CmpOp::Ne, v25, v40);
            let v42 = b.not(v41);
            let v43 = b.extract(v25, 31, Width::new(1));
            let v44 = b.extract(v25, 30, Width::new(1));
            let v45 = b.cmp(CmpOp::Ne, v43, v44);
            let v46 = b.and(v42, v45);
            let v47 = b.or(v38, v46);
            let v48 = b.extract(v35, 6, Width::new(10));
            let v50 = b.konst(Width::new(1), 0x1);
            let v51 = b.konst(Width::new(1), 0x0);
            let v52 = b.select(v41, v50, v51);
            let v53 = b.extract(v35, 3, Width::new(2));
            let v55 = b.konst(Width::new(1), 0x1);
            let v56 = b.konst(Width::new(1), 0x0);
            let v57 = b.select(v47, v55, v56);
            let v58 = b.extract(v25, 39, Width::new(1));
            let v60 = b.konst(Width::new(1), 0x1);
            let v61 = b.konst(Width::new(1), 0x0);
            let v62 = b.select(v38, v60, v61);
            let v63 = b.concat(v58, v62);
            let v64 = b.concat(v57, v63);
            let v65 = b.concat(v53, v64);
            let v66 = b.concat(v52, v65);
            let v67 = b.concat(v48, v66);
            let v68 = b.extract(v67, 5, Width::new(1));
            let v69 = b.konst(Width::new(1), 0x1);
            let v70 = b.cmp(CmpOp::Eq, v68, v69);
            let v71 = b.extract(v36, 1, Width::new(1));
            let v72 = b.konst(Width::new(1), 0x0);
            let v73 = b.cmp(CmpOp::Eq, v71, v72);
            let v74 = b.and(v70, v73);
            let v75 = b.extract(v25, 39, Width::new(1));
            let v76 = b.konst(Width::new(1), 0x1);
            let v77 = b.cmp(CmpOp::Eq, v75, v76);
            let v79 = b.konst(Width::new(64), 0xffffffff80000000);
            let v80 = b.konst(Width::new(64), 0x7fffffff);
            let v81 = b.select(v77, v79, v80);
            let v83 = b.select(v74, v81, v25);
            let v84 = b.extract(v67, 7, Width::new(9));
            let v85 = b.extract(v67, 6, Width::new(1));
            let v87 = b.konst(Width::new(1), 0x1);
            let v88 = b.konst(Width::new(1), 0x0);
            let v89 = b.select(v74, v87, v88);
            let v90 = b.bin(BinOp::Or, v85, v89);
            let v91 = b.extract(v67, 0, Width::new(6));
            let v92 = b.concat(v90, v91);
            let v93 = b.concat(v84, v92);
            b.set(FLAGS, v93);
            b.set(alu::ACC[s7 as usize], v83);
        }
        4 if w & 0xfe00 == 0xa800 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v8, 1, Width::new(15));
            let v10 = b.get(alu::ACC[s7 as usize]);
            let v11 = b.extract(v10, 0, Width::new(16));
            let v12 = b.extract(v6, 0, Width::new(16));
            let v13 = b.bin(BinOp::And, v11, v12);
            let v14 = b.konst(Width::new(16), 0x0);
            let v15 = b.cmp(CmpOp::Eq, v13, v14);
            let v17 = b.konst(Width::new(1), 0x1);
            let v18 = b.konst(Width::new(1), 0x0);
            let v19 = b.select(v15, v17, v18);
            let v20 = b.concat(v9, v19);
            b.set(FLAGS, v20);
        }
        4 if w & 0xfe00 == 0xaa00 => {
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (w >> 8) & 0x3;
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v8, 1, Width::new(15));
            let v10 = b.get(alu::ACC[s7 as usize]);
            let v11 = b.extract(v10, 0, Width::new(16));
            let v12 = b.extract(v6, 0, Width::new(16));
            let v13 = b.not(v12);
            let v14 = b.bin(BinOp::And, v11, v13);
            let v15 = b.konst(Width::new(16), 0x0);
            let v16 = b.cmp(CmpOp::Eq, v14, v15);
            let v18 = b.konst(Width::new(1), 0x1);
            let v19 = b.konst(Width::new(1), 0x0);
            let v20 = b.select(v16, v18, v19);
            let v21 = b.concat(v9, v20);
            b.set(FLAGS, v21);
        }
        4 if w & 0xfe00 == 0xac00 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.sext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v8, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.extract(v6, 0, Width::new(40));
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.concat(v14, v13);
            let v16 = b.bin(BinOp::Sub, v12, v15);
            let v17 = b.bin(BinOp::Xor, v12, v15);
            let v18 = b.bin(BinOp::Xor, v12, v16);
            let v19 = b.bin(BinOp::And, v17, v18);
            let v20 = b.extract(v9, 7, Width::new(1));
            let v21 = b.extract(v19, 39, Width::new(1));
            let v22 = b.bin(BinOp::Or, v20, v21);
            let v23 = b.extract(v16, 0, Width::new(40));
            let v24 = b.sext(v23, Width::new(64));
            let v25 = b.extract(v9, 8, Width::new(8));
            let v26 = b.extract(v9, 5, Width::new(2));
            let v27 = b.extract(v19, 39, Width::new(1));
            let v28 = b.extract(v16, 40, Width::new(1));
            let v29 = b.extract(v9, 0, Width::new(3));
            let v30 = b.concat(v28, v29);
            let v31 = b.concat(v27, v30);
            let v32 = b.concat(v26, v31);
            let v33 = b.concat(v22, v32);
            let v34 = b.concat(v25, v33);
            let v35 = b.konst(Width::new(64), 0x0);
            let v36 = b.cmp(CmpOp::Eq, v24, v35);
            let v37 = b.extract(v24, 0, Width::new(32));
            let v38 = b.sext(v37, Width::new(64));
            let v39 = b.cmp(CmpOp::Ne, v24, v38);
            let v40 = b.not(v39);
            let v41 = b.extract(v24, 31, Width::new(1));
            let v42 = b.extract(v24, 30, Width::new(1));
            let v43 = b.cmp(CmpOp::Ne, v41, v42);
            let v44 = b.and(v40, v43);
            let v45 = b.or(v36, v44);
            let v46 = b.extract(v34, 6, Width::new(10));
            let v48 = b.konst(Width::new(1), 0x1);
            let v49 = b.konst(Width::new(1), 0x0);
            let v50 = b.select(v39, v48, v49);
            let v51 = b.extract(v34, 3, Width::new(2));
            let v53 = b.konst(Width::new(1), 0x1);
            let v54 = b.konst(Width::new(1), 0x0);
            let v55 = b.select(v45, v53, v54);
            let v56 = b.extract(v24, 39, Width::new(1));
            let v58 = b.konst(Width::new(1), 0x1);
            let v59 = b.konst(Width::new(1), 0x0);
            let v60 = b.select(v36, v58, v59);
            let v61 = b.concat(v56, v60);
            let v62 = b.concat(v55, v61);
            let v63 = b.concat(v51, v62);
            let v64 = b.concat(v50, v63);
            let v65 = b.concat(v46, v64);
            b.set(FLAGS, v65);
        }
        4 if w & 0xfe00 == 0xae00 => {
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.sext(v5, Width::new(64));
            let s7: u128 = (w >> 8) & 0x3;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v8, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.extract(v6, 0, Width::new(40));
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.concat(v14, v13);
            let v16 = b.bin(BinOp::Sub, v12, v15);
            let v17 = b.bin(BinOp::Xor, v12, v15);
            let v18 = b.bin(BinOp::Xor, v12, v16);
            let v19 = b.bin(BinOp::And, v17, v18);
            let v20 = b.extract(v9, 7, Width::new(1));
            let v21 = b.extract(v19, 39, Width::new(1));
            let v22 = b.bin(BinOp::Or, v20, v21);
            let v23 = b.extract(v16, 0, Width::new(40));
            let v24 = b.sext(v23, Width::new(64));
            let v25 = b.extract(v9, 8, Width::new(8));
            let v26 = b.extract(v9, 5, Width::new(2));
            let v27 = b.extract(v19, 39, Width::new(1));
            let v28 = b.extract(v16, 40, Width::new(1));
            let v29 = b.extract(v9, 0, Width::new(3));
            let v30 = b.concat(v28, v29);
            let v31 = b.concat(v27, v30);
            let v32 = b.concat(v26, v31);
            let v33 = b.concat(v22, v32);
            let v34 = b.concat(v25, v33);
            let v35 = b.get(M0);
            let v36 = b.konst(Width::new(64), 0x0);
            let v37 = b.cmp(CmpOp::Eq, v24, v36);
            let v38 = b.extract(v24, 0, Width::new(32));
            let v39 = b.sext(v38, Width::new(64));
            let v40 = b.cmp(CmpOp::Ne, v24, v39);
            let v41 = b.not(v40);
            let v42 = b.extract(v24, 31, Width::new(1));
            let v43 = b.extract(v24, 30, Width::new(1));
            let v44 = b.cmp(CmpOp::Ne, v42, v43);
            let v45 = b.and(v41, v44);
            let v46 = b.or(v37, v45);
            let v47 = b.extract(v34, 6, Width::new(10));
            let v49 = b.konst(Width::new(1), 0x1);
            let v50 = b.konst(Width::new(1), 0x0);
            let v51 = b.select(v40, v49, v50);
            let v52 = b.extract(v34, 3, Width::new(2));
            let v54 = b.konst(Width::new(1), 0x1);
            let v55 = b.konst(Width::new(1), 0x0);
            let v56 = b.select(v46, v54, v55);
            let v57 = b.extract(v24, 39, Width::new(1));
            let v59 = b.konst(Width::new(1), 0x1);
            let v60 = b.konst(Width::new(1), 0x0);
            let v61 = b.select(v37, v59, v60);
            let v62 = b.concat(v57, v61);
            let v63 = b.concat(v56, v62);
            let v64 = b.concat(v52, v63);
            let v65 = b.concat(v51, v64);
            let v66 = b.concat(v47, v65);
            let v67 = b.extract(v66, 5, Width::new(1));
            let v68 = b.konst(Width::new(1), 0x1);
            let v69 = b.cmp(CmpOp::Eq, v67, v68);
            let v70 = b.extract(v35, 1, Width::new(1));
            let v71 = b.konst(Width::new(1), 0x0);
            let v72 = b.cmp(CmpOp::Eq, v70, v71);
            let v73 = b.and(v69, v72);
            let v74 = b.extract(v24, 39, Width::new(1));
            let v75 = b.konst(Width::new(1), 0x1);
            let v76 = b.cmp(CmpOp::Eq, v74, v75);
            let v78 = b.konst(Width::new(64), 0xffffffff80000000);
            let v79 = b.konst(Width::new(64), 0x7fffffff);
            let v80 = b.select(v76, v78, v79);
            let v82 = b.select(v73, v80, v24);
            let v83 = b.extract(v66, 7, Width::new(9));
            let v84 = b.extract(v66, 6, Width::new(1));
            let v86 = b.konst(Width::new(1), 0x1);
            let v87 = b.konst(Width::new(1), 0x0);
            let v88 = b.select(v73, v86, v87);
            let v89 = b.bin(BinOp::Or, v84, v88);
            let v90 = b.extract(v66, 0, Width::new(6));
            let v91 = b.concat(v89, v90);
            let v92 = b.concat(v83, v91);
            b.set(FLAGS, v92);
            b.set(alu::ACC[s7 as usize], v82);
        }
        4 if w & 0xfe00 == 0xb000 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get([P0, P1][0x0u128 as usize]);
            let v9 = b.get([PE0, PE1][0x0u128 as usize]);
            let v10 = b.get([PS0, PS1][0x0u128 as usize]);
            let v11 = b.extract(v9, 0, Width::new(1));
            let v12 = b.concat(v11, v8);
            let v13 = b.extract(v10, 1, Width::new(1));
            let v14 = b.konst(Width::new(1), 0x1);
            let v15 = b.cmp(CmpOp::Eq, v13, v14);
            let v16 = b.extract(v10, 0, Width::new(1));
            let v17 = b.konst(Width::new(1), 0x1);
            let v18 = b.cmp(CmpOp::Eq, v16, v17);
            let v20 = b.konst(Width::new(2), 0x0);
            let v21 = b.concat(v12, v20);
            let v22 = b.sext(v21, Width::new(64));
            let v25 = b.konst(Width::new(1), 0x0);
            let v26 = b.concat(v12, v25);
            let v27 = b.sext(v26, Width::new(64));
            let v28 = b.select(v18, v22, v27);
            let v30 = b.extract(v10, 0, Width::new(1));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.cmp(CmpOp::Eq, v30, v31);
            let v34 = b.extract(v12, 1, Width::new(32));
            let v35 = b.sext(v34, Width::new(64));
            let v38 = b.sext(v12, Width::new(64));
            let v39 = b.select(v32, v35, v38);
            let v40 = b.select(v15, v28, v39);
            let v41 = b.get(alu::ACC[s7 as usize]);
            let v42 = b.get(FLAGS);
            let v43 = b.extract(v41, 0, Width::new(40));
            let v44 = b.konst(Width::new(1), 0x0);
            let v45 = b.concat(v44, v43);
            let v46 = b.extract(v40, 0, Width::new(40));
            let v47 = b.konst(Width::new(1), 0x0);
            let v48 = b.concat(v47, v46);
            let v49 = b.bin(BinOp::Sub, v45, v48);
            let v50 = b.bin(BinOp::Xor, v45, v48);
            let v51 = b.bin(BinOp::Xor, v45, v49);
            let v52 = b.bin(BinOp::And, v50, v51);
            let v53 = b.extract(v42, 7, Width::new(1));
            let v54 = b.extract(v52, 39, Width::new(1));
            let v55 = b.bin(BinOp::Or, v53, v54);
            let v56 = b.extract(v49, 0, Width::new(40));
            let v57 = b.sext(v56, Width::new(64));
            let v58 = b.extract(v42, 8, Width::new(8));
            let v59 = b.extract(v42, 5, Width::new(2));
            let v60 = b.extract(v52, 39, Width::new(1));
            let v61 = b.extract(v49, 40, Width::new(1));
            let v62 = b.extract(v42, 0, Width::new(3));
            let v63 = b.concat(v61, v62);
            let v64 = b.concat(v60, v63);
            let v65 = b.concat(v59, v64);
            let v66 = b.concat(v55, v65);
            let v67 = b.concat(v58, v66);
            let v68 = b.get(M0);
            let v69 = b.konst(Width::new(64), 0x0);
            let v70 = b.cmp(CmpOp::Eq, v57, v69);
            let v71 = b.extract(v57, 0, Width::new(32));
            let v72 = b.sext(v71, Width::new(64));
            let v73 = b.cmp(CmpOp::Ne, v57, v72);
            let v74 = b.not(v73);
            let v75 = b.extract(v57, 31, Width::new(1));
            let v76 = b.extract(v57, 30, Width::new(1));
            let v77 = b.cmp(CmpOp::Ne, v75, v76);
            let v78 = b.and(v74, v77);
            let v79 = b.or(v70, v78);
            let v80 = b.extract(v67, 6, Width::new(10));
            let v82 = b.konst(Width::new(1), 0x1);
            let v83 = b.konst(Width::new(1), 0x0);
            let v84 = b.select(v73, v82, v83);
            let v85 = b.extract(v67, 3, Width::new(2));
            let v87 = b.konst(Width::new(1), 0x1);
            let v88 = b.konst(Width::new(1), 0x0);
            let v89 = b.select(v79, v87, v88);
            let v90 = b.extract(v57, 39, Width::new(1));
            let v92 = b.konst(Width::new(1), 0x1);
            let v93 = b.konst(Width::new(1), 0x0);
            let v94 = b.select(v70, v92, v93);
            let v95 = b.concat(v90, v94);
            let v96 = b.concat(v89, v95);
            let v97 = b.concat(v85, v96);
            let v98 = b.concat(v84, v97);
            let v99 = b.concat(v80, v98);
            let v100 = b.extract(v99, 5, Width::new(1));
            let v101 = b.konst(Width::new(1), 0x1);
            let v102 = b.cmp(CmpOp::Eq, v100, v101);
            let v103 = b.extract(v68, 1, Width::new(1));
            let v104 = b.konst(Width::new(1), 0x0);
            let v105 = b.cmp(CmpOp::Eq, v103, v104);
            let v106 = b.and(v102, v105);
            let v107 = b.extract(v57, 39, Width::new(1));
            let v108 = b.konst(Width::new(1), 0x1);
            let v109 = b.cmp(CmpOp::Eq, v107, v108);
            let v111 = b.konst(Width::new(64), 0xffffffff80000000);
            let v112 = b.konst(Width::new(64), 0x7fffffff);
            let v113 = b.select(v109, v111, v112);
            let v115 = b.select(v106, v113, v57);
            let v116 = b.extract(v99, 7, Width::new(9));
            let v117 = b.extract(v99, 6, Width::new(1));
            let v119 = b.konst(Width::new(1), 0x1);
            let v120 = b.konst(Width::new(1), 0x0);
            let v121 = b.select(v106, v119, v120);
            let v122 = b.bin(BinOp::Or, v117, v121);
            let v123 = b.extract(v99, 0, Width::new(6));
            let v124 = b.concat(v122, v123);
            let v125 = b.concat(v116, v124);
            b.set(FLAGS, v125);
            b.set(alu::ACC[s7 as usize], v115);
            let v126 = b.extract(v6, 0, Width::new(16));
            let v127 = b.get(Y0);
            let v128 = b.get(M0);
            let v129 = b.extract(v128, 5, Width::new(1));
            let v130 = b.konst(Width::new(1), 0x1);
            let v131 = b.cmp(CmpOp::Eq, v129, v130);
            let v132 = b.extract(v127, 8, Width::new(8));
            let v133 = b.konst(Width::new(8), 0x0);
            let v134 = b.concat(v133, v132);
            let v136 = b.get(M0);
            let v137 = b.extract(v136, 6, Width::new(1));
            let v138 = b.konst(Width::new(1), 0x1);
            let v139 = b.cmp(CmpOp::Eq, v137, v138);
            let v141 = b.extract(v127, 0, Width::new(8));
            let v142 = b.konst(Width::new(8), 0x0);
            let v143 = b.concat(v142, v141);
            let v146 = b.select(v139, v143, v127);
            let v147 = b.select(v131, v134, v146);
            let v148 = b.sext(v126, Width::new(32));
            let v149 = b.sext(v147, Width::new(32));
            let v150 = b.bin(BinOp::Mul, v148, v149);
            b.set(X0, v126);
            b.set(P0, v150);
            let v151 = b.extract(v150, 31, Width::new(1));
            let v152 = b.konst(Width::new(15), 0x0);
            let v153 = b.concat(v152, v151);
            b.set(PE0, v153);
        }
        4 if w & 0xfe00 == 0xb200 => {
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.konst(Width::new(16), 0x0);
            let v7 = b.concat(v5, v6);
            let v8 = b.sext(v7, Width::new(64));
            let s9: u128 = (w >> 8) & 0x3;
            let v10 = b.get(alu::ACC[s9 as usize]);
            let v11 = b.get(FLAGS);
            let v12 = b.extract(v10, 0, Width::new(40));
            let v13 = b.konst(Width::new(1), 0x0);
            let v14 = b.concat(v13, v12);
            let v15 = b.extract(v8, 0, Width::new(40));
            let v16 = b.konst(Width::new(1), 0x0);
            let v17 = b.concat(v16, v15);
            let v18 = b.bin(BinOp::Add, v14, v17);
            let v19 = b.bin(BinOp::Xor, v14, v17);
            let v20 = b.not(v19);
            let v21 = b.bin(BinOp::Xor, v14, v18);
            let v22 = b.bin(BinOp::And, v20, v21);
            let v23 = b.extract(v11, 7, Width::new(1));
            let v24 = b.extract(v22, 39, Width::new(1));
            let v25 = b.bin(BinOp::Or, v23, v24);
            let v26 = b.extract(v18, 0, Width::new(40));
            let v27 = b.sext(v26, Width::new(64));
            let v28 = b.extract(v11, 8, Width::new(8));
            let v29 = b.extract(v11, 5, Width::new(2));
            let v30 = b.extract(v22, 39, Width::new(1));
            let v31 = b.extract(v18, 40, Width::new(1));
            let v32 = b.extract(v11, 0, Width::new(3));
            let v33 = b.concat(v31, v32);
            let v34 = b.concat(v30, v33);
            let v35 = b.concat(v29, v34);
            let v36 = b.concat(v25, v35);
            let v37 = b.concat(v28, v36);
            let v38 = b.get(M0);
            let v39 = b.konst(Width::new(64), 0x0);
            let v40 = b.cmp(CmpOp::Eq, v27, v39);
            let v41 = b.extract(v27, 0, Width::new(32));
            let v42 = b.sext(v41, Width::new(64));
            let v43 = b.cmp(CmpOp::Ne, v27, v42);
            let v44 = b.not(v43);
            let v45 = b.extract(v27, 31, Width::new(1));
            let v46 = b.extract(v27, 30, Width::new(1));
            let v47 = b.cmp(CmpOp::Ne, v45, v46);
            let v48 = b.and(v44, v47);
            let v49 = b.or(v40, v48);
            let v50 = b.extract(v37, 6, Width::new(10));
            let v52 = b.konst(Width::new(1), 0x1);
            let v53 = b.konst(Width::new(1), 0x0);
            let v54 = b.select(v43, v52, v53);
            let v55 = b.extract(v37, 3, Width::new(2));
            let v57 = b.konst(Width::new(1), 0x1);
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.select(v49, v57, v58);
            let v60 = b.extract(v27, 39, Width::new(1));
            let v62 = b.konst(Width::new(1), 0x1);
            let v63 = b.konst(Width::new(1), 0x0);
            let v64 = b.select(v40, v62, v63);
            let v65 = b.concat(v60, v64);
            let v66 = b.concat(v59, v65);
            let v67 = b.concat(v55, v66);
            let v68 = b.concat(v54, v67);
            let v69 = b.concat(v50, v68);
            let v70 = b.extract(v69, 5, Width::new(1));
            let v71 = b.konst(Width::new(1), 0x1);
            let v72 = b.cmp(CmpOp::Eq, v70, v71);
            let v73 = b.extract(v38, 1, Width::new(1));
            let v74 = b.konst(Width::new(1), 0x0);
            let v75 = b.cmp(CmpOp::Eq, v73, v74);
            let v76 = b.and(v72, v75);
            let v77 = b.extract(v27, 39, Width::new(1));
            let v78 = b.konst(Width::new(1), 0x1);
            let v79 = b.cmp(CmpOp::Eq, v77, v78);
            let v81 = b.konst(Width::new(64), 0xffffffff80000000);
            let v82 = b.konst(Width::new(64), 0x7fffffff);
            let v83 = b.select(v79, v81, v82);
            let v85 = b.select(v76, v83, v27);
            let v86 = b.extract(v69, 7, Width::new(9));
            let v87 = b.extract(v69, 6, Width::new(1));
            let v89 = b.konst(Width::new(1), 0x1);
            let v90 = b.konst(Width::new(1), 0x0);
            let v91 = b.select(v76, v89, v90);
            let v92 = b.bin(BinOp::Or, v87, v91);
            let v93 = b.extract(v69, 0, Width::new(6));
            let v94 = b.concat(v92, v93);
            let v95 = b.concat(v86, v94);
            b.set(FLAGS, v95);
            b.set(alu::ACC[s9 as usize], v85);
        }
        4 if w & 0xfe00 == 0xb400 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v8, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.extract(v6, 0, Width::new(40));
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.concat(v14, v13);
            let v16 = b.bin(BinOp::Add, v12, v15);
            let v17 = b.bin(BinOp::Xor, v12, v15);
            let v18 = b.not(v17);
            let v19 = b.bin(BinOp::Xor, v12, v16);
            let v20 = b.bin(BinOp::And, v18, v19);
            let v21 = b.extract(v9, 7, Width::new(1));
            let v22 = b.extract(v20, 39, Width::new(1));
            let v23 = b.bin(BinOp::Or, v21, v22);
            let v24 = b.extract(v16, 0, Width::new(40));
            let v25 = b.sext(v24, Width::new(64));
            let v26 = b.extract(v9, 8, Width::new(8));
            let v27 = b.extract(v9, 5, Width::new(2));
            let v28 = b.extract(v20, 39, Width::new(1));
            let v29 = b.extract(v16, 40, Width::new(1));
            let v30 = b.extract(v9, 0, Width::new(3));
            let v31 = b.concat(v29, v30);
            let v32 = b.concat(v28, v31);
            let v33 = b.concat(v27, v32);
            let v34 = b.concat(v23, v33);
            let v35 = b.concat(v26, v34);
            let v36 = b.get(M0);
            let v37 = b.konst(Width::new(64), 0x0);
            let v38 = b.cmp(CmpOp::Eq, v25, v37);
            let v39 = b.extract(v25, 0, Width::new(32));
            let v40 = b.sext(v39, Width::new(64));
            let v41 = b.cmp(CmpOp::Ne, v25, v40);
            let v42 = b.not(v41);
            let v43 = b.extract(v25, 31, Width::new(1));
            let v44 = b.extract(v25, 30, Width::new(1));
            let v45 = b.cmp(CmpOp::Ne, v43, v44);
            let v46 = b.and(v42, v45);
            let v47 = b.or(v38, v46);
            let v48 = b.extract(v35, 6, Width::new(10));
            let v50 = b.konst(Width::new(1), 0x1);
            let v51 = b.konst(Width::new(1), 0x0);
            let v52 = b.select(v41, v50, v51);
            let v53 = b.extract(v35, 3, Width::new(2));
            let v55 = b.konst(Width::new(1), 0x1);
            let v56 = b.konst(Width::new(1), 0x0);
            let v57 = b.select(v47, v55, v56);
            let v58 = b.extract(v25, 39, Width::new(1));
            let v60 = b.konst(Width::new(1), 0x1);
            let v61 = b.konst(Width::new(1), 0x0);
            let v62 = b.select(v38, v60, v61);
            let v63 = b.concat(v58, v62);
            let v64 = b.concat(v57, v63);
            let v65 = b.concat(v53, v64);
            let v66 = b.concat(v52, v65);
            let v67 = b.concat(v48, v66);
            let v68 = b.extract(v67, 5, Width::new(1));
            let v69 = b.konst(Width::new(1), 0x1);
            let v70 = b.cmp(CmpOp::Eq, v68, v69);
            let v71 = b.extract(v36, 1, Width::new(1));
            let v72 = b.konst(Width::new(1), 0x0);
            let v73 = b.cmp(CmpOp::Eq, v71, v72);
            let v74 = b.and(v70, v73);
            let v75 = b.extract(v25, 39, Width::new(1));
            let v76 = b.konst(Width::new(1), 0x1);
            let v77 = b.cmp(CmpOp::Eq, v75, v76);
            let v79 = b.konst(Width::new(64), 0xffffffff80000000);
            let v80 = b.konst(Width::new(64), 0x7fffffff);
            let v81 = b.select(v77, v79, v80);
            let v83 = b.select(v74, v81, v25);
            let v84 = b.extract(v67, 7, Width::new(9));
            let v85 = b.extract(v67, 6, Width::new(1));
            let v87 = b.konst(Width::new(1), 0x1);
            let v88 = b.konst(Width::new(1), 0x0);
            let v89 = b.select(v74, v87, v88);
            let v90 = b.bin(BinOp::Or, v85, v89);
            let v91 = b.extract(v67, 0, Width::new(6));
            let v92 = b.concat(v90, v91);
            let v93 = b.concat(v84, v92);
            b.set(FLAGS, v93);
            b.set(alu::ACC[s7 as usize], v83);
        }
        4 if w & 0xfe00 == 0xb600 => {
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.konst(Width::new(16), 0x0);
            let v7 = b.concat(v5, v6);
            let v8 = b.sext(v7, Width::new(64));
            let s9: u128 = (w >> 8) & 0x3;
            let v10 = b.get(alu::ACC[s9 as usize]);
            let v11 = b.get(FLAGS);
            let v12 = b.extract(v10, 0, Width::new(40));
            let v13 = b.konst(Width::new(1), 0x0);
            let v14 = b.concat(v13, v12);
            let v15 = b.extract(v8, 0, Width::new(40));
            let v16 = b.konst(Width::new(1), 0x0);
            let v17 = b.concat(v16, v15);
            let v18 = b.bin(BinOp::Sub, v14, v17);
            let v19 = b.bin(BinOp::Xor, v14, v17);
            let v20 = b.bin(BinOp::Xor, v14, v18);
            let v21 = b.bin(BinOp::And, v19, v20);
            let v22 = b.extract(v11, 7, Width::new(1));
            let v23 = b.extract(v21, 39, Width::new(1));
            let v24 = b.bin(BinOp::Or, v22, v23);
            let v25 = b.extract(v18, 0, Width::new(40));
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.extract(v11, 8, Width::new(8));
            let v28 = b.extract(v11, 5, Width::new(2));
            let v29 = b.extract(v21, 39, Width::new(1));
            let v30 = b.extract(v18, 40, Width::new(1));
            let v31 = b.extract(v11, 0, Width::new(3));
            let v32 = b.concat(v30, v31);
            let v33 = b.concat(v29, v32);
            let v34 = b.concat(v28, v33);
            let v35 = b.concat(v24, v34);
            let v36 = b.concat(v27, v35);
            let v37 = b.get(M0);
            let v38 = b.konst(Width::new(64), 0x0);
            let v39 = b.cmp(CmpOp::Eq, v26, v38);
            let v40 = b.extract(v26, 0, Width::new(32));
            let v41 = b.sext(v40, Width::new(64));
            let v42 = b.cmp(CmpOp::Ne, v26, v41);
            let v43 = b.not(v42);
            let v44 = b.extract(v26, 31, Width::new(1));
            let v45 = b.extract(v26, 30, Width::new(1));
            let v46 = b.cmp(CmpOp::Ne, v44, v45);
            let v47 = b.and(v43, v46);
            let v48 = b.or(v39, v47);
            let v49 = b.extract(v36, 6, Width::new(10));
            let v51 = b.konst(Width::new(1), 0x1);
            let v52 = b.konst(Width::new(1), 0x0);
            let v53 = b.select(v42, v51, v52);
            let v54 = b.extract(v36, 3, Width::new(2));
            let v56 = b.konst(Width::new(1), 0x1);
            let v57 = b.konst(Width::new(1), 0x0);
            let v58 = b.select(v48, v56, v57);
            let v59 = b.extract(v26, 39, Width::new(1));
            let v61 = b.konst(Width::new(1), 0x1);
            let v62 = b.konst(Width::new(1), 0x0);
            let v63 = b.select(v39, v61, v62);
            let v64 = b.concat(v59, v63);
            let v65 = b.concat(v58, v64);
            let v66 = b.concat(v54, v65);
            let v67 = b.concat(v53, v66);
            let v68 = b.concat(v49, v67);
            let v69 = b.extract(v68, 5, Width::new(1));
            let v70 = b.konst(Width::new(1), 0x1);
            let v71 = b.cmp(CmpOp::Eq, v69, v70);
            let v72 = b.extract(v37, 1, Width::new(1));
            let v73 = b.konst(Width::new(1), 0x0);
            let v74 = b.cmp(CmpOp::Eq, v72, v73);
            let v75 = b.and(v71, v74);
            let v76 = b.extract(v26, 39, Width::new(1));
            let v77 = b.konst(Width::new(1), 0x1);
            let v78 = b.cmp(CmpOp::Eq, v76, v77);
            let v80 = b.konst(Width::new(64), 0xffffffff80000000);
            let v81 = b.konst(Width::new(64), 0x7fffffff);
            let v82 = b.select(v78, v80, v81);
            let v84 = b.select(v75, v82, v26);
            let v85 = b.extract(v68, 7, Width::new(9));
            let v86 = b.extract(v68, 6, Width::new(1));
            let v88 = b.konst(Width::new(1), 0x1);
            let v89 = b.konst(Width::new(1), 0x0);
            let v90 = b.select(v75, v88, v89);
            let v91 = b.bin(BinOp::Or, v86, v90);
            let v92 = b.extract(v68, 0, Width::new(6));
            let v93 = b.concat(v91, v92);
            let v94 = b.concat(v85, v93);
            b.set(FLAGS, v94);
            b.set(alu::ACC[s9 as usize], v84);
        }
        4 if w & 0xfe00 == 0xb800 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v8, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.extract(v6, 0, Width::new(40));
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.concat(v14, v13);
            let v16 = b.bin(BinOp::Sub, v12, v15);
            let v17 = b.bin(BinOp::Xor, v12, v15);
            let v18 = b.bin(BinOp::Xor, v12, v16);
            let v19 = b.bin(BinOp::And, v17, v18);
            let v20 = b.extract(v9, 7, Width::new(1));
            let v21 = b.extract(v19, 39, Width::new(1));
            let v22 = b.bin(BinOp::Or, v20, v21);
            let v23 = b.extract(v16, 0, Width::new(40));
            let v24 = b.sext(v23, Width::new(64));
            let v25 = b.extract(v9, 8, Width::new(8));
            let v26 = b.extract(v9, 5, Width::new(2));
            let v27 = b.extract(v19, 39, Width::new(1));
            let v28 = b.extract(v16, 40, Width::new(1));
            let v29 = b.extract(v9, 0, Width::new(3));
            let v30 = b.concat(v28, v29);
            let v31 = b.concat(v27, v30);
            let v32 = b.concat(v26, v31);
            let v33 = b.concat(v22, v32);
            let v34 = b.concat(v25, v33);
            let v35 = b.get(M0);
            let v36 = b.konst(Width::new(64), 0x0);
            let v37 = b.cmp(CmpOp::Eq, v24, v36);
            let v38 = b.extract(v24, 0, Width::new(32));
            let v39 = b.sext(v38, Width::new(64));
            let v40 = b.cmp(CmpOp::Ne, v24, v39);
            let v41 = b.not(v40);
            let v42 = b.extract(v24, 31, Width::new(1));
            let v43 = b.extract(v24, 30, Width::new(1));
            let v44 = b.cmp(CmpOp::Ne, v42, v43);
            let v45 = b.and(v41, v44);
            let v46 = b.or(v37, v45);
            let v47 = b.extract(v34, 6, Width::new(10));
            let v49 = b.konst(Width::new(1), 0x1);
            let v50 = b.konst(Width::new(1), 0x0);
            let v51 = b.select(v40, v49, v50);
            let v52 = b.extract(v34, 3, Width::new(2));
            let v54 = b.konst(Width::new(1), 0x1);
            let v55 = b.konst(Width::new(1), 0x0);
            let v56 = b.select(v46, v54, v55);
            let v57 = b.extract(v24, 39, Width::new(1));
            let v59 = b.konst(Width::new(1), 0x1);
            let v60 = b.konst(Width::new(1), 0x0);
            let v61 = b.select(v37, v59, v60);
            let v62 = b.concat(v57, v61);
            let v63 = b.concat(v56, v62);
            let v64 = b.concat(v52, v63);
            let v65 = b.concat(v51, v64);
            let v66 = b.concat(v47, v65);
            let v67 = b.extract(v66, 5, Width::new(1));
            let v68 = b.konst(Width::new(1), 0x1);
            let v69 = b.cmp(CmpOp::Eq, v67, v68);
            let v70 = b.extract(v35, 1, Width::new(1));
            let v71 = b.konst(Width::new(1), 0x0);
            let v72 = b.cmp(CmpOp::Eq, v70, v71);
            let v73 = b.and(v69, v72);
            let v74 = b.extract(v24, 39, Width::new(1));
            let v75 = b.konst(Width::new(1), 0x1);
            let v76 = b.cmp(CmpOp::Eq, v74, v75);
            let v78 = b.konst(Width::new(64), 0xffffffff80000000);
            let v79 = b.konst(Width::new(64), 0x7fffffff);
            let v80 = b.select(v76, v78, v79);
            let v82 = b.select(v73, v80, v24);
            let v83 = b.extract(v66, 7, Width::new(9));
            let v84 = b.extract(v66, 6, Width::new(1));
            let v86 = b.konst(Width::new(1), 0x1);
            let v87 = b.konst(Width::new(1), 0x0);
            let v88 = b.select(v73, v86, v87);
            let v89 = b.bin(BinOp::Or, v84, v88);
            let v90 = b.extract(v66, 0, Width::new(6));
            let v91 = b.concat(v89, v90);
            let v92 = b.concat(v83, v91);
            b.set(FLAGS, v92);
            b.set(alu::ACC[s7 as usize], v82);
        }
        4 if w & 0xfe00 == 0xba00 => {
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let v8 = b.extract(v6, 0, Width::new(16));
            let v9 = b.get(M0);
            let v10 = b.extract(v9, 5, Width::new(1));
            let v11 = b.konst(Width::new(1), 0x1);
            let v12 = b.cmp(CmpOp::Eq, v10, v11);
            let v13 = b.extract(v8, 8, Width::new(8));
            let v14 = b.konst(Width::new(8), 0x0);
            let v15 = b.concat(v14, v13);
            let v17 = b.get(M0);
            let v18 = b.extract(v17, 6, Width::new(1));
            let v19 = b.konst(Width::new(1), 0x1);
            let v20 = b.cmp(CmpOp::Eq, v18, v19);
            let v22 = b.extract(v8, 0, Width::new(8));
            let v23 = b.konst(Width::new(8), 0x0);
            let v24 = b.concat(v23, v22);
            let v27 = b.select(v20, v24, v8);
            let v28 = b.select(v12, v15, v27);
            let v29 = b.sext(v8, Width::new(32));
            let v30 = b.sext(v28, Width::new(32));
            let v31 = b.bin(BinOp::Mul, v29, v30);
            b.set(X0, v8);
            b.set(Y0, v8);
            b.set(P0, v31);
            let v32 = b.extract(v31, 31, Width::new(1));
            let v33 = b.konst(Width::new(15), 0x0);
            let v34 = b.concat(v33, v32);
            b.set(PE0, v34);
        }
        4 if w & 0xfe00 == 0xbc00 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get([P0, P1][0x0u128 as usize]);
            let v9 = b.get([PE0, PE1][0x0u128 as usize]);
            let v10 = b.get([PS0, PS1][0x0u128 as usize]);
            let v11 = b.extract(v9, 0, Width::new(1));
            let v12 = b.concat(v11, v8);
            let v13 = b.extract(v10, 1, Width::new(1));
            let v14 = b.konst(Width::new(1), 0x1);
            let v15 = b.cmp(CmpOp::Eq, v13, v14);
            let v16 = b.extract(v10, 0, Width::new(1));
            let v17 = b.konst(Width::new(1), 0x1);
            let v18 = b.cmp(CmpOp::Eq, v16, v17);
            let v20 = b.konst(Width::new(2), 0x0);
            let v21 = b.concat(v12, v20);
            let v22 = b.sext(v21, Width::new(64));
            let v25 = b.konst(Width::new(1), 0x0);
            let v26 = b.concat(v12, v25);
            let v27 = b.sext(v26, Width::new(64));
            let v28 = b.select(v18, v22, v27);
            let v30 = b.extract(v10, 0, Width::new(1));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.cmp(CmpOp::Eq, v30, v31);
            let v34 = b.extract(v12, 1, Width::new(32));
            let v35 = b.sext(v34, Width::new(64));
            let v38 = b.sext(v12, Width::new(64));
            let v39 = b.select(v32, v35, v38);
            let v40 = b.select(v15, v28, v39);
            let v41 = b.get(alu::ACC[s7 as usize]);
            let v42 = b.get(FLAGS);
            let v43 = b.extract(v41, 0, Width::new(40));
            let v44 = b.konst(Width::new(1), 0x0);
            let v45 = b.concat(v44, v43);
            let v46 = b.extract(v40, 0, Width::new(40));
            let v47 = b.konst(Width::new(1), 0x0);
            let v48 = b.concat(v47, v46);
            let v49 = b.bin(BinOp::Add, v45, v48);
            let v50 = b.bin(BinOp::Xor, v45, v48);
            let v51 = b.not(v50);
            let v52 = b.bin(BinOp::Xor, v45, v49);
            let v53 = b.bin(BinOp::And, v51, v52);
            let v54 = b.extract(v42, 7, Width::new(1));
            let v55 = b.extract(v53, 39, Width::new(1));
            let v56 = b.bin(BinOp::Or, v54, v55);
            let v57 = b.extract(v49, 0, Width::new(40));
            let v58 = b.sext(v57, Width::new(64));
            let v59 = b.extract(v42, 8, Width::new(8));
            let v60 = b.extract(v42, 5, Width::new(2));
            let v61 = b.extract(v53, 39, Width::new(1));
            let v62 = b.extract(v49, 40, Width::new(1));
            let v63 = b.extract(v42, 0, Width::new(3));
            let v64 = b.concat(v62, v63);
            let v65 = b.concat(v61, v64);
            let v66 = b.concat(v60, v65);
            let v67 = b.concat(v56, v66);
            let v68 = b.concat(v59, v67);
            let v69 = b.get(M0);
            let v70 = b.konst(Width::new(64), 0x0);
            let v71 = b.cmp(CmpOp::Eq, v58, v70);
            let v72 = b.extract(v58, 0, Width::new(32));
            let v73 = b.sext(v72, Width::new(64));
            let v74 = b.cmp(CmpOp::Ne, v58, v73);
            let v75 = b.not(v74);
            let v76 = b.extract(v58, 31, Width::new(1));
            let v77 = b.extract(v58, 30, Width::new(1));
            let v78 = b.cmp(CmpOp::Ne, v76, v77);
            let v79 = b.and(v75, v78);
            let v80 = b.or(v71, v79);
            let v81 = b.extract(v68, 6, Width::new(10));
            let v83 = b.konst(Width::new(1), 0x1);
            let v84 = b.konst(Width::new(1), 0x0);
            let v85 = b.select(v74, v83, v84);
            let v86 = b.extract(v68, 3, Width::new(2));
            let v88 = b.konst(Width::new(1), 0x1);
            let v89 = b.konst(Width::new(1), 0x0);
            let v90 = b.select(v80, v88, v89);
            let v91 = b.extract(v58, 39, Width::new(1));
            let v93 = b.konst(Width::new(1), 0x1);
            let v94 = b.konst(Width::new(1), 0x0);
            let v95 = b.select(v71, v93, v94);
            let v96 = b.concat(v91, v95);
            let v97 = b.concat(v90, v96);
            let v98 = b.concat(v86, v97);
            let v99 = b.concat(v85, v98);
            let v100 = b.concat(v81, v99);
            let v101 = b.extract(v100, 5, Width::new(1));
            let v102 = b.konst(Width::new(1), 0x1);
            let v103 = b.cmp(CmpOp::Eq, v101, v102);
            let v104 = b.extract(v69, 1, Width::new(1));
            let v105 = b.konst(Width::new(1), 0x0);
            let v106 = b.cmp(CmpOp::Eq, v104, v105);
            let v107 = b.and(v103, v106);
            let v108 = b.extract(v58, 39, Width::new(1));
            let v109 = b.konst(Width::new(1), 0x1);
            let v110 = b.cmp(CmpOp::Eq, v108, v109);
            let v112 = b.konst(Width::new(64), 0xffffffff80000000);
            let v113 = b.konst(Width::new(64), 0x7fffffff);
            let v114 = b.select(v110, v112, v113);
            let v116 = b.select(v107, v114, v58);
            let v117 = b.extract(v100, 7, Width::new(9));
            let v118 = b.extract(v100, 6, Width::new(1));
            let v120 = b.konst(Width::new(1), 0x1);
            let v121 = b.konst(Width::new(1), 0x0);
            let v122 = b.select(v107, v120, v121);
            let v123 = b.bin(BinOp::Or, v118, v122);
            let v124 = b.extract(v100, 0, Width::new(6));
            let v125 = b.concat(v123, v124);
            let v126 = b.concat(v117, v125);
            b.set(FLAGS, v126);
            b.set(alu::ACC[s7 as usize], v116);
            let v127 = b.extract(v6, 0, Width::new(16));
            let v128 = b.get(M0);
            let v129 = b.extract(v128, 5, Width::new(1));
            let v130 = b.konst(Width::new(1), 0x1);
            let v131 = b.cmp(CmpOp::Eq, v129, v130);
            let v132 = b.extract(v127, 8, Width::new(8));
            let v133 = b.konst(Width::new(8), 0x0);
            let v134 = b.concat(v133, v132);
            let v136 = b.get(M0);
            let v137 = b.extract(v136, 6, Width::new(1));
            let v138 = b.konst(Width::new(1), 0x1);
            let v139 = b.cmp(CmpOp::Eq, v137, v138);
            let v141 = b.extract(v127, 0, Width::new(8));
            let v142 = b.konst(Width::new(8), 0x0);
            let v143 = b.concat(v142, v141);
            let v146 = b.select(v139, v143, v127);
            let v147 = b.select(v131, v134, v146);
            let v148 = b.sext(v127, Width::new(32));
            let v149 = b.sext(v147, Width::new(32));
            let v150 = b.bin(BinOp::Mul, v148, v149);
            b.set(X0, v127);
            b.set(Y0, v127);
            b.set(P0, v150);
            let v151 = b.extract(v150, 31, Width::new(1));
            let v152 = b.konst(Width::new(15), 0x0);
            let v153 = b.concat(v152, v151);
            b.set(PE0, v153);
        }
        4 if w & 0xfe00 == 0xbe00 => {
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (w >> 8) & 0x3;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v8, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.extract(v6, 0, Width::new(40));
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.concat(v14, v13);
            let v16 = b.bin(BinOp::Sub, v12, v15);
            let v17 = b.bin(BinOp::Xor, v12, v15);
            let v18 = b.bin(BinOp::Xor, v12, v16);
            let v19 = b.bin(BinOp::And, v17, v18);
            let v20 = b.extract(v9, 7, Width::new(1));
            let v21 = b.extract(v19, 39, Width::new(1));
            let v22 = b.bin(BinOp::Or, v20, v21);
            let v23 = b.extract(v16, 0, Width::new(40));
            let v24 = b.sext(v23, Width::new(64));
            let v25 = b.extract(v9, 8, Width::new(8));
            let v26 = b.extract(v9, 5, Width::new(2));
            let v27 = b.extract(v19, 39, Width::new(1));
            let v28 = b.extract(v16, 40, Width::new(1));
            let v29 = b.extract(v9, 0, Width::new(3));
            let v30 = b.concat(v28, v29);
            let v31 = b.concat(v27, v30);
            let v32 = b.concat(v26, v31);
            let v33 = b.concat(v22, v32);
            let v34 = b.concat(v25, v33);
            let v35 = b.konst(Width::new(64), 0x0);
            let v36 = b.cmp(CmpOp::Eq, v24, v35);
            let v37 = b.extract(v24, 0, Width::new(32));
            let v38 = b.sext(v37, Width::new(64));
            let v39 = b.cmp(CmpOp::Ne, v24, v38);
            let v40 = b.not(v39);
            let v41 = b.extract(v24, 31, Width::new(1));
            let v42 = b.extract(v24, 30, Width::new(1));
            let v43 = b.cmp(CmpOp::Ne, v41, v42);
            let v44 = b.and(v40, v43);
            let v45 = b.or(v36, v44);
            let v46 = b.extract(v34, 6, Width::new(10));
            let v48 = b.konst(Width::new(1), 0x1);
            let v49 = b.konst(Width::new(1), 0x0);
            let v50 = b.select(v39, v48, v49);
            let v51 = b.extract(v34, 3, Width::new(2));
            let v53 = b.konst(Width::new(1), 0x1);
            let v54 = b.konst(Width::new(1), 0x0);
            let v55 = b.select(v45, v53, v54);
            let v56 = b.extract(v24, 39, Width::new(1));
            let v58 = b.konst(Width::new(1), 0x1);
            let v59 = b.konst(Width::new(1), 0x0);
            let v60 = b.select(v36, v58, v59);
            let v61 = b.concat(v56, v60);
            let v62 = b.concat(v55, v61);
            let v63 = b.concat(v51, v62);
            let v64 = b.concat(v50, v63);
            let v65 = b.concat(v46, v64);
            b.set(FLAGS, v65);
        }
        5 if w & 0xfee0 == 0x8080 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.bin(BinOp::Or, v8, v6);
            let v10 = b.get(FLAGS);
            let v11 = b.konst(Width::new(64), 0x0);
            let v12 = b.cmp(CmpOp::Eq, v9, v11);
            let v13 = b.extract(v9, 0, Width::new(32));
            let v14 = b.sext(v13, Width::new(64));
            let v15 = b.cmp(CmpOp::Ne, v9, v14);
            let v16 = b.not(v15);
            let v17 = b.extract(v9, 31, Width::new(1));
            let v18 = b.extract(v9, 30, Width::new(1));
            let v19 = b.cmp(CmpOp::Ne, v17, v18);
            let v20 = b.and(v16, v19);
            let v21 = b.or(v12, v20);
            let v22 = b.extract(v10, 6, Width::new(10));
            let v24 = b.konst(Width::new(1), 0x1);
            let v25 = b.konst(Width::new(1), 0x0);
            let v26 = b.select(v15, v24, v25);
            let v27 = b.extract(v10, 3, Width::new(2));
            let v29 = b.konst(Width::new(1), 0x1);
            let v30 = b.konst(Width::new(1), 0x0);
            let v31 = b.select(v21, v29, v30);
            let v32 = b.extract(v9, 39, Width::new(1));
            let v34 = b.konst(Width::new(1), 0x1);
            let v35 = b.konst(Width::new(1), 0x0);
            let v36 = b.select(v12, v34, v35);
            let v37 = b.concat(v32, v36);
            let v38 = b.concat(v31, v37);
            let v39 = b.concat(v27, v38);
            let v40 = b.concat(v26, v39);
            let v41 = b.concat(v22, v40);
            b.set(FLAGS, v41);
            b.set(alu::ACC[s7 as usize], v9);
        }
        5 if w & 0xfee0 == 0x8280 => {
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (w >> 8) & 0x3;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.bin(BinOp::And, v8, v6);
            let v10 = b.get(FLAGS);
            let v11 = b.konst(Width::new(64), 0x0);
            let v12 = b.cmp(CmpOp::Eq, v9, v11);
            let v13 = b.extract(v9, 0, Width::new(32));
            let v14 = b.sext(v13, Width::new(64));
            let v15 = b.cmp(CmpOp::Ne, v9, v14);
            let v16 = b.not(v15);
            let v17 = b.extract(v9, 31, Width::new(1));
            let v18 = b.extract(v9, 30, Width::new(1));
            let v19 = b.cmp(CmpOp::Ne, v17, v18);
            let v20 = b.and(v16, v19);
            let v21 = b.or(v12, v20);
            let v22 = b.extract(v10, 6, Width::new(10));
            let v24 = b.konst(Width::new(1), 0x1);
            let v25 = b.konst(Width::new(1), 0x0);
            let v26 = b.select(v15, v24, v25);
            let v27 = b.extract(v10, 3, Width::new(2));
            let v29 = b.konst(Width::new(1), 0x1);
            let v30 = b.konst(Width::new(1), 0x0);
            let v31 = b.select(v21, v29, v30);
            let v32 = b.extract(v9, 39, Width::new(1));
            let v34 = b.konst(Width::new(1), 0x1);
            let v35 = b.konst(Width::new(1), 0x0);
            let v36 = b.select(v12, v34, v35);
            let v37 = b.concat(v32, v36);
            let v38 = b.concat(v31, v37);
            let v39 = b.concat(v27, v38);
            let v40 = b.concat(v26, v39);
            let v41 = b.concat(v22, v40);
            b.set(FLAGS, v41);
            b.set(alu::ACC[s7 as usize], v9);
        }
        5 if w & 0xfee0 == 0x8480 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.bin(BinOp::Xor, v8, v6);
            let v10 = b.get(FLAGS);
            let v11 = b.konst(Width::new(64), 0x0);
            let v12 = b.cmp(CmpOp::Eq, v9, v11);
            let v13 = b.extract(v9, 0, Width::new(32));
            let v14 = b.sext(v13, Width::new(64));
            let v15 = b.cmp(CmpOp::Ne, v9, v14);
            let v16 = b.not(v15);
            let v17 = b.extract(v9, 31, Width::new(1));
            let v18 = b.extract(v9, 30, Width::new(1));
            let v19 = b.cmp(CmpOp::Ne, v17, v18);
            let v20 = b.and(v16, v19);
            let v21 = b.or(v12, v20);
            let v22 = b.extract(v10, 6, Width::new(10));
            let v24 = b.konst(Width::new(1), 0x1);
            let v25 = b.konst(Width::new(1), 0x0);
            let v26 = b.select(v15, v24, v25);
            let v27 = b.extract(v10, 3, Width::new(2));
            let v29 = b.konst(Width::new(1), 0x1);
            let v30 = b.konst(Width::new(1), 0x0);
            let v31 = b.select(v21, v29, v30);
            let v32 = b.extract(v9, 39, Width::new(1));
            let v34 = b.konst(Width::new(1), 0x1);
            let v35 = b.konst(Width::new(1), 0x0);
            let v36 = b.select(v12, v34, v35);
            let v37 = b.concat(v32, v36);
            let v38 = b.concat(v31, v37);
            let v39 = b.concat(v27, v38);
            let v40 = b.concat(v26, v39);
            let v41 = b.concat(v22, v40);
            b.set(FLAGS, v41);
            b.set(alu::ACC[s7 as usize], v9);
        }
        5 if w & 0xfee0 == 0x8680 => {
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.sext(v5, Width::new(64));
            let s7: u128 = (w >> 8) & 0x3;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v8, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.extract(v6, 0, Width::new(40));
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.concat(v14, v13);
            let v16 = b.bin(BinOp::Add, v12, v15);
            let v17 = b.bin(BinOp::Xor, v12, v15);
            let v18 = b.not(v17);
            let v19 = b.bin(BinOp::Xor, v12, v16);
            let v20 = b.bin(BinOp::And, v18, v19);
            let v21 = b.extract(v9, 7, Width::new(1));
            let v22 = b.extract(v20, 39, Width::new(1));
            let v23 = b.bin(BinOp::Or, v21, v22);
            let v24 = b.extract(v16, 0, Width::new(40));
            let v25 = b.sext(v24, Width::new(64));
            let v26 = b.extract(v9, 8, Width::new(8));
            let v27 = b.extract(v9, 5, Width::new(2));
            let v28 = b.extract(v20, 39, Width::new(1));
            let v29 = b.extract(v16, 40, Width::new(1));
            let v30 = b.extract(v9, 0, Width::new(3));
            let v31 = b.concat(v29, v30);
            let v32 = b.concat(v28, v31);
            let v33 = b.concat(v27, v32);
            let v34 = b.concat(v23, v33);
            let v35 = b.concat(v26, v34);
            let v36 = b.get(M0);
            let v37 = b.konst(Width::new(64), 0x0);
            let v38 = b.cmp(CmpOp::Eq, v25, v37);
            let v39 = b.extract(v25, 0, Width::new(32));
            let v40 = b.sext(v39, Width::new(64));
            let v41 = b.cmp(CmpOp::Ne, v25, v40);
            let v42 = b.not(v41);
            let v43 = b.extract(v25, 31, Width::new(1));
            let v44 = b.extract(v25, 30, Width::new(1));
            let v45 = b.cmp(CmpOp::Ne, v43, v44);
            let v46 = b.and(v42, v45);
            let v47 = b.or(v38, v46);
            let v48 = b.extract(v35, 6, Width::new(10));
            let v50 = b.konst(Width::new(1), 0x1);
            let v51 = b.konst(Width::new(1), 0x0);
            let v52 = b.select(v41, v50, v51);
            let v53 = b.extract(v35, 3, Width::new(2));
            let v55 = b.konst(Width::new(1), 0x1);
            let v56 = b.konst(Width::new(1), 0x0);
            let v57 = b.select(v47, v55, v56);
            let v58 = b.extract(v25, 39, Width::new(1));
            let v60 = b.konst(Width::new(1), 0x1);
            let v61 = b.konst(Width::new(1), 0x0);
            let v62 = b.select(v38, v60, v61);
            let v63 = b.concat(v58, v62);
            let v64 = b.concat(v57, v63);
            let v65 = b.concat(v53, v64);
            let v66 = b.concat(v52, v65);
            let v67 = b.concat(v48, v66);
            let v68 = b.extract(v67, 5, Width::new(1));
            let v69 = b.konst(Width::new(1), 0x1);
            let v70 = b.cmp(CmpOp::Eq, v68, v69);
            let v71 = b.extract(v36, 1, Width::new(1));
            let v72 = b.konst(Width::new(1), 0x0);
            let v73 = b.cmp(CmpOp::Eq, v71, v72);
            let v74 = b.and(v70, v73);
            let v75 = b.extract(v25, 39, Width::new(1));
            let v76 = b.konst(Width::new(1), 0x1);
            let v77 = b.cmp(CmpOp::Eq, v75, v76);
            let v79 = b.konst(Width::new(64), 0xffffffff80000000);
            let v80 = b.konst(Width::new(64), 0x7fffffff);
            let v81 = b.select(v77, v79, v80);
            let v83 = b.select(v74, v81, v25);
            let v84 = b.extract(v67, 7, Width::new(9));
            let v85 = b.extract(v67, 6, Width::new(1));
            let v87 = b.konst(Width::new(1), 0x1);
            let v88 = b.konst(Width::new(1), 0x0);
            let v89 = b.select(v74, v87, v88);
            let v90 = b.bin(BinOp::Or, v85, v89);
            let v91 = b.extract(v67, 0, Width::new(6));
            let v92 = b.concat(v90, v91);
            let v93 = b.concat(v84, v92);
            b.set(FLAGS, v93);
            b.set(alu::ACC[s7 as usize], v83);
        }
        5 if w & 0xfee0 == 0x8880 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v8, 1, Width::new(15));
            let v10 = b.get(alu::ACC[s7 as usize]);
            let v11 = b.extract(v10, 0, Width::new(16));
            let v12 = b.extract(v6, 0, Width::new(16));
            let v13 = b.bin(BinOp::And, v11, v12);
            let v14 = b.konst(Width::new(16), 0x0);
            let v15 = b.cmp(CmpOp::Eq, v13, v14);
            let v17 = b.konst(Width::new(1), 0x1);
            let v18 = b.konst(Width::new(1), 0x0);
            let v19 = b.select(v15, v17, v18);
            let v20 = b.concat(v9, v19);
            b.set(FLAGS, v20);
        }
        5 if w & 0xfee0 == 0x8a80 => {
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (w >> 8) & 0x3;
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v8, 1, Width::new(15));
            let v10 = b.get(alu::ACC[s7 as usize]);
            let v11 = b.extract(v10, 0, Width::new(16));
            let v12 = b.extract(v6, 0, Width::new(16));
            let v13 = b.not(v12);
            let v14 = b.bin(BinOp::And, v11, v13);
            let v15 = b.konst(Width::new(16), 0x0);
            let v16 = b.cmp(CmpOp::Eq, v14, v15);
            let v18 = b.konst(Width::new(1), 0x1);
            let v19 = b.konst(Width::new(1), 0x0);
            let v20 = b.select(v16, v18, v19);
            let v21 = b.concat(v9, v20);
            b.set(FLAGS, v21);
        }
        5 if w & 0xfee0 == 0x8c80 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.sext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v8, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.extract(v6, 0, Width::new(40));
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.concat(v14, v13);
            let v16 = b.bin(BinOp::Sub, v12, v15);
            let v17 = b.bin(BinOp::Xor, v12, v15);
            let v18 = b.bin(BinOp::Xor, v12, v16);
            let v19 = b.bin(BinOp::And, v17, v18);
            let v20 = b.extract(v9, 7, Width::new(1));
            let v21 = b.extract(v19, 39, Width::new(1));
            let v22 = b.bin(BinOp::Or, v20, v21);
            let v23 = b.extract(v16, 0, Width::new(40));
            let v24 = b.sext(v23, Width::new(64));
            let v25 = b.extract(v9, 8, Width::new(8));
            let v26 = b.extract(v9, 5, Width::new(2));
            let v27 = b.extract(v19, 39, Width::new(1));
            let v28 = b.extract(v16, 40, Width::new(1));
            let v29 = b.extract(v9, 0, Width::new(3));
            let v30 = b.concat(v28, v29);
            let v31 = b.concat(v27, v30);
            let v32 = b.concat(v26, v31);
            let v33 = b.concat(v22, v32);
            let v34 = b.concat(v25, v33);
            let v35 = b.konst(Width::new(64), 0x0);
            let v36 = b.cmp(CmpOp::Eq, v24, v35);
            let v37 = b.extract(v24, 0, Width::new(32));
            let v38 = b.sext(v37, Width::new(64));
            let v39 = b.cmp(CmpOp::Ne, v24, v38);
            let v40 = b.not(v39);
            let v41 = b.extract(v24, 31, Width::new(1));
            let v42 = b.extract(v24, 30, Width::new(1));
            let v43 = b.cmp(CmpOp::Ne, v41, v42);
            let v44 = b.and(v40, v43);
            let v45 = b.or(v36, v44);
            let v46 = b.extract(v34, 6, Width::new(10));
            let v48 = b.konst(Width::new(1), 0x1);
            let v49 = b.konst(Width::new(1), 0x0);
            let v50 = b.select(v39, v48, v49);
            let v51 = b.extract(v34, 3, Width::new(2));
            let v53 = b.konst(Width::new(1), 0x1);
            let v54 = b.konst(Width::new(1), 0x0);
            let v55 = b.select(v45, v53, v54);
            let v56 = b.extract(v24, 39, Width::new(1));
            let v58 = b.konst(Width::new(1), 0x1);
            let v59 = b.konst(Width::new(1), 0x0);
            let v60 = b.select(v36, v58, v59);
            let v61 = b.concat(v56, v60);
            let v62 = b.concat(v55, v61);
            let v63 = b.concat(v51, v62);
            let v64 = b.concat(v50, v63);
            let v65 = b.concat(v46, v64);
            b.set(FLAGS, v65);
        }
        5 if w & 0xfee0 == 0x8e80 => {
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.sext(v5, Width::new(64));
            let s7: u128 = (w >> 8) & 0x3;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v8, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.extract(v6, 0, Width::new(40));
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.concat(v14, v13);
            let v16 = b.bin(BinOp::Sub, v12, v15);
            let v17 = b.bin(BinOp::Xor, v12, v15);
            let v18 = b.bin(BinOp::Xor, v12, v16);
            let v19 = b.bin(BinOp::And, v17, v18);
            let v20 = b.extract(v9, 7, Width::new(1));
            let v21 = b.extract(v19, 39, Width::new(1));
            let v22 = b.bin(BinOp::Or, v20, v21);
            let v23 = b.extract(v16, 0, Width::new(40));
            let v24 = b.sext(v23, Width::new(64));
            let v25 = b.extract(v9, 8, Width::new(8));
            let v26 = b.extract(v9, 5, Width::new(2));
            let v27 = b.extract(v19, 39, Width::new(1));
            let v28 = b.extract(v16, 40, Width::new(1));
            let v29 = b.extract(v9, 0, Width::new(3));
            let v30 = b.concat(v28, v29);
            let v31 = b.concat(v27, v30);
            let v32 = b.concat(v26, v31);
            let v33 = b.concat(v22, v32);
            let v34 = b.concat(v25, v33);
            let v35 = b.get(M0);
            let v36 = b.konst(Width::new(64), 0x0);
            let v37 = b.cmp(CmpOp::Eq, v24, v36);
            let v38 = b.extract(v24, 0, Width::new(32));
            let v39 = b.sext(v38, Width::new(64));
            let v40 = b.cmp(CmpOp::Ne, v24, v39);
            let v41 = b.not(v40);
            let v42 = b.extract(v24, 31, Width::new(1));
            let v43 = b.extract(v24, 30, Width::new(1));
            let v44 = b.cmp(CmpOp::Ne, v42, v43);
            let v45 = b.and(v41, v44);
            let v46 = b.or(v37, v45);
            let v47 = b.extract(v34, 6, Width::new(10));
            let v49 = b.konst(Width::new(1), 0x1);
            let v50 = b.konst(Width::new(1), 0x0);
            let v51 = b.select(v40, v49, v50);
            let v52 = b.extract(v34, 3, Width::new(2));
            let v54 = b.konst(Width::new(1), 0x1);
            let v55 = b.konst(Width::new(1), 0x0);
            let v56 = b.select(v46, v54, v55);
            let v57 = b.extract(v24, 39, Width::new(1));
            let v59 = b.konst(Width::new(1), 0x1);
            let v60 = b.konst(Width::new(1), 0x0);
            let v61 = b.select(v37, v59, v60);
            let v62 = b.concat(v57, v61);
            let v63 = b.concat(v56, v62);
            let v64 = b.concat(v52, v63);
            let v65 = b.concat(v51, v64);
            let v66 = b.concat(v47, v65);
            let v67 = b.extract(v66, 5, Width::new(1));
            let v68 = b.konst(Width::new(1), 0x1);
            let v69 = b.cmp(CmpOp::Eq, v67, v68);
            let v70 = b.extract(v35, 1, Width::new(1));
            let v71 = b.konst(Width::new(1), 0x0);
            let v72 = b.cmp(CmpOp::Eq, v70, v71);
            let v73 = b.and(v69, v72);
            let v74 = b.extract(v24, 39, Width::new(1));
            let v75 = b.konst(Width::new(1), 0x1);
            let v76 = b.cmp(CmpOp::Eq, v74, v75);
            let v78 = b.konst(Width::new(64), 0xffffffff80000000);
            let v79 = b.konst(Width::new(64), 0x7fffffff);
            let v80 = b.select(v76, v78, v79);
            let v82 = b.select(v73, v80, v24);
            let v83 = b.extract(v66, 7, Width::new(9));
            let v84 = b.extract(v66, 6, Width::new(1));
            let v86 = b.konst(Width::new(1), 0x1);
            let v87 = b.konst(Width::new(1), 0x0);
            let v88 = b.select(v73, v86, v87);
            let v89 = b.bin(BinOp::Or, v84, v88);
            let v90 = b.extract(v66, 0, Width::new(6));
            let v91 = b.concat(v89, v90);
            let v92 = b.concat(v83, v91);
            b.set(FLAGS, v92);
            b.set(alu::ACC[s7 as usize], v82);
        }
        5 if w & 0xfee0 == 0x9080 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get([P0, P1][0x0u128 as usize]);
            let v9 = b.get([PE0, PE1][0x0u128 as usize]);
            let v10 = b.get([PS0, PS1][0x0u128 as usize]);
            let v11 = b.extract(v9, 0, Width::new(1));
            let v12 = b.concat(v11, v8);
            let v13 = b.extract(v10, 1, Width::new(1));
            let v14 = b.konst(Width::new(1), 0x1);
            let v15 = b.cmp(CmpOp::Eq, v13, v14);
            let v16 = b.extract(v10, 0, Width::new(1));
            let v17 = b.konst(Width::new(1), 0x1);
            let v18 = b.cmp(CmpOp::Eq, v16, v17);
            let v20 = b.konst(Width::new(2), 0x0);
            let v21 = b.concat(v12, v20);
            let v22 = b.sext(v21, Width::new(64));
            let v25 = b.konst(Width::new(1), 0x0);
            let v26 = b.concat(v12, v25);
            let v27 = b.sext(v26, Width::new(64));
            let v28 = b.select(v18, v22, v27);
            let v30 = b.extract(v10, 0, Width::new(1));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.cmp(CmpOp::Eq, v30, v31);
            let v34 = b.extract(v12, 1, Width::new(32));
            let v35 = b.sext(v34, Width::new(64));
            let v38 = b.sext(v12, Width::new(64));
            let v39 = b.select(v32, v35, v38);
            let v40 = b.select(v15, v28, v39);
            let v41 = b.get(alu::ACC[s7 as usize]);
            let v42 = b.get(FLAGS);
            let v43 = b.extract(v41, 0, Width::new(40));
            let v44 = b.konst(Width::new(1), 0x0);
            let v45 = b.concat(v44, v43);
            let v46 = b.extract(v40, 0, Width::new(40));
            let v47 = b.konst(Width::new(1), 0x0);
            let v48 = b.concat(v47, v46);
            let v49 = b.bin(BinOp::Sub, v45, v48);
            let v50 = b.bin(BinOp::Xor, v45, v48);
            let v51 = b.bin(BinOp::Xor, v45, v49);
            let v52 = b.bin(BinOp::And, v50, v51);
            let v53 = b.extract(v42, 7, Width::new(1));
            let v54 = b.extract(v52, 39, Width::new(1));
            let v55 = b.bin(BinOp::Or, v53, v54);
            let v56 = b.extract(v49, 0, Width::new(40));
            let v57 = b.sext(v56, Width::new(64));
            let v58 = b.extract(v42, 8, Width::new(8));
            let v59 = b.extract(v42, 5, Width::new(2));
            let v60 = b.extract(v52, 39, Width::new(1));
            let v61 = b.extract(v49, 40, Width::new(1));
            let v62 = b.extract(v42, 0, Width::new(3));
            let v63 = b.concat(v61, v62);
            let v64 = b.concat(v60, v63);
            let v65 = b.concat(v59, v64);
            let v66 = b.concat(v55, v65);
            let v67 = b.concat(v58, v66);
            let v68 = b.get(M0);
            let v69 = b.konst(Width::new(64), 0x0);
            let v70 = b.cmp(CmpOp::Eq, v57, v69);
            let v71 = b.extract(v57, 0, Width::new(32));
            let v72 = b.sext(v71, Width::new(64));
            let v73 = b.cmp(CmpOp::Ne, v57, v72);
            let v74 = b.not(v73);
            let v75 = b.extract(v57, 31, Width::new(1));
            let v76 = b.extract(v57, 30, Width::new(1));
            let v77 = b.cmp(CmpOp::Ne, v75, v76);
            let v78 = b.and(v74, v77);
            let v79 = b.or(v70, v78);
            let v80 = b.extract(v67, 6, Width::new(10));
            let v82 = b.konst(Width::new(1), 0x1);
            let v83 = b.konst(Width::new(1), 0x0);
            let v84 = b.select(v73, v82, v83);
            let v85 = b.extract(v67, 3, Width::new(2));
            let v87 = b.konst(Width::new(1), 0x1);
            let v88 = b.konst(Width::new(1), 0x0);
            let v89 = b.select(v79, v87, v88);
            let v90 = b.extract(v57, 39, Width::new(1));
            let v92 = b.konst(Width::new(1), 0x1);
            let v93 = b.konst(Width::new(1), 0x0);
            let v94 = b.select(v70, v92, v93);
            let v95 = b.concat(v90, v94);
            let v96 = b.concat(v89, v95);
            let v97 = b.concat(v85, v96);
            let v98 = b.concat(v84, v97);
            let v99 = b.concat(v80, v98);
            let v100 = b.extract(v99, 5, Width::new(1));
            let v101 = b.konst(Width::new(1), 0x1);
            let v102 = b.cmp(CmpOp::Eq, v100, v101);
            let v103 = b.extract(v68, 1, Width::new(1));
            let v104 = b.konst(Width::new(1), 0x0);
            let v105 = b.cmp(CmpOp::Eq, v103, v104);
            let v106 = b.and(v102, v105);
            let v107 = b.extract(v57, 39, Width::new(1));
            let v108 = b.konst(Width::new(1), 0x1);
            let v109 = b.cmp(CmpOp::Eq, v107, v108);
            let v111 = b.konst(Width::new(64), 0xffffffff80000000);
            let v112 = b.konst(Width::new(64), 0x7fffffff);
            let v113 = b.select(v109, v111, v112);
            let v115 = b.select(v106, v113, v57);
            let v116 = b.extract(v99, 7, Width::new(9));
            let v117 = b.extract(v99, 6, Width::new(1));
            let v119 = b.konst(Width::new(1), 0x1);
            let v120 = b.konst(Width::new(1), 0x0);
            let v121 = b.select(v106, v119, v120);
            let v122 = b.bin(BinOp::Or, v117, v121);
            let v123 = b.extract(v99, 0, Width::new(6));
            let v124 = b.concat(v122, v123);
            let v125 = b.concat(v116, v124);
            b.set(FLAGS, v125);
            b.set(alu::ACC[s7 as usize], v115);
            let v126 = b.extract(v6, 0, Width::new(16));
            let v127 = b.get(Y0);
            let v128 = b.get(M0);
            let v129 = b.extract(v128, 5, Width::new(1));
            let v130 = b.konst(Width::new(1), 0x1);
            let v131 = b.cmp(CmpOp::Eq, v129, v130);
            let v132 = b.extract(v127, 8, Width::new(8));
            let v133 = b.konst(Width::new(8), 0x0);
            let v134 = b.concat(v133, v132);
            let v136 = b.get(M0);
            let v137 = b.extract(v136, 6, Width::new(1));
            let v138 = b.konst(Width::new(1), 0x1);
            let v139 = b.cmp(CmpOp::Eq, v137, v138);
            let v141 = b.extract(v127, 0, Width::new(8));
            let v142 = b.konst(Width::new(8), 0x0);
            let v143 = b.concat(v142, v141);
            let v146 = b.select(v139, v143, v127);
            let v147 = b.select(v131, v134, v146);
            let v148 = b.sext(v126, Width::new(32));
            let v149 = b.sext(v147, Width::new(32));
            let v150 = b.bin(BinOp::Mul, v148, v149);
            b.set(X0, v126);
            b.set(P0, v150);
            let v151 = b.extract(v150, 31, Width::new(1));
            let v152 = b.konst(Width::new(15), 0x0);
            let v153 = b.concat(v152, v151);
            b.set(PE0, v153);
        }
        5 if w & 0xfee0 == 0x9280 => {
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.konst(Width::new(16), 0x0);
            let v7 = b.concat(v5, v6);
            let v8 = b.sext(v7, Width::new(64));
            let s9: u128 = (w >> 8) & 0x3;
            let v10 = b.get(alu::ACC[s9 as usize]);
            let v11 = b.get(FLAGS);
            let v12 = b.extract(v10, 0, Width::new(40));
            let v13 = b.konst(Width::new(1), 0x0);
            let v14 = b.concat(v13, v12);
            let v15 = b.extract(v8, 0, Width::new(40));
            let v16 = b.konst(Width::new(1), 0x0);
            let v17 = b.concat(v16, v15);
            let v18 = b.bin(BinOp::Add, v14, v17);
            let v19 = b.bin(BinOp::Xor, v14, v17);
            let v20 = b.not(v19);
            let v21 = b.bin(BinOp::Xor, v14, v18);
            let v22 = b.bin(BinOp::And, v20, v21);
            let v23 = b.extract(v11, 7, Width::new(1));
            let v24 = b.extract(v22, 39, Width::new(1));
            let v25 = b.bin(BinOp::Or, v23, v24);
            let v26 = b.extract(v18, 0, Width::new(40));
            let v27 = b.sext(v26, Width::new(64));
            let v28 = b.extract(v11, 8, Width::new(8));
            let v29 = b.extract(v11, 5, Width::new(2));
            let v30 = b.extract(v22, 39, Width::new(1));
            let v31 = b.extract(v18, 40, Width::new(1));
            let v32 = b.extract(v11, 0, Width::new(3));
            let v33 = b.concat(v31, v32);
            let v34 = b.concat(v30, v33);
            let v35 = b.concat(v29, v34);
            let v36 = b.concat(v25, v35);
            let v37 = b.concat(v28, v36);
            let v38 = b.get(M0);
            let v39 = b.konst(Width::new(64), 0x0);
            let v40 = b.cmp(CmpOp::Eq, v27, v39);
            let v41 = b.extract(v27, 0, Width::new(32));
            let v42 = b.sext(v41, Width::new(64));
            let v43 = b.cmp(CmpOp::Ne, v27, v42);
            let v44 = b.not(v43);
            let v45 = b.extract(v27, 31, Width::new(1));
            let v46 = b.extract(v27, 30, Width::new(1));
            let v47 = b.cmp(CmpOp::Ne, v45, v46);
            let v48 = b.and(v44, v47);
            let v49 = b.or(v40, v48);
            let v50 = b.extract(v37, 6, Width::new(10));
            let v52 = b.konst(Width::new(1), 0x1);
            let v53 = b.konst(Width::new(1), 0x0);
            let v54 = b.select(v43, v52, v53);
            let v55 = b.extract(v37, 3, Width::new(2));
            let v57 = b.konst(Width::new(1), 0x1);
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.select(v49, v57, v58);
            let v60 = b.extract(v27, 39, Width::new(1));
            let v62 = b.konst(Width::new(1), 0x1);
            let v63 = b.konst(Width::new(1), 0x0);
            let v64 = b.select(v40, v62, v63);
            let v65 = b.concat(v60, v64);
            let v66 = b.concat(v59, v65);
            let v67 = b.concat(v55, v66);
            let v68 = b.concat(v54, v67);
            let v69 = b.concat(v50, v68);
            let v70 = b.extract(v69, 5, Width::new(1));
            let v71 = b.konst(Width::new(1), 0x1);
            let v72 = b.cmp(CmpOp::Eq, v70, v71);
            let v73 = b.extract(v38, 1, Width::new(1));
            let v74 = b.konst(Width::new(1), 0x0);
            let v75 = b.cmp(CmpOp::Eq, v73, v74);
            let v76 = b.and(v72, v75);
            let v77 = b.extract(v27, 39, Width::new(1));
            let v78 = b.konst(Width::new(1), 0x1);
            let v79 = b.cmp(CmpOp::Eq, v77, v78);
            let v81 = b.konst(Width::new(64), 0xffffffff80000000);
            let v82 = b.konst(Width::new(64), 0x7fffffff);
            let v83 = b.select(v79, v81, v82);
            let v85 = b.select(v76, v83, v27);
            let v86 = b.extract(v69, 7, Width::new(9));
            let v87 = b.extract(v69, 6, Width::new(1));
            let v89 = b.konst(Width::new(1), 0x1);
            let v90 = b.konst(Width::new(1), 0x0);
            let v91 = b.select(v76, v89, v90);
            let v92 = b.bin(BinOp::Or, v87, v91);
            let v93 = b.extract(v69, 0, Width::new(6));
            let v94 = b.concat(v92, v93);
            let v95 = b.concat(v86, v94);
            b.set(FLAGS, v95);
            b.set(alu::ACC[s9 as usize], v85);
        }
        5 if w & 0xfee0 == 0x9480 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v8, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.extract(v6, 0, Width::new(40));
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.concat(v14, v13);
            let v16 = b.bin(BinOp::Add, v12, v15);
            let v17 = b.bin(BinOp::Xor, v12, v15);
            let v18 = b.not(v17);
            let v19 = b.bin(BinOp::Xor, v12, v16);
            let v20 = b.bin(BinOp::And, v18, v19);
            let v21 = b.extract(v9, 7, Width::new(1));
            let v22 = b.extract(v20, 39, Width::new(1));
            let v23 = b.bin(BinOp::Or, v21, v22);
            let v24 = b.extract(v16, 0, Width::new(40));
            let v25 = b.sext(v24, Width::new(64));
            let v26 = b.extract(v9, 8, Width::new(8));
            let v27 = b.extract(v9, 5, Width::new(2));
            let v28 = b.extract(v20, 39, Width::new(1));
            let v29 = b.extract(v16, 40, Width::new(1));
            let v30 = b.extract(v9, 0, Width::new(3));
            let v31 = b.concat(v29, v30);
            let v32 = b.concat(v28, v31);
            let v33 = b.concat(v27, v32);
            let v34 = b.concat(v23, v33);
            let v35 = b.concat(v26, v34);
            let v36 = b.get(M0);
            let v37 = b.konst(Width::new(64), 0x0);
            let v38 = b.cmp(CmpOp::Eq, v25, v37);
            let v39 = b.extract(v25, 0, Width::new(32));
            let v40 = b.sext(v39, Width::new(64));
            let v41 = b.cmp(CmpOp::Ne, v25, v40);
            let v42 = b.not(v41);
            let v43 = b.extract(v25, 31, Width::new(1));
            let v44 = b.extract(v25, 30, Width::new(1));
            let v45 = b.cmp(CmpOp::Ne, v43, v44);
            let v46 = b.and(v42, v45);
            let v47 = b.or(v38, v46);
            let v48 = b.extract(v35, 6, Width::new(10));
            let v50 = b.konst(Width::new(1), 0x1);
            let v51 = b.konst(Width::new(1), 0x0);
            let v52 = b.select(v41, v50, v51);
            let v53 = b.extract(v35, 3, Width::new(2));
            let v55 = b.konst(Width::new(1), 0x1);
            let v56 = b.konst(Width::new(1), 0x0);
            let v57 = b.select(v47, v55, v56);
            let v58 = b.extract(v25, 39, Width::new(1));
            let v60 = b.konst(Width::new(1), 0x1);
            let v61 = b.konst(Width::new(1), 0x0);
            let v62 = b.select(v38, v60, v61);
            let v63 = b.concat(v58, v62);
            let v64 = b.concat(v57, v63);
            let v65 = b.concat(v53, v64);
            let v66 = b.concat(v52, v65);
            let v67 = b.concat(v48, v66);
            let v68 = b.extract(v67, 5, Width::new(1));
            let v69 = b.konst(Width::new(1), 0x1);
            let v70 = b.cmp(CmpOp::Eq, v68, v69);
            let v71 = b.extract(v36, 1, Width::new(1));
            let v72 = b.konst(Width::new(1), 0x0);
            let v73 = b.cmp(CmpOp::Eq, v71, v72);
            let v74 = b.and(v70, v73);
            let v75 = b.extract(v25, 39, Width::new(1));
            let v76 = b.konst(Width::new(1), 0x1);
            let v77 = b.cmp(CmpOp::Eq, v75, v76);
            let v79 = b.konst(Width::new(64), 0xffffffff80000000);
            let v80 = b.konst(Width::new(64), 0x7fffffff);
            let v81 = b.select(v77, v79, v80);
            let v83 = b.select(v74, v81, v25);
            let v84 = b.extract(v67, 7, Width::new(9));
            let v85 = b.extract(v67, 6, Width::new(1));
            let v87 = b.konst(Width::new(1), 0x1);
            let v88 = b.konst(Width::new(1), 0x0);
            let v89 = b.select(v74, v87, v88);
            let v90 = b.bin(BinOp::Or, v85, v89);
            let v91 = b.extract(v67, 0, Width::new(6));
            let v92 = b.concat(v90, v91);
            let v93 = b.concat(v84, v92);
            b.set(FLAGS, v93);
            b.set(alu::ACC[s7 as usize], v83);
        }
        5 if w & 0xfee0 == 0x9680 => {
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.konst(Width::new(16), 0x0);
            let v7 = b.concat(v5, v6);
            let v8 = b.sext(v7, Width::new(64));
            let s9: u128 = (w >> 8) & 0x3;
            let v10 = b.get(alu::ACC[s9 as usize]);
            let v11 = b.get(FLAGS);
            let v12 = b.extract(v10, 0, Width::new(40));
            let v13 = b.konst(Width::new(1), 0x0);
            let v14 = b.concat(v13, v12);
            let v15 = b.extract(v8, 0, Width::new(40));
            let v16 = b.konst(Width::new(1), 0x0);
            let v17 = b.concat(v16, v15);
            let v18 = b.bin(BinOp::Sub, v14, v17);
            let v19 = b.bin(BinOp::Xor, v14, v17);
            let v20 = b.bin(BinOp::Xor, v14, v18);
            let v21 = b.bin(BinOp::And, v19, v20);
            let v22 = b.extract(v11, 7, Width::new(1));
            let v23 = b.extract(v21, 39, Width::new(1));
            let v24 = b.bin(BinOp::Or, v22, v23);
            let v25 = b.extract(v18, 0, Width::new(40));
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.extract(v11, 8, Width::new(8));
            let v28 = b.extract(v11, 5, Width::new(2));
            let v29 = b.extract(v21, 39, Width::new(1));
            let v30 = b.extract(v18, 40, Width::new(1));
            let v31 = b.extract(v11, 0, Width::new(3));
            let v32 = b.concat(v30, v31);
            let v33 = b.concat(v29, v32);
            let v34 = b.concat(v28, v33);
            let v35 = b.concat(v24, v34);
            let v36 = b.concat(v27, v35);
            let v37 = b.get(M0);
            let v38 = b.konst(Width::new(64), 0x0);
            let v39 = b.cmp(CmpOp::Eq, v26, v38);
            let v40 = b.extract(v26, 0, Width::new(32));
            let v41 = b.sext(v40, Width::new(64));
            let v42 = b.cmp(CmpOp::Ne, v26, v41);
            let v43 = b.not(v42);
            let v44 = b.extract(v26, 31, Width::new(1));
            let v45 = b.extract(v26, 30, Width::new(1));
            let v46 = b.cmp(CmpOp::Ne, v44, v45);
            let v47 = b.and(v43, v46);
            let v48 = b.or(v39, v47);
            let v49 = b.extract(v36, 6, Width::new(10));
            let v51 = b.konst(Width::new(1), 0x1);
            let v52 = b.konst(Width::new(1), 0x0);
            let v53 = b.select(v42, v51, v52);
            let v54 = b.extract(v36, 3, Width::new(2));
            let v56 = b.konst(Width::new(1), 0x1);
            let v57 = b.konst(Width::new(1), 0x0);
            let v58 = b.select(v48, v56, v57);
            let v59 = b.extract(v26, 39, Width::new(1));
            let v61 = b.konst(Width::new(1), 0x1);
            let v62 = b.konst(Width::new(1), 0x0);
            let v63 = b.select(v39, v61, v62);
            let v64 = b.concat(v59, v63);
            let v65 = b.concat(v58, v64);
            let v66 = b.concat(v54, v65);
            let v67 = b.concat(v53, v66);
            let v68 = b.concat(v49, v67);
            let v69 = b.extract(v68, 5, Width::new(1));
            let v70 = b.konst(Width::new(1), 0x1);
            let v71 = b.cmp(CmpOp::Eq, v69, v70);
            let v72 = b.extract(v37, 1, Width::new(1));
            let v73 = b.konst(Width::new(1), 0x0);
            let v74 = b.cmp(CmpOp::Eq, v72, v73);
            let v75 = b.and(v71, v74);
            let v76 = b.extract(v26, 39, Width::new(1));
            let v77 = b.konst(Width::new(1), 0x1);
            let v78 = b.cmp(CmpOp::Eq, v76, v77);
            let v80 = b.konst(Width::new(64), 0xffffffff80000000);
            let v81 = b.konst(Width::new(64), 0x7fffffff);
            let v82 = b.select(v78, v80, v81);
            let v84 = b.select(v75, v82, v26);
            let v85 = b.extract(v68, 7, Width::new(9));
            let v86 = b.extract(v68, 6, Width::new(1));
            let v88 = b.konst(Width::new(1), 0x1);
            let v89 = b.konst(Width::new(1), 0x0);
            let v90 = b.select(v75, v88, v89);
            let v91 = b.bin(BinOp::Or, v86, v90);
            let v92 = b.extract(v68, 0, Width::new(6));
            let v93 = b.concat(v91, v92);
            let v94 = b.concat(v85, v93);
            b.set(FLAGS, v94);
            b.set(alu::ACC[s9 as usize], v84);
        }
        5 if w & 0xfee0 == 0x9880 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v8, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.extract(v6, 0, Width::new(40));
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.concat(v14, v13);
            let v16 = b.bin(BinOp::Sub, v12, v15);
            let v17 = b.bin(BinOp::Xor, v12, v15);
            let v18 = b.bin(BinOp::Xor, v12, v16);
            let v19 = b.bin(BinOp::And, v17, v18);
            let v20 = b.extract(v9, 7, Width::new(1));
            let v21 = b.extract(v19, 39, Width::new(1));
            let v22 = b.bin(BinOp::Or, v20, v21);
            let v23 = b.extract(v16, 0, Width::new(40));
            let v24 = b.sext(v23, Width::new(64));
            let v25 = b.extract(v9, 8, Width::new(8));
            let v26 = b.extract(v9, 5, Width::new(2));
            let v27 = b.extract(v19, 39, Width::new(1));
            let v28 = b.extract(v16, 40, Width::new(1));
            let v29 = b.extract(v9, 0, Width::new(3));
            let v30 = b.concat(v28, v29);
            let v31 = b.concat(v27, v30);
            let v32 = b.concat(v26, v31);
            let v33 = b.concat(v22, v32);
            let v34 = b.concat(v25, v33);
            let v35 = b.get(M0);
            let v36 = b.konst(Width::new(64), 0x0);
            let v37 = b.cmp(CmpOp::Eq, v24, v36);
            let v38 = b.extract(v24, 0, Width::new(32));
            let v39 = b.sext(v38, Width::new(64));
            let v40 = b.cmp(CmpOp::Ne, v24, v39);
            let v41 = b.not(v40);
            let v42 = b.extract(v24, 31, Width::new(1));
            let v43 = b.extract(v24, 30, Width::new(1));
            let v44 = b.cmp(CmpOp::Ne, v42, v43);
            let v45 = b.and(v41, v44);
            let v46 = b.or(v37, v45);
            let v47 = b.extract(v34, 6, Width::new(10));
            let v49 = b.konst(Width::new(1), 0x1);
            let v50 = b.konst(Width::new(1), 0x0);
            let v51 = b.select(v40, v49, v50);
            let v52 = b.extract(v34, 3, Width::new(2));
            let v54 = b.konst(Width::new(1), 0x1);
            let v55 = b.konst(Width::new(1), 0x0);
            let v56 = b.select(v46, v54, v55);
            let v57 = b.extract(v24, 39, Width::new(1));
            let v59 = b.konst(Width::new(1), 0x1);
            let v60 = b.konst(Width::new(1), 0x0);
            let v61 = b.select(v37, v59, v60);
            let v62 = b.concat(v57, v61);
            let v63 = b.concat(v56, v62);
            let v64 = b.concat(v52, v63);
            let v65 = b.concat(v51, v64);
            let v66 = b.concat(v47, v65);
            let v67 = b.extract(v66, 5, Width::new(1));
            let v68 = b.konst(Width::new(1), 0x1);
            let v69 = b.cmp(CmpOp::Eq, v67, v68);
            let v70 = b.extract(v35, 1, Width::new(1));
            let v71 = b.konst(Width::new(1), 0x0);
            let v72 = b.cmp(CmpOp::Eq, v70, v71);
            let v73 = b.and(v69, v72);
            let v74 = b.extract(v24, 39, Width::new(1));
            let v75 = b.konst(Width::new(1), 0x1);
            let v76 = b.cmp(CmpOp::Eq, v74, v75);
            let v78 = b.konst(Width::new(64), 0xffffffff80000000);
            let v79 = b.konst(Width::new(64), 0x7fffffff);
            let v80 = b.select(v76, v78, v79);
            let v82 = b.select(v73, v80, v24);
            let v83 = b.extract(v66, 7, Width::new(9));
            let v84 = b.extract(v66, 6, Width::new(1));
            let v86 = b.konst(Width::new(1), 0x1);
            let v87 = b.konst(Width::new(1), 0x0);
            let v88 = b.select(v73, v86, v87);
            let v89 = b.bin(BinOp::Or, v84, v88);
            let v90 = b.extract(v66, 0, Width::new(6));
            let v91 = b.concat(v89, v90);
            let v92 = b.concat(v83, v91);
            b.set(FLAGS, v92);
            b.set(alu::ACC[s7 as usize], v82);
        }
        5 if w & 0xfee0 == 0x9a80 => {
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let v8 = b.extract(v6, 0, Width::new(16));
            let v9 = b.get(M0);
            let v10 = b.extract(v9, 5, Width::new(1));
            let v11 = b.konst(Width::new(1), 0x1);
            let v12 = b.cmp(CmpOp::Eq, v10, v11);
            let v13 = b.extract(v8, 8, Width::new(8));
            let v14 = b.konst(Width::new(8), 0x0);
            let v15 = b.concat(v14, v13);
            let v17 = b.get(M0);
            let v18 = b.extract(v17, 6, Width::new(1));
            let v19 = b.konst(Width::new(1), 0x1);
            let v20 = b.cmp(CmpOp::Eq, v18, v19);
            let v22 = b.extract(v8, 0, Width::new(8));
            let v23 = b.konst(Width::new(8), 0x0);
            let v24 = b.concat(v23, v22);
            let v27 = b.select(v20, v24, v8);
            let v28 = b.select(v12, v15, v27);
            let v29 = b.sext(v8, Width::new(32));
            let v30 = b.sext(v28, Width::new(32));
            let v31 = b.bin(BinOp::Mul, v29, v30);
            b.set(X0, v8);
            b.set(Y0, v8);
            b.set(P0, v31);
            let v32 = b.extract(v31, 31, Width::new(1));
            let v33 = b.konst(Width::new(15), 0x0);
            let v34 = b.concat(v33, v32);
            b.set(PE0, v34);
        }
        5 if w & 0xfee0 == 0x9c80 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (0x1u128 << 1) | s1;
            let v8 = b.get([P0, P1][0x0u128 as usize]);
            let v9 = b.get([PE0, PE1][0x0u128 as usize]);
            let v10 = b.get([PS0, PS1][0x0u128 as usize]);
            let v11 = b.extract(v9, 0, Width::new(1));
            let v12 = b.concat(v11, v8);
            let v13 = b.extract(v10, 1, Width::new(1));
            let v14 = b.konst(Width::new(1), 0x1);
            let v15 = b.cmp(CmpOp::Eq, v13, v14);
            let v16 = b.extract(v10, 0, Width::new(1));
            let v17 = b.konst(Width::new(1), 0x1);
            let v18 = b.cmp(CmpOp::Eq, v16, v17);
            let v20 = b.konst(Width::new(2), 0x0);
            let v21 = b.concat(v12, v20);
            let v22 = b.sext(v21, Width::new(64));
            let v25 = b.konst(Width::new(1), 0x0);
            let v26 = b.concat(v12, v25);
            let v27 = b.sext(v26, Width::new(64));
            let v28 = b.select(v18, v22, v27);
            let v30 = b.extract(v10, 0, Width::new(1));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.cmp(CmpOp::Eq, v30, v31);
            let v34 = b.extract(v12, 1, Width::new(32));
            let v35 = b.sext(v34, Width::new(64));
            let v38 = b.sext(v12, Width::new(64));
            let v39 = b.select(v32, v35, v38);
            let v40 = b.select(v15, v28, v39);
            let v41 = b.get(alu::ACC[s7 as usize]);
            let v42 = b.get(FLAGS);
            let v43 = b.extract(v41, 0, Width::new(40));
            let v44 = b.konst(Width::new(1), 0x0);
            let v45 = b.concat(v44, v43);
            let v46 = b.extract(v40, 0, Width::new(40));
            let v47 = b.konst(Width::new(1), 0x0);
            let v48 = b.concat(v47, v46);
            let v49 = b.bin(BinOp::Add, v45, v48);
            let v50 = b.bin(BinOp::Xor, v45, v48);
            let v51 = b.not(v50);
            let v52 = b.bin(BinOp::Xor, v45, v49);
            let v53 = b.bin(BinOp::And, v51, v52);
            let v54 = b.extract(v42, 7, Width::new(1));
            let v55 = b.extract(v53, 39, Width::new(1));
            let v56 = b.bin(BinOp::Or, v54, v55);
            let v57 = b.extract(v49, 0, Width::new(40));
            let v58 = b.sext(v57, Width::new(64));
            let v59 = b.extract(v42, 8, Width::new(8));
            let v60 = b.extract(v42, 5, Width::new(2));
            let v61 = b.extract(v53, 39, Width::new(1));
            let v62 = b.extract(v49, 40, Width::new(1));
            let v63 = b.extract(v42, 0, Width::new(3));
            let v64 = b.concat(v62, v63);
            let v65 = b.concat(v61, v64);
            let v66 = b.concat(v60, v65);
            let v67 = b.concat(v56, v66);
            let v68 = b.concat(v59, v67);
            let v69 = b.get(M0);
            let v70 = b.konst(Width::new(64), 0x0);
            let v71 = b.cmp(CmpOp::Eq, v58, v70);
            let v72 = b.extract(v58, 0, Width::new(32));
            let v73 = b.sext(v72, Width::new(64));
            let v74 = b.cmp(CmpOp::Ne, v58, v73);
            let v75 = b.not(v74);
            let v76 = b.extract(v58, 31, Width::new(1));
            let v77 = b.extract(v58, 30, Width::new(1));
            let v78 = b.cmp(CmpOp::Ne, v76, v77);
            let v79 = b.and(v75, v78);
            let v80 = b.or(v71, v79);
            let v81 = b.extract(v68, 6, Width::new(10));
            let v83 = b.konst(Width::new(1), 0x1);
            let v84 = b.konst(Width::new(1), 0x0);
            let v85 = b.select(v74, v83, v84);
            let v86 = b.extract(v68, 3, Width::new(2));
            let v88 = b.konst(Width::new(1), 0x1);
            let v89 = b.konst(Width::new(1), 0x0);
            let v90 = b.select(v80, v88, v89);
            let v91 = b.extract(v58, 39, Width::new(1));
            let v93 = b.konst(Width::new(1), 0x1);
            let v94 = b.konst(Width::new(1), 0x0);
            let v95 = b.select(v71, v93, v94);
            let v96 = b.concat(v91, v95);
            let v97 = b.concat(v90, v96);
            let v98 = b.concat(v86, v97);
            let v99 = b.concat(v85, v98);
            let v100 = b.concat(v81, v99);
            let v101 = b.extract(v100, 5, Width::new(1));
            let v102 = b.konst(Width::new(1), 0x1);
            let v103 = b.cmp(CmpOp::Eq, v101, v102);
            let v104 = b.extract(v69, 1, Width::new(1));
            let v105 = b.konst(Width::new(1), 0x0);
            let v106 = b.cmp(CmpOp::Eq, v104, v105);
            let v107 = b.and(v103, v106);
            let v108 = b.extract(v58, 39, Width::new(1));
            let v109 = b.konst(Width::new(1), 0x1);
            let v110 = b.cmp(CmpOp::Eq, v108, v109);
            let v112 = b.konst(Width::new(64), 0xffffffff80000000);
            let v113 = b.konst(Width::new(64), 0x7fffffff);
            let v114 = b.select(v110, v112, v113);
            let v116 = b.select(v107, v114, v58);
            let v117 = b.extract(v100, 7, Width::new(9));
            let v118 = b.extract(v100, 6, Width::new(1));
            let v120 = b.konst(Width::new(1), 0x1);
            let v121 = b.konst(Width::new(1), 0x0);
            let v122 = b.select(v107, v120, v121);
            let v123 = b.bin(BinOp::Or, v118, v122);
            let v124 = b.extract(v100, 0, Width::new(6));
            let v125 = b.concat(v123, v124);
            let v126 = b.concat(v117, v125);
            b.set(FLAGS, v126);
            b.set(alu::ACC[s7 as usize], v116);
            let v127 = b.extract(v6, 0, Width::new(16));
            let v128 = b.get(M0);
            let v129 = b.extract(v128, 5, Width::new(1));
            let v130 = b.konst(Width::new(1), 0x1);
            let v131 = b.cmp(CmpOp::Eq, v129, v130);
            let v132 = b.extract(v127, 8, Width::new(8));
            let v133 = b.konst(Width::new(8), 0x0);
            let v134 = b.concat(v133, v132);
            let v136 = b.get(M0);
            let v137 = b.extract(v136, 6, Width::new(1));
            let v138 = b.konst(Width::new(1), 0x1);
            let v139 = b.cmp(CmpOp::Eq, v137, v138);
            let v141 = b.extract(v127, 0, Width::new(8));
            let v142 = b.konst(Width::new(8), 0x0);
            let v143 = b.concat(v142, v141);
            let v146 = b.select(v139, v143, v127);
            let v147 = b.select(v131, v134, v146);
            let v148 = b.sext(v127, Width::new(32));
            let v149 = b.sext(v147, Width::new(32));
            let v150 = b.bin(BinOp::Mul, v148, v149);
            b.set(X0, v127);
            b.set(Y0, v127);
            b.set(P0, v150);
            let v151 = b.extract(v150, 31, Width::new(1));
            let v152 = b.konst(Width::new(15), 0x0);
            let v153 = b.concat(v152, v151);
            b.set(PE0, v153);
        }
        5 if w & 0xfee0 == 0x9e80 => {
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let v6 = b.zext(v5, Width::new(64));
            let s7: u128 = (w >> 8) & 0x3;
            let v8 = b.get(alu::ACC[s7 as usize]);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v8, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.extract(v6, 0, Width::new(40));
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.concat(v14, v13);
            let v16 = b.bin(BinOp::Sub, v12, v15);
            let v17 = b.bin(BinOp::Xor, v12, v15);
            let v18 = b.bin(BinOp::Xor, v12, v16);
            let v19 = b.bin(BinOp::And, v17, v18);
            let v20 = b.extract(v9, 7, Width::new(1));
            let v21 = b.extract(v19, 39, Width::new(1));
            let v22 = b.bin(BinOp::Or, v20, v21);
            let v23 = b.extract(v16, 0, Width::new(40));
            let v24 = b.sext(v23, Width::new(64));
            let v25 = b.extract(v9, 8, Width::new(8));
            let v26 = b.extract(v9, 5, Width::new(2));
            let v27 = b.extract(v19, 39, Width::new(1));
            let v28 = b.extract(v16, 40, Width::new(1));
            let v29 = b.extract(v9, 0, Width::new(3));
            let v30 = b.concat(v28, v29);
            let v31 = b.concat(v27, v30);
            let v32 = b.concat(v26, v31);
            let v33 = b.concat(v22, v32);
            let v34 = b.concat(v25, v33);
            let v35 = b.konst(Width::new(64), 0x0);
            let v36 = b.cmp(CmpOp::Eq, v24, v35);
            let v37 = b.extract(v24, 0, Width::new(32));
            let v38 = b.sext(v37, Width::new(64));
            let v39 = b.cmp(CmpOp::Ne, v24, v38);
            let v40 = b.not(v39);
            let v41 = b.extract(v24, 31, Width::new(1));
            let v42 = b.extract(v24, 30, Width::new(1));
            let v43 = b.cmp(CmpOp::Ne, v41, v42);
            let v44 = b.and(v40, v43);
            let v45 = b.or(v36, v44);
            let v46 = b.extract(v34, 6, Width::new(10));
            let v48 = b.konst(Width::new(1), 0x1);
            let v49 = b.konst(Width::new(1), 0x0);
            let v50 = b.select(v39, v48, v49);
            let v51 = b.extract(v34, 3, Width::new(2));
            let v53 = b.konst(Width::new(1), 0x1);
            let v54 = b.konst(Width::new(1), 0x0);
            let v55 = b.select(v45, v53, v54);
            let v56 = b.extract(v24, 39, Width::new(1));
            let v58 = b.konst(Width::new(1), 0x1);
            let v59 = b.konst(Width::new(1), 0x0);
            let v60 = b.select(v36, v58, v59);
            let v61 = b.concat(v56, v60);
            let v62 = b.concat(v55, v61);
            let v63 = b.concat(v51, v62);
            let v64 = b.concat(v50, v63);
            let v65 = b.concat(v46, v64);
            b.set(FLAGS, v65);
        }
        6 if w & 0xfee0 == 0x80a0 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.zext(v4, Width::new(64));
            let s6: bool = s2 == 0xbu128;
            let v7 = b.get([P0, P1][0x0u128 as usize]);
            let v8 = b.get([PE0, PE1][0x0u128 as usize]);
            let v9 = b.get([PS0, PS1][0x0u128 as usize]);
            let v10 = b.extract(v8, 0, Width::new(1));
            let v11 = b.concat(v10, v7);
            let v12 = b.extract(v9, 1, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v15 = b.extract(v9, 0, Width::new(1));
            let v16 = b.konst(Width::new(1), 0x1);
            let v17 = b.cmp(CmpOp::Eq, v15, v16);
            let v19 = b.konst(Width::new(2), 0x0);
            let v20 = b.concat(v11, v19);
            let v21 = b.sext(v20, Width::new(64));
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.concat(v11, v24);
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.select(v17, v21, v26);
            let v29 = b.extract(v9, 0, Width::new(1));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.cmp(CmpOp::Eq, v29, v30);
            let v33 = b.extract(v11, 1, Width::new(32));
            let v34 = b.sext(v33, Width::new(64));
            let v37 = b.sext(v11, Width::new(64));
            let v38 = b.select(v31, v34, v37);
            let v39 = b.select(v14, v27, v38);
            let s41: bool = s2 == 0x18u128;
            let v43 = b.get(alu::ACC[0x2u128 as usize]);
            let s46: bool = s2 == 0x19u128;
            let v48 = b.get(alu::ACC[0x3u128 as usize]);
            let v51 = if s46 { v48 } else { v5 };
            let v52 = if s41 { v43 } else { v51 };
            let v53 = if s6 { v39 } else { v52 };
            let s54: u128 = (0x1u128 << 1) | s1;
            let v55 = b.get(alu::ACC[s54 as usize]);
            let v56 = b.bin(BinOp::Or, v55, v53);
            let v57 = b.get(FLAGS);
            let v58 = b.konst(Width::new(64), 0x0);
            let v59 = b.cmp(CmpOp::Eq, v56, v58);
            let v60 = b.extract(v56, 0, Width::new(32));
            let v61 = b.sext(v60, Width::new(64));
            let v62 = b.cmp(CmpOp::Ne, v56, v61);
            let v63 = b.not(v62);
            let v64 = b.extract(v56, 31, Width::new(1));
            let v65 = b.extract(v56, 30, Width::new(1));
            let v66 = b.cmp(CmpOp::Ne, v64, v65);
            let v67 = b.and(v63, v66);
            let v68 = b.or(v59, v67);
            let v69 = b.extract(v57, 6, Width::new(10));
            let v71 = b.konst(Width::new(1), 0x1);
            let v72 = b.konst(Width::new(1), 0x0);
            let v73 = b.select(v62, v71, v72);
            let v74 = b.extract(v57, 3, Width::new(2));
            let v76 = b.konst(Width::new(1), 0x1);
            let v77 = b.konst(Width::new(1), 0x0);
            let v78 = b.select(v68, v76, v77);
            let v79 = b.extract(v56, 39, Width::new(1));
            let v81 = b.konst(Width::new(1), 0x1);
            let v82 = b.konst(Width::new(1), 0x0);
            let v83 = b.select(v59, v81, v82);
            let v84 = b.concat(v79, v83);
            let v85 = b.concat(v78, v84);
            let v86 = b.concat(v74, v85);
            let v87 = b.concat(v73, v86);
            let v88 = b.concat(v69, v87);
            b.set(FLAGS, v88);
            b.set(alu::ACC[s54 as usize], v56);
        }
        6 if w & 0xfee0 == 0x82a0 => {
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.zext(v4, Width::new(64));
            let s6: bool = s2 == 0xbu128;
            let v7 = b.get([P0, P1][0x0u128 as usize]);
            let v8 = b.get([PE0, PE1][0x0u128 as usize]);
            let v9 = b.get([PS0, PS1][0x0u128 as usize]);
            let v10 = b.extract(v8, 0, Width::new(1));
            let v11 = b.concat(v10, v7);
            let v12 = b.extract(v9, 1, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v15 = b.extract(v9, 0, Width::new(1));
            let v16 = b.konst(Width::new(1), 0x1);
            let v17 = b.cmp(CmpOp::Eq, v15, v16);
            let v19 = b.konst(Width::new(2), 0x0);
            let v20 = b.concat(v11, v19);
            let v21 = b.sext(v20, Width::new(64));
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.concat(v11, v24);
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.select(v17, v21, v26);
            let v29 = b.extract(v9, 0, Width::new(1));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.cmp(CmpOp::Eq, v29, v30);
            let v33 = b.extract(v11, 1, Width::new(32));
            let v34 = b.sext(v33, Width::new(64));
            let v37 = b.sext(v11, Width::new(64));
            let v38 = b.select(v31, v34, v37);
            let v39 = b.select(v14, v27, v38);
            let s41: bool = s2 == 0x18u128;
            let v43 = b.get(alu::ACC[0x2u128 as usize]);
            let s46: bool = s2 == 0x19u128;
            let v48 = b.get(alu::ACC[0x3u128 as usize]);
            let v51 = if s46 { v48 } else { v5 };
            let v52 = if s41 { v43 } else { v51 };
            let v53 = if s6 { v39 } else { v52 };
            let s54: u128 = (w >> 8) & 0x3;
            let v55 = b.get(alu::ACC[s54 as usize]);
            let v56 = b.bin(BinOp::And, v55, v53);
            let v57 = b.get(FLAGS);
            let v58 = b.konst(Width::new(64), 0x0);
            let v59 = b.cmp(CmpOp::Eq, v56, v58);
            let v60 = b.extract(v56, 0, Width::new(32));
            let v61 = b.sext(v60, Width::new(64));
            let v62 = b.cmp(CmpOp::Ne, v56, v61);
            let v63 = b.not(v62);
            let v64 = b.extract(v56, 31, Width::new(1));
            let v65 = b.extract(v56, 30, Width::new(1));
            let v66 = b.cmp(CmpOp::Ne, v64, v65);
            let v67 = b.and(v63, v66);
            let v68 = b.or(v59, v67);
            let v69 = b.extract(v57, 6, Width::new(10));
            let v71 = b.konst(Width::new(1), 0x1);
            let v72 = b.konst(Width::new(1), 0x0);
            let v73 = b.select(v62, v71, v72);
            let v74 = b.extract(v57, 3, Width::new(2));
            let v76 = b.konst(Width::new(1), 0x1);
            let v77 = b.konst(Width::new(1), 0x0);
            let v78 = b.select(v68, v76, v77);
            let v79 = b.extract(v56, 39, Width::new(1));
            let v81 = b.konst(Width::new(1), 0x1);
            let v82 = b.konst(Width::new(1), 0x0);
            let v83 = b.select(v59, v81, v82);
            let v84 = b.concat(v79, v83);
            let v85 = b.concat(v78, v84);
            let v86 = b.concat(v74, v85);
            let v87 = b.concat(v73, v86);
            let v88 = b.concat(v69, v87);
            b.set(FLAGS, v88);
            b.set(alu::ACC[s54 as usize], v56);
        }
        6 if w & 0xfee0 == 0x84a0 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.zext(v4, Width::new(64));
            let s6: bool = s2 == 0xbu128;
            let v7 = b.get([P0, P1][0x0u128 as usize]);
            let v8 = b.get([PE0, PE1][0x0u128 as usize]);
            let v9 = b.get([PS0, PS1][0x0u128 as usize]);
            let v10 = b.extract(v8, 0, Width::new(1));
            let v11 = b.concat(v10, v7);
            let v12 = b.extract(v9, 1, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v15 = b.extract(v9, 0, Width::new(1));
            let v16 = b.konst(Width::new(1), 0x1);
            let v17 = b.cmp(CmpOp::Eq, v15, v16);
            let v19 = b.konst(Width::new(2), 0x0);
            let v20 = b.concat(v11, v19);
            let v21 = b.sext(v20, Width::new(64));
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.concat(v11, v24);
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.select(v17, v21, v26);
            let v29 = b.extract(v9, 0, Width::new(1));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.cmp(CmpOp::Eq, v29, v30);
            let v33 = b.extract(v11, 1, Width::new(32));
            let v34 = b.sext(v33, Width::new(64));
            let v37 = b.sext(v11, Width::new(64));
            let v38 = b.select(v31, v34, v37);
            let v39 = b.select(v14, v27, v38);
            let s41: bool = s2 == 0x18u128;
            let v43 = b.get(alu::ACC[0x2u128 as usize]);
            let s46: bool = s2 == 0x19u128;
            let v48 = b.get(alu::ACC[0x3u128 as usize]);
            let v51 = if s46 { v48 } else { v5 };
            let v52 = if s41 { v43 } else { v51 };
            let v53 = if s6 { v39 } else { v52 };
            let s54: u128 = (0x1u128 << 1) | s1;
            let v55 = b.get(alu::ACC[s54 as usize]);
            let v56 = b.bin(BinOp::Xor, v55, v53);
            let v57 = b.get(FLAGS);
            let v58 = b.konst(Width::new(64), 0x0);
            let v59 = b.cmp(CmpOp::Eq, v56, v58);
            let v60 = b.extract(v56, 0, Width::new(32));
            let v61 = b.sext(v60, Width::new(64));
            let v62 = b.cmp(CmpOp::Ne, v56, v61);
            let v63 = b.not(v62);
            let v64 = b.extract(v56, 31, Width::new(1));
            let v65 = b.extract(v56, 30, Width::new(1));
            let v66 = b.cmp(CmpOp::Ne, v64, v65);
            let v67 = b.and(v63, v66);
            let v68 = b.or(v59, v67);
            let v69 = b.extract(v57, 6, Width::new(10));
            let v71 = b.konst(Width::new(1), 0x1);
            let v72 = b.konst(Width::new(1), 0x0);
            let v73 = b.select(v62, v71, v72);
            let v74 = b.extract(v57, 3, Width::new(2));
            let v76 = b.konst(Width::new(1), 0x1);
            let v77 = b.konst(Width::new(1), 0x0);
            let v78 = b.select(v68, v76, v77);
            let v79 = b.extract(v56, 39, Width::new(1));
            let v81 = b.konst(Width::new(1), 0x1);
            let v82 = b.konst(Width::new(1), 0x0);
            let v83 = b.select(v59, v81, v82);
            let v84 = b.concat(v79, v83);
            let v85 = b.concat(v78, v84);
            let v86 = b.concat(v74, v85);
            let v87 = b.concat(v73, v86);
            let v88 = b.concat(v69, v87);
            b.set(FLAGS, v88);
            b.set(alu::ACC[s54 as usize], v56);
        }
        6 if w & 0xfee0 == 0x86a0 => {
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.sext(v4, Width::new(64));
            let s6: bool = s2 == 0xbu128;
            let v7 = b.get([P0, P1][0x0u128 as usize]);
            let v8 = b.get([PE0, PE1][0x0u128 as usize]);
            let v9 = b.get([PS0, PS1][0x0u128 as usize]);
            let v10 = b.extract(v8, 0, Width::new(1));
            let v11 = b.concat(v10, v7);
            let v12 = b.extract(v9, 1, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v15 = b.extract(v9, 0, Width::new(1));
            let v16 = b.konst(Width::new(1), 0x1);
            let v17 = b.cmp(CmpOp::Eq, v15, v16);
            let v19 = b.konst(Width::new(2), 0x0);
            let v20 = b.concat(v11, v19);
            let v21 = b.sext(v20, Width::new(64));
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.concat(v11, v24);
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.select(v17, v21, v26);
            let v29 = b.extract(v9, 0, Width::new(1));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.cmp(CmpOp::Eq, v29, v30);
            let v33 = b.extract(v11, 1, Width::new(32));
            let v34 = b.sext(v33, Width::new(64));
            let v37 = b.sext(v11, Width::new(64));
            let v38 = b.select(v31, v34, v37);
            let v39 = b.select(v14, v27, v38);
            let s41: bool = s2 == 0x18u128;
            let v43 = b.get(alu::ACC[0x2u128 as usize]);
            let s46: bool = s2 == 0x19u128;
            let v48 = b.get(alu::ACC[0x3u128 as usize]);
            let v51 = if s46 { v48 } else { v5 };
            let v52 = if s41 { v43 } else { v51 };
            let v53 = if s6 { v39 } else { v52 };
            let s54: u128 = (w >> 8) & 0x3;
            let v55 = b.get(alu::ACC[s54 as usize]);
            let v56 = b.get(FLAGS);
            let v57 = b.extract(v55, 0, Width::new(40));
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.concat(v58, v57);
            let v60 = b.extract(v53, 0, Width::new(40));
            let v61 = b.konst(Width::new(1), 0x0);
            let v62 = b.concat(v61, v60);
            let v63 = b.bin(BinOp::Add, v59, v62);
            let v64 = b.bin(BinOp::Xor, v59, v62);
            let v65 = b.not(v64);
            let v66 = b.bin(BinOp::Xor, v59, v63);
            let v67 = b.bin(BinOp::And, v65, v66);
            let v68 = b.extract(v56, 7, Width::new(1));
            let v69 = b.extract(v67, 39, Width::new(1));
            let v70 = b.bin(BinOp::Or, v68, v69);
            let v71 = b.extract(v63, 0, Width::new(40));
            let v72 = b.sext(v71, Width::new(64));
            let v73 = b.extract(v56, 8, Width::new(8));
            let v74 = b.extract(v56, 5, Width::new(2));
            let v75 = b.extract(v67, 39, Width::new(1));
            let v76 = b.extract(v63, 40, Width::new(1));
            let v77 = b.extract(v56, 0, Width::new(3));
            let v78 = b.concat(v76, v77);
            let v79 = b.concat(v75, v78);
            let v80 = b.concat(v74, v79);
            let v81 = b.concat(v70, v80);
            let v82 = b.concat(v73, v81);
            let v83 = b.get(M0);
            let v84 = b.konst(Width::new(64), 0x0);
            let v85 = b.cmp(CmpOp::Eq, v72, v84);
            let v86 = b.extract(v72, 0, Width::new(32));
            let v87 = b.sext(v86, Width::new(64));
            let v88 = b.cmp(CmpOp::Ne, v72, v87);
            let v89 = b.not(v88);
            let v90 = b.extract(v72, 31, Width::new(1));
            let v91 = b.extract(v72, 30, Width::new(1));
            let v92 = b.cmp(CmpOp::Ne, v90, v91);
            let v93 = b.and(v89, v92);
            let v94 = b.or(v85, v93);
            let v95 = b.extract(v82, 6, Width::new(10));
            let v97 = b.konst(Width::new(1), 0x1);
            let v98 = b.konst(Width::new(1), 0x0);
            let v99 = b.select(v88, v97, v98);
            let v100 = b.extract(v82, 3, Width::new(2));
            let v102 = b.konst(Width::new(1), 0x1);
            let v103 = b.konst(Width::new(1), 0x0);
            let v104 = b.select(v94, v102, v103);
            let v105 = b.extract(v72, 39, Width::new(1));
            let v107 = b.konst(Width::new(1), 0x1);
            let v108 = b.konst(Width::new(1), 0x0);
            let v109 = b.select(v85, v107, v108);
            let v110 = b.concat(v105, v109);
            let v111 = b.concat(v104, v110);
            let v112 = b.concat(v100, v111);
            let v113 = b.concat(v99, v112);
            let v114 = b.concat(v95, v113);
            let v115 = b.extract(v114, 5, Width::new(1));
            let v116 = b.konst(Width::new(1), 0x1);
            let v117 = b.cmp(CmpOp::Eq, v115, v116);
            let v118 = b.extract(v83, 1, Width::new(1));
            let v119 = b.konst(Width::new(1), 0x0);
            let v120 = b.cmp(CmpOp::Eq, v118, v119);
            let v121 = b.and(v117, v120);
            let v122 = b.extract(v72, 39, Width::new(1));
            let v123 = b.konst(Width::new(1), 0x1);
            let v124 = b.cmp(CmpOp::Eq, v122, v123);
            let v126 = b.konst(Width::new(64), 0xffffffff80000000);
            let v127 = b.konst(Width::new(64), 0x7fffffff);
            let v128 = b.select(v124, v126, v127);
            let v130 = b.select(v121, v128, v72);
            let v131 = b.extract(v114, 7, Width::new(9));
            let v132 = b.extract(v114, 6, Width::new(1));
            let v134 = b.konst(Width::new(1), 0x1);
            let v135 = b.konst(Width::new(1), 0x0);
            let v136 = b.select(v121, v134, v135);
            let v137 = b.bin(BinOp::Or, v132, v136);
            let v138 = b.extract(v114, 0, Width::new(6));
            let v139 = b.concat(v137, v138);
            let v140 = b.concat(v131, v139);
            b.set(FLAGS, v140);
            b.set(alu::ACC[s54 as usize], v130);
        }
        6 if w & 0xfee0 == 0x88a0 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.zext(v4, Width::new(64));
            let s6: bool = s2 == 0xbu128;
            let v7 = b.get([P0, P1][0x0u128 as usize]);
            let v8 = b.get([PE0, PE1][0x0u128 as usize]);
            let v9 = b.get([PS0, PS1][0x0u128 as usize]);
            let v10 = b.extract(v8, 0, Width::new(1));
            let v11 = b.concat(v10, v7);
            let v12 = b.extract(v9, 1, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v15 = b.extract(v9, 0, Width::new(1));
            let v16 = b.konst(Width::new(1), 0x1);
            let v17 = b.cmp(CmpOp::Eq, v15, v16);
            let v19 = b.konst(Width::new(2), 0x0);
            let v20 = b.concat(v11, v19);
            let v21 = b.sext(v20, Width::new(64));
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.concat(v11, v24);
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.select(v17, v21, v26);
            let v29 = b.extract(v9, 0, Width::new(1));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.cmp(CmpOp::Eq, v29, v30);
            let v33 = b.extract(v11, 1, Width::new(32));
            let v34 = b.sext(v33, Width::new(64));
            let v37 = b.sext(v11, Width::new(64));
            let v38 = b.select(v31, v34, v37);
            let v39 = b.select(v14, v27, v38);
            let s41: bool = s2 == 0x18u128;
            let v43 = b.get(alu::ACC[0x2u128 as usize]);
            let s46: bool = s2 == 0x19u128;
            let v48 = b.get(alu::ACC[0x3u128 as usize]);
            let v51 = if s46 { v48 } else { v5 };
            let v52 = if s41 { v43 } else { v51 };
            let v53 = if s6 { v39 } else { v52 };
            let s54: u128 = (0x1u128 << 1) | s1;
            let v55 = b.get(FLAGS);
            let v56 = b.extract(v55, 1, Width::new(15));
            let v57 = b.get(alu::ACC[s54 as usize]);
            let v58 = b.extract(v57, 0, Width::new(16));
            let v59 = b.extract(v53, 0, Width::new(16));
            let v60 = b.bin(BinOp::And, v58, v59);
            let v61 = b.konst(Width::new(16), 0x0);
            let v62 = b.cmp(CmpOp::Eq, v60, v61);
            let v64 = b.konst(Width::new(1), 0x1);
            let v65 = b.konst(Width::new(1), 0x0);
            let v66 = b.select(v62, v64, v65);
            let v67 = b.concat(v56, v66);
            b.set(FLAGS, v67);
        }
        6 if w & 0xfee0 == 0x8aa0 => {
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.zext(v4, Width::new(64));
            let s6: bool = s2 == 0xbu128;
            let v7 = b.get([P0, P1][0x0u128 as usize]);
            let v8 = b.get([PE0, PE1][0x0u128 as usize]);
            let v9 = b.get([PS0, PS1][0x0u128 as usize]);
            let v10 = b.extract(v8, 0, Width::new(1));
            let v11 = b.concat(v10, v7);
            let v12 = b.extract(v9, 1, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v15 = b.extract(v9, 0, Width::new(1));
            let v16 = b.konst(Width::new(1), 0x1);
            let v17 = b.cmp(CmpOp::Eq, v15, v16);
            let v19 = b.konst(Width::new(2), 0x0);
            let v20 = b.concat(v11, v19);
            let v21 = b.sext(v20, Width::new(64));
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.concat(v11, v24);
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.select(v17, v21, v26);
            let v29 = b.extract(v9, 0, Width::new(1));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.cmp(CmpOp::Eq, v29, v30);
            let v33 = b.extract(v11, 1, Width::new(32));
            let v34 = b.sext(v33, Width::new(64));
            let v37 = b.sext(v11, Width::new(64));
            let v38 = b.select(v31, v34, v37);
            let v39 = b.select(v14, v27, v38);
            let s41: bool = s2 == 0x18u128;
            let v43 = b.get(alu::ACC[0x2u128 as usize]);
            let s46: bool = s2 == 0x19u128;
            let v48 = b.get(alu::ACC[0x3u128 as usize]);
            let v51 = if s46 { v48 } else { v5 };
            let v52 = if s41 { v43 } else { v51 };
            let v53 = if s6 { v39 } else { v52 };
            let s54: u128 = (w >> 8) & 0x3;
            let v55 = b.get(FLAGS);
            let v56 = b.extract(v55, 1, Width::new(15));
            let v57 = b.get(alu::ACC[s54 as usize]);
            let v58 = b.extract(v57, 0, Width::new(16));
            let v59 = b.extract(v53, 0, Width::new(16));
            let v60 = b.not(v59);
            let v61 = b.bin(BinOp::And, v58, v60);
            let v62 = b.konst(Width::new(16), 0x0);
            let v63 = b.cmp(CmpOp::Eq, v61, v62);
            let v65 = b.konst(Width::new(1), 0x1);
            let v66 = b.konst(Width::new(1), 0x0);
            let v67 = b.select(v63, v65, v66);
            let v68 = b.concat(v56, v67);
            b.set(FLAGS, v68);
        }
        6 if w & 0xfee0 == 0x8ca0 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.sext(v4, Width::new(64));
            let s6: bool = s2 == 0xbu128;
            let v7 = b.get([P0, P1][0x0u128 as usize]);
            let v8 = b.get([PE0, PE1][0x0u128 as usize]);
            let v9 = b.get([PS0, PS1][0x0u128 as usize]);
            let v10 = b.extract(v8, 0, Width::new(1));
            let v11 = b.concat(v10, v7);
            let v12 = b.extract(v9, 1, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v15 = b.extract(v9, 0, Width::new(1));
            let v16 = b.konst(Width::new(1), 0x1);
            let v17 = b.cmp(CmpOp::Eq, v15, v16);
            let v19 = b.konst(Width::new(2), 0x0);
            let v20 = b.concat(v11, v19);
            let v21 = b.sext(v20, Width::new(64));
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.concat(v11, v24);
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.select(v17, v21, v26);
            let v29 = b.extract(v9, 0, Width::new(1));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.cmp(CmpOp::Eq, v29, v30);
            let v33 = b.extract(v11, 1, Width::new(32));
            let v34 = b.sext(v33, Width::new(64));
            let v37 = b.sext(v11, Width::new(64));
            let v38 = b.select(v31, v34, v37);
            let v39 = b.select(v14, v27, v38);
            let s41: bool = s2 == 0x18u128;
            let v43 = b.get(alu::ACC[0x2u128 as usize]);
            let s46: bool = s2 == 0x19u128;
            let v48 = b.get(alu::ACC[0x3u128 as usize]);
            let v51 = if s46 { v48 } else { v5 };
            let v52 = if s41 { v43 } else { v51 };
            let v53 = if s6 { v39 } else { v52 };
            let s54: u128 = (0x1u128 << 1) | s1;
            let v55 = b.get(alu::ACC[s54 as usize]);
            let v56 = b.get(FLAGS);
            let v57 = b.extract(v55, 0, Width::new(40));
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.concat(v58, v57);
            let v60 = b.extract(v53, 0, Width::new(40));
            let v61 = b.konst(Width::new(1), 0x0);
            let v62 = b.concat(v61, v60);
            let v63 = b.bin(BinOp::Sub, v59, v62);
            let v64 = b.bin(BinOp::Xor, v59, v62);
            let v65 = b.bin(BinOp::Xor, v59, v63);
            let v66 = b.bin(BinOp::And, v64, v65);
            let v67 = b.extract(v56, 7, Width::new(1));
            let v68 = b.extract(v66, 39, Width::new(1));
            let v69 = b.bin(BinOp::Or, v67, v68);
            let v70 = b.extract(v63, 0, Width::new(40));
            let v71 = b.sext(v70, Width::new(64));
            let v72 = b.extract(v56, 8, Width::new(8));
            let v73 = b.extract(v56, 5, Width::new(2));
            let v74 = b.extract(v66, 39, Width::new(1));
            let v75 = b.extract(v63, 40, Width::new(1));
            let v76 = b.extract(v56, 0, Width::new(3));
            let v77 = b.concat(v75, v76);
            let v78 = b.concat(v74, v77);
            let v79 = b.concat(v73, v78);
            let v80 = b.concat(v69, v79);
            let v81 = b.concat(v72, v80);
            let v82 = b.konst(Width::new(64), 0x0);
            let v83 = b.cmp(CmpOp::Eq, v71, v82);
            let v84 = b.extract(v71, 0, Width::new(32));
            let v85 = b.sext(v84, Width::new(64));
            let v86 = b.cmp(CmpOp::Ne, v71, v85);
            let v87 = b.not(v86);
            let v88 = b.extract(v71, 31, Width::new(1));
            let v89 = b.extract(v71, 30, Width::new(1));
            let v90 = b.cmp(CmpOp::Ne, v88, v89);
            let v91 = b.and(v87, v90);
            let v92 = b.or(v83, v91);
            let v93 = b.extract(v81, 6, Width::new(10));
            let v95 = b.konst(Width::new(1), 0x1);
            let v96 = b.konst(Width::new(1), 0x0);
            let v97 = b.select(v86, v95, v96);
            let v98 = b.extract(v81, 3, Width::new(2));
            let v100 = b.konst(Width::new(1), 0x1);
            let v101 = b.konst(Width::new(1), 0x0);
            let v102 = b.select(v92, v100, v101);
            let v103 = b.extract(v71, 39, Width::new(1));
            let v105 = b.konst(Width::new(1), 0x1);
            let v106 = b.konst(Width::new(1), 0x0);
            let v107 = b.select(v83, v105, v106);
            let v108 = b.concat(v103, v107);
            let v109 = b.concat(v102, v108);
            let v110 = b.concat(v98, v109);
            let v111 = b.concat(v97, v110);
            let v112 = b.concat(v93, v111);
            b.set(FLAGS, v112);
        }
        6 if w & 0xfee0 == 0x8ea0 => {
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.sext(v4, Width::new(64));
            let s6: bool = s2 == 0xbu128;
            let v7 = b.get([P0, P1][0x0u128 as usize]);
            let v8 = b.get([PE0, PE1][0x0u128 as usize]);
            let v9 = b.get([PS0, PS1][0x0u128 as usize]);
            let v10 = b.extract(v8, 0, Width::new(1));
            let v11 = b.concat(v10, v7);
            let v12 = b.extract(v9, 1, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v15 = b.extract(v9, 0, Width::new(1));
            let v16 = b.konst(Width::new(1), 0x1);
            let v17 = b.cmp(CmpOp::Eq, v15, v16);
            let v19 = b.konst(Width::new(2), 0x0);
            let v20 = b.concat(v11, v19);
            let v21 = b.sext(v20, Width::new(64));
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.concat(v11, v24);
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.select(v17, v21, v26);
            let v29 = b.extract(v9, 0, Width::new(1));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.cmp(CmpOp::Eq, v29, v30);
            let v33 = b.extract(v11, 1, Width::new(32));
            let v34 = b.sext(v33, Width::new(64));
            let v37 = b.sext(v11, Width::new(64));
            let v38 = b.select(v31, v34, v37);
            let v39 = b.select(v14, v27, v38);
            let s41: bool = s2 == 0x18u128;
            let v43 = b.get(alu::ACC[0x2u128 as usize]);
            let s46: bool = s2 == 0x19u128;
            let v48 = b.get(alu::ACC[0x3u128 as usize]);
            let v51 = if s46 { v48 } else { v5 };
            let v52 = if s41 { v43 } else { v51 };
            let v53 = if s6 { v39 } else { v52 };
            let s54: u128 = (w >> 8) & 0x3;
            let v55 = b.get(alu::ACC[s54 as usize]);
            let v56 = b.get(FLAGS);
            let v57 = b.extract(v55, 0, Width::new(40));
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.concat(v58, v57);
            let v60 = b.extract(v53, 0, Width::new(40));
            let v61 = b.konst(Width::new(1), 0x0);
            let v62 = b.concat(v61, v60);
            let v63 = b.bin(BinOp::Sub, v59, v62);
            let v64 = b.bin(BinOp::Xor, v59, v62);
            let v65 = b.bin(BinOp::Xor, v59, v63);
            let v66 = b.bin(BinOp::And, v64, v65);
            let v67 = b.extract(v56, 7, Width::new(1));
            let v68 = b.extract(v66, 39, Width::new(1));
            let v69 = b.bin(BinOp::Or, v67, v68);
            let v70 = b.extract(v63, 0, Width::new(40));
            let v71 = b.sext(v70, Width::new(64));
            let v72 = b.extract(v56, 8, Width::new(8));
            let v73 = b.extract(v56, 5, Width::new(2));
            let v74 = b.extract(v66, 39, Width::new(1));
            let v75 = b.extract(v63, 40, Width::new(1));
            let v76 = b.extract(v56, 0, Width::new(3));
            let v77 = b.concat(v75, v76);
            let v78 = b.concat(v74, v77);
            let v79 = b.concat(v73, v78);
            let v80 = b.concat(v69, v79);
            let v81 = b.concat(v72, v80);
            let v82 = b.get(M0);
            let v83 = b.konst(Width::new(64), 0x0);
            let v84 = b.cmp(CmpOp::Eq, v71, v83);
            let v85 = b.extract(v71, 0, Width::new(32));
            let v86 = b.sext(v85, Width::new(64));
            let v87 = b.cmp(CmpOp::Ne, v71, v86);
            let v88 = b.not(v87);
            let v89 = b.extract(v71, 31, Width::new(1));
            let v90 = b.extract(v71, 30, Width::new(1));
            let v91 = b.cmp(CmpOp::Ne, v89, v90);
            let v92 = b.and(v88, v91);
            let v93 = b.or(v84, v92);
            let v94 = b.extract(v81, 6, Width::new(10));
            let v96 = b.konst(Width::new(1), 0x1);
            let v97 = b.konst(Width::new(1), 0x0);
            let v98 = b.select(v87, v96, v97);
            let v99 = b.extract(v81, 3, Width::new(2));
            let v101 = b.konst(Width::new(1), 0x1);
            let v102 = b.konst(Width::new(1), 0x0);
            let v103 = b.select(v93, v101, v102);
            let v104 = b.extract(v71, 39, Width::new(1));
            let v106 = b.konst(Width::new(1), 0x1);
            let v107 = b.konst(Width::new(1), 0x0);
            let v108 = b.select(v84, v106, v107);
            let v109 = b.concat(v104, v108);
            let v110 = b.concat(v103, v109);
            let v111 = b.concat(v99, v110);
            let v112 = b.concat(v98, v111);
            let v113 = b.concat(v94, v112);
            let v114 = b.extract(v113, 5, Width::new(1));
            let v115 = b.konst(Width::new(1), 0x1);
            let v116 = b.cmp(CmpOp::Eq, v114, v115);
            let v117 = b.extract(v82, 1, Width::new(1));
            let v118 = b.konst(Width::new(1), 0x0);
            let v119 = b.cmp(CmpOp::Eq, v117, v118);
            let v120 = b.and(v116, v119);
            let v121 = b.extract(v71, 39, Width::new(1));
            let v122 = b.konst(Width::new(1), 0x1);
            let v123 = b.cmp(CmpOp::Eq, v121, v122);
            let v125 = b.konst(Width::new(64), 0xffffffff80000000);
            let v126 = b.konst(Width::new(64), 0x7fffffff);
            let v127 = b.select(v123, v125, v126);
            let v129 = b.select(v120, v127, v71);
            let v130 = b.extract(v113, 7, Width::new(9));
            let v131 = b.extract(v113, 6, Width::new(1));
            let v133 = b.konst(Width::new(1), 0x1);
            let v134 = b.konst(Width::new(1), 0x0);
            let v135 = b.select(v120, v133, v134);
            let v136 = b.bin(BinOp::Or, v131, v135);
            let v137 = b.extract(v113, 0, Width::new(6));
            let v138 = b.concat(v136, v137);
            let v139 = b.concat(v130, v138);
            b.set(FLAGS, v139);
            b.set(alu::ACC[s54 as usize], v129);
        }
        6 if w & 0xfee0 == 0x90a0 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.zext(v4, Width::new(64));
            let s6: bool = s2 == 0xbu128;
            let v7 = b.get([P0, P1][0x0u128 as usize]);
            let v8 = b.get([PE0, PE1][0x0u128 as usize]);
            let v9 = b.get([PS0, PS1][0x0u128 as usize]);
            let v10 = b.extract(v8, 0, Width::new(1));
            let v11 = b.concat(v10, v7);
            let v12 = b.extract(v9, 1, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v15 = b.extract(v9, 0, Width::new(1));
            let v16 = b.konst(Width::new(1), 0x1);
            let v17 = b.cmp(CmpOp::Eq, v15, v16);
            let v19 = b.konst(Width::new(2), 0x0);
            let v20 = b.concat(v11, v19);
            let v21 = b.sext(v20, Width::new(64));
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.concat(v11, v24);
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.select(v17, v21, v26);
            let v29 = b.extract(v9, 0, Width::new(1));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.cmp(CmpOp::Eq, v29, v30);
            let v33 = b.extract(v11, 1, Width::new(32));
            let v34 = b.sext(v33, Width::new(64));
            let v37 = b.sext(v11, Width::new(64));
            let v38 = b.select(v31, v34, v37);
            let v39 = b.select(v14, v27, v38);
            let s41: bool = s2 == 0x18u128;
            let v43 = b.get(alu::ACC[0x2u128 as usize]);
            let s46: bool = s2 == 0x19u128;
            let v48 = b.get(alu::ACC[0x3u128 as usize]);
            let v51 = if s46 { v48 } else { v5 };
            let v52 = if s41 { v43 } else { v51 };
            let v53 = if s6 { v39 } else { v52 };
            let s54: u128 = (0x1u128 << 1) | s1;
            let v55 = b.get([P0, P1][0x0u128 as usize]);
            let v56 = b.get([PE0, PE1][0x0u128 as usize]);
            let v57 = b.get([PS0, PS1][0x0u128 as usize]);
            let v58 = b.extract(v56, 0, Width::new(1));
            let v59 = b.concat(v58, v55);
            let v60 = b.extract(v57, 1, Width::new(1));
            let v61 = b.konst(Width::new(1), 0x1);
            let v62 = b.cmp(CmpOp::Eq, v60, v61);
            let v63 = b.extract(v57, 0, Width::new(1));
            let v64 = b.konst(Width::new(1), 0x1);
            let v65 = b.cmp(CmpOp::Eq, v63, v64);
            let v67 = b.konst(Width::new(2), 0x0);
            let v68 = b.concat(v59, v67);
            let v69 = b.sext(v68, Width::new(64));
            let v72 = b.konst(Width::new(1), 0x0);
            let v73 = b.concat(v59, v72);
            let v74 = b.sext(v73, Width::new(64));
            let v75 = b.select(v65, v69, v74);
            let v77 = b.extract(v57, 0, Width::new(1));
            let v78 = b.konst(Width::new(1), 0x1);
            let v79 = b.cmp(CmpOp::Eq, v77, v78);
            let v81 = b.extract(v59, 1, Width::new(32));
            let v82 = b.sext(v81, Width::new(64));
            let v85 = b.sext(v59, Width::new(64));
            let v86 = b.select(v79, v82, v85);
            let v87 = b.select(v62, v75, v86);
            let v88 = b.get(alu::ACC[s54 as usize]);
            let v89 = b.get(FLAGS);
            let v90 = b.extract(v88, 0, Width::new(40));
            let v91 = b.konst(Width::new(1), 0x0);
            let v92 = b.concat(v91, v90);
            let v93 = b.extract(v87, 0, Width::new(40));
            let v94 = b.konst(Width::new(1), 0x0);
            let v95 = b.concat(v94, v93);
            let v96 = b.bin(BinOp::Sub, v92, v95);
            let v97 = b.bin(BinOp::Xor, v92, v95);
            let v98 = b.bin(BinOp::Xor, v92, v96);
            let v99 = b.bin(BinOp::And, v97, v98);
            let v100 = b.extract(v89, 7, Width::new(1));
            let v101 = b.extract(v99, 39, Width::new(1));
            let v102 = b.bin(BinOp::Or, v100, v101);
            let v103 = b.extract(v96, 0, Width::new(40));
            let v104 = b.sext(v103, Width::new(64));
            let v105 = b.extract(v89, 8, Width::new(8));
            let v106 = b.extract(v89, 5, Width::new(2));
            let v107 = b.extract(v99, 39, Width::new(1));
            let v108 = b.extract(v96, 40, Width::new(1));
            let v109 = b.extract(v89, 0, Width::new(3));
            let v110 = b.concat(v108, v109);
            let v111 = b.concat(v107, v110);
            let v112 = b.concat(v106, v111);
            let v113 = b.concat(v102, v112);
            let v114 = b.concat(v105, v113);
            let v115 = b.get(M0);
            let v116 = b.konst(Width::new(64), 0x0);
            let v117 = b.cmp(CmpOp::Eq, v104, v116);
            let v118 = b.extract(v104, 0, Width::new(32));
            let v119 = b.sext(v118, Width::new(64));
            let v120 = b.cmp(CmpOp::Ne, v104, v119);
            let v121 = b.not(v120);
            let v122 = b.extract(v104, 31, Width::new(1));
            let v123 = b.extract(v104, 30, Width::new(1));
            let v124 = b.cmp(CmpOp::Ne, v122, v123);
            let v125 = b.and(v121, v124);
            let v126 = b.or(v117, v125);
            let v127 = b.extract(v114, 6, Width::new(10));
            let v129 = b.konst(Width::new(1), 0x1);
            let v130 = b.konst(Width::new(1), 0x0);
            let v131 = b.select(v120, v129, v130);
            let v132 = b.extract(v114, 3, Width::new(2));
            let v134 = b.konst(Width::new(1), 0x1);
            let v135 = b.konst(Width::new(1), 0x0);
            let v136 = b.select(v126, v134, v135);
            let v137 = b.extract(v104, 39, Width::new(1));
            let v139 = b.konst(Width::new(1), 0x1);
            let v140 = b.konst(Width::new(1), 0x0);
            let v141 = b.select(v117, v139, v140);
            let v142 = b.concat(v137, v141);
            let v143 = b.concat(v136, v142);
            let v144 = b.concat(v132, v143);
            let v145 = b.concat(v131, v144);
            let v146 = b.concat(v127, v145);
            let v147 = b.extract(v146, 5, Width::new(1));
            let v148 = b.konst(Width::new(1), 0x1);
            let v149 = b.cmp(CmpOp::Eq, v147, v148);
            let v150 = b.extract(v115, 1, Width::new(1));
            let v151 = b.konst(Width::new(1), 0x0);
            let v152 = b.cmp(CmpOp::Eq, v150, v151);
            let v153 = b.and(v149, v152);
            let v154 = b.extract(v104, 39, Width::new(1));
            let v155 = b.konst(Width::new(1), 0x1);
            let v156 = b.cmp(CmpOp::Eq, v154, v155);
            let v158 = b.konst(Width::new(64), 0xffffffff80000000);
            let v159 = b.konst(Width::new(64), 0x7fffffff);
            let v160 = b.select(v156, v158, v159);
            let v162 = b.select(v153, v160, v104);
            let v163 = b.extract(v146, 7, Width::new(9));
            let v164 = b.extract(v146, 6, Width::new(1));
            let v166 = b.konst(Width::new(1), 0x1);
            let v167 = b.konst(Width::new(1), 0x0);
            let v168 = b.select(v153, v166, v167);
            let v169 = b.bin(BinOp::Or, v164, v168);
            let v170 = b.extract(v146, 0, Width::new(6));
            let v171 = b.concat(v169, v170);
            let v172 = b.concat(v163, v171);
            b.set(FLAGS, v172);
            b.set(alu::ACC[s54 as usize], v162);
            let v173 = b.extract(v53, 0, Width::new(16));
            let v174 = b.get(Y0);
            let v175 = b.get(M0);
            let v176 = b.extract(v175, 5, Width::new(1));
            let v177 = b.konst(Width::new(1), 0x1);
            let v178 = b.cmp(CmpOp::Eq, v176, v177);
            let v179 = b.extract(v174, 8, Width::new(8));
            let v180 = b.konst(Width::new(8), 0x0);
            let v181 = b.concat(v180, v179);
            let v183 = b.get(M0);
            let v184 = b.extract(v183, 6, Width::new(1));
            let v185 = b.konst(Width::new(1), 0x1);
            let v186 = b.cmp(CmpOp::Eq, v184, v185);
            let v188 = b.extract(v174, 0, Width::new(8));
            let v189 = b.konst(Width::new(8), 0x0);
            let v190 = b.concat(v189, v188);
            let v193 = b.select(v186, v190, v174);
            let v194 = b.select(v178, v181, v193);
            let v195 = b.sext(v173, Width::new(32));
            let v196 = b.sext(v194, Width::new(32));
            let v197 = b.bin(BinOp::Mul, v195, v196);
            b.set(X0, v173);
            b.set(P0, v197);
            let v198 = b.extract(v197, 31, Width::new(1));
            let v199 = b.konst(Width::new(15), 0x0);
            let v200 = b.concat(v199, v198);
            b.set(PE0, v200);
        }
        6 if w & 0xfee0 == 0x92a0 => {
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.konst(Width::new(16), 0x0);
            let v6 = b.concat(v4, v5);
            let v7 = b.sext(v6, Width::new(64));
            let s8: bool = s2 == 0xbu128;
            let v9 = b.get([P0, P1][0x0u128 as usize]);
            let v10 = b.get([PE0, PE1][0x0u128 as usize]);
            let v11 = b.get([PS0, PS1][0x0u128 as usize]);
            let v12 = b.extract(v10, 0, Width::new(1));
            let v13 = b.concat(v12, v9);
            let v14 = b.extract(v11, 1, Width::new(1));
            let v15 = b.konst(Width::new(1), 0x1);
            let v16 = b.cmp(CmpOp::Eq, v14, v15);
            let v17 = b.extract(v11, 0, Width::new(1));
            let v18 = b.konst(Width::new(1), 0x1);
            let v19 = b.cmp(CmpOp::Eq, v17, v18);
            let v21 = b.konst(Width::new(2), 0x0);
            let v22 = b.concat(v13, v21);
            let v23 = b.sext(v22, Width::new(64));
            let v26 = b.konst(Width::new(1), 0x0);
            let v27 = b.concat(v13, v26);
            let v28 = b.sext(v27, Width::new(64));
            let v29 = b.select(v19, v23, v28);
            let v31 = b.extract(v11, 0, Width::new(1));
            let v32 = b.konst(Width::new(1), 0x1);
            let v33 = b.cmp(CmpOp::Eq, v31, v32);
            let v35 = b.extract(v13, 1, Width::new(32));
            let v36 = b.sext(v35, Width::new(64));
            let v39 = b.sext(v13, Width::new(64));
            let v40 = b.select(v33, v36, v39);
            let v41 = b.select(v16, v29, v40);
            let s43: bool = s2 == 0x18u128;
            let v45 = b.get(alu::ACC[0x2u128 as usize]);
            let s48: bool = s2 == 0x19u128;
            let v50 = b.get(alu::ACC[0x3u128 as usize]);
            let v53 = if s48 { v50 } else { v7 };
            let v54 = if s43 { v45 } else { v53 };
            let v55 = if s8 { v41 } else { v54 };
            let s56: u128 = (w >> 8) & 0x3;
            let v57 = b.get(alu::ACC[s56 as usize]);
            let v58 = b.get(FLAGS);
            let v59 = b.extract(v57, 0, Width::new(40));
            let v60 = b.konst(Width::new(1), 0x0);
            let v61 = b.concat(v60, v59);
            let v62 = b.extract(v55, 0, Width::new(40));
            let v63 = b.konst(Width::new(1), 0x0);
            let v64 = b.concat(v63, v62);
            let v65 = b.bin(BinOp::Add, v61, v64);
            let v66 = b.bin(BinOp::Xor, v61, v64);
            let v67 = b.not(v66);
            let v68 = b.bin(BinOp::Xor, v61, v65);
            let v69 = b.bin(BinOp::And, v67, v68);
            let v70 = b.extract(v58, 7, Width::new(1));
            let v71 = b.extract(v69, 39, Width::new(1));
            let v72 = b.bin(BinOp::Or, v70, v71);
            let v73 = b.extract(v65, 0, Width::new(40));
            let v74 = b.sext(v73, Width::new(64));
            let v75 = b.extract(v58, 8, Width::new(8));
            let v76 = b.extract(v58, 5, Width::new(2));
            let v77 = b.extract(v69, 39, Width::new(1));
            let v78 = b.extract(v65, 40, Width::new(1));
            let v79 = b.extract(v58, 0, Width::new(3));
            let v80 = b.concat(v78, v79);
            let v81 = b.concat(v77, v80);
            let v82 = b.concat(v76, v81);
            let v83 = b.concat(v72, v82);
            let v84 = b.concat(v75, v83);
            let v85 = b.get(M0);
            let v86 = b.konst(Width::new(64), 0x0);
            let v87 = b.cmp(CmpOp::Eq, v74, v86);
            let v88 = b.extract(v74, 0, Width::new(32));
            let v89 = b.sext(v88, Width::new(64));
            let v90 = b.cmp(CmpOp::Ne, v74, v89);
            let v91 = b.not(v90);
            let v92 = b.extract(v74, 31, Width::new(1));
            let v93 = b.extract(v74, 30, Width::new(1));
            let v94 = b.cmp(CmpOp::Ne, v92, v93);
            let v95 = b.and(v91, v94);
            let v96 = b.or(v87, v95);
            let v97 = b.extract(v84, 6, Width::new(10));
            let v99 = b.konst(Width::new(1), 0x1);
            let v100 = b.konst(Width::new(1), 0x0);
            let v101 = b.select(v90, v99, v100);
            let v102 = b.extract(v84, 3, Width::new(2));
            let v104 = b.konst(Width::new(1), 0x1);
            let v105 = b.konst(Width::new(1), 0x0);
            let v106 = b.select(v96, v104, v105);
            let v107 = b.extract(v74, 39, Width::new(1));
            let v109 = b.konst(Width::new(1), 0x1);
            let v110 = b.konst(Width::new(1), 0x0);
            let v111 = b.select(v87, v109, v110);
            let v112 = b.concat(v107, v111);
            let v113 = b.concat(v106, v112);
            let v114 = b.concat(v102, v113);
            let v115 = b.concat(v101, v114);
            let v116 = b.concat(v97, v115);
            let v117 = b.extract(v116, 5, Width::new(1));
            let v118 = b.konst(Width::new(1), 0x1);
            let v119 = b.cmp(CmpOp::Eq, v117, v118);
            let v120 = b.extract(v85, 1, Width::new(1));
            let v121 = b.konst(Width::new(1), 0x0);
            let v122 = b.cmp(CmpOp::Eq, v120, v121);
            let v123 = b.and(v119, v122);
            let v124 = b.extract(v74, 39, Width::new(1));
            let v125 = b.konst(Width::new(1), 0x1);
            let v126 = b.cmp(CmpOp::Eq, v124, v125);
            let v128 = b.konst(Width::new(64), 0xffffffff80000000);
            let v129 = b.konst(Width::new(64), 0x7fffffff);
            let v130 = b.select(v126, v128, v129);
            let v132 = b.select(v123, v130, v74);
            let v133 = b.extract(v116, 7, Width::new(9));
            let v134 = b.extract(v116, 6, Width::new(1));
            let v136 = b.konst(Width::new(1), 0x1);
            let v137 = b.konst(Width::new(1), 0x0);
            let v138 = b.select(v123, v136, v137);
            let v139 = b.bin(BinOp::Or, v134, v138);
            let v140 = b.extract(v116, 0, Width::new(6));
            let v141 = b.concat(v139, v140);
            let v142 = b.concat(v133, v141);
            b.set(FLAGS, v142);
            b.set(alu::ACC[s56 as usize], v132);
        }
        6 if w & 0xfee0 == 0x94a0 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.zext(v4, Width::new(64));
            let s6: bool = s2 == 0xbu128;
            let v7 = b.get([P0, P1][0x0u128 as usize]);
            let v8 = b.get([PE0, PE1][0x0u128 as usize]);
            let v9 = b.get([PS0, PS1][0x0u128 as usize]);
            let v10 = b.extract(v8, 0, Width::new(1));
            let v11 = b.concat(v10, v7);
            let v12 = b.extract(v9, 1, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v15 = b.extract(v9, 0, Width::new(1));
            let v16 = b.konst(Width::new(1), 0x1);
            let v17 = b.cmp(CmpOp::Eq, v15, v16);
            let v19 = b.konst(Width::new(2), 0x0);
            let v20 = b.concat(v11, v19);
            let v21 = b.sext(v20, Width::new(64));
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.concat(v11, v24);
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.select(v17, v21, v26);
            let v29 = b.extract(v9, 0, Width::new(1));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.cmp(CmpOp::Eq, v29, v30);
            let v33 = b.extract(v11, 1, Width::new(32));
            let v34 = b.sext(v33, Width::new(64));
            let v37 = b.sext(v11, Width::new(64));
            let v38 = b.select(v31, v34, v37);
            let v39 = b.select(v14, v27, v38);
            let s41: bool = s2 == 0x18u128;
            let v43 = b.get(alu::ACC[0x2u128 as usize]);
            let s46: bool = s2 == 0x19u128;
            let v48 = b.get(alu::ACC[0x3u128 as usize]);
            let v51 = if s46 { v48 } else { v5 };
            let v52 = if s41 { v43 } else { v51 };
            let v53 = if s6 { v39 } else { v52 };
            let s54: u128 = (0x1u128 << 1) | s1;
            let v55 = b.get(alu::ACC[s54 as usize]);
            let v56 = b.get(FLAGS);
            let v57 = b.extract(v55, 0, Width::new(40));
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.concat(v58, v57);
            let v60 = b.extract(v53, 0, Width::new(40));
            let v61 = b.konst(Width::new(1), 0x0);
            let v62 = b.concat(v61, v60);
            let v63 = b.bin(BinOp::Add, v59, v62);
            let v64 = b.bin(BinOp::Xor, v59, v62);
            let v65 = b.not(v64);
            let v66 = b.bin(BinOp::Xor, v59, v63);
            let v67 = b.bin(BinOp::And, v65, v66);
            let v68 = b.extract(v56, 7, Width::new(1));
            let v69 = b.extract(v67, 39, Width::new(1));
            let v70 = b.bin(BinOp::Or, v68, v69);
            let v71 = b.extract(v63, 0, Width::new(40));
            let v72 = b.sext(v71, Width::new(64));
            let v73 = b.extract(v56, 8, Width::new(8));
            let v74 = b.extract(v56, 5, Width::new(2));
            let v75 = b.extract(v67, 39, Width::new(1));
            let v76 = b.extract(v63, 40, Width::new(1));
            let v77 = b.extract(v56, 0, Width::new(3));
            let v78 = b.concat(v76, v77);
            let v79 = b.concat(v75, v78);
            let v80 = b.concat(v74, v79);
            let v81 = b.concat(v70, v80);
            let v82 = b.concat(v73, v81);
            let v83 = b.get(M0);
            let v84 = b.konst(Width::new(64), 0x0);
            let v85 = b.cmp(CmpOp::Eq, v72, v84);
            let v86 = b.extract(v72, 0, Width::new(32));
            let v87 = b.sext(v86, Width::new(64));
            let v88 = b.cmp(CmpOp::Ne, v72, v87);
            let v89 = b.not(v88);
            let v90 = b.extract(v72, 31, Width::new(1));
            let v91 = b.extract(v72, 30, Width::new(1));
            let v92 = b.cmp(CmpOp::Ne, v90, v91);
            let v93 = b.and(v89, v92);
            let v94 = b.or(v85, v93);
            let v95 = b.extract(v82, 6, Width::new(10));
            let v97 = b.konst(Width::new(1), 0x1);
            let v98 = b.konst(Width::new(1), 0x0);
            let v99 = b.select(v88, v97, v98);
            let v100 = b.extract(v82, 3, Width::new(2));
            let v102 = b.konst(Width::new(1), 0x1);
            let v103 = b.konst(Width::new(1), 0x0);
            let v104 = b.select(v94, v102, v103);
            let v105 = b.extract(v72, 39, Width::new(1));
            let v107 = b.konst(Width::new(1), 0x1);
            let v108 = b.konst(Width::new(1), 0x0);
            let v109 = b.select(v85, v107, v108);
            let v110 = b.concat(v105, v109);
            let v111 = b.concat(v104, v110);
            let v112 = b.concat(v100, v111);
            let v113 = b.concat(v99, v112);
            let v114 = b.concat(v95, v113);
            let v115 = b.extract(v114, 5, Width::new(1));
            let v116 = b.konst(Width::new(1), 0x1);
            let v117 = b.cmp(CmpOp::Eq, v115, v116);
            let v118 = b.extract(v83, 1, Width::new(1));
            let v119 = b.konst(Width::new(1), 0x0);
            let v120 = b.cmp(CmpOp::Eq, v118, v119);
            let v121 = b.and(v117, v120);
            let v122 = b.extract(v72, 39, Width::new(1));
            let v123 = b.konst(Width::new(1), 0x1);
            let v124 = b.cmp(CmpOp::Eq, v122, v123);
            let v126 = b.konst(Width::new(64), 0xffffffff80000000);
            let v127 = b.konst(Width::new(64), 0x7fffffff);
            let v128 = b.select(v124, v126, v127);
            let v130 = b.select(v121, v128, v72);
            let v131 = b.extract(v114, 7, Width::new(9));
            let v132 = b.extract(v114, 6, Width::new(1));
            let v134 = b.konst(Width::new(1), 0x1);
            let v135 = b.konst(Width::new(1), 0x0);
            let v136 = b.select(v121, v134, v135);
            let v137 = b.bin(BinOp::Or, v132, v136);
            let v138 = b.extract(v114, 0, Width::new(6));
            let v139 = b.concat(v137, v138);
            let v140 = b.concat(v131, v139);
            b.set(FLAGS, v140);
            b.set(alu::ACC[s54 as usize], v130);
        }
        6 if w & 0xfee0 == 0x96a0 => {
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.konst(Width::new(16), 0x0);
            let v6 = b.concat(v4, v5);
            let v7 = b.sext(v6, Width::new(64));
            let s8: bool = s2 == 0xbu128;
            let v9 = b.get([P0, P1][0x0u128 as usize]);
            let v10 = b.get([PE0, PE1][0x0u128 as usize]);
            let v11 = b.get([PS0, PS1][0x0u128 as usize]);
            let v12 = b.extract(v10, 0, Width::new(1));
            let v13 = b.concat(v12, v9);
            let v14 = b.extract(v11, 1, Width::new(1));
            let v15 = b.konst(Width::new(1), 0x1);
            let v16 = b.cmp(CmpOp::Eq, v14, v15);
            let v17 = b.extract(v11, 0, Width::new(1));
            let v18 = b.konst(Width::new(1), 0x1);
            let v19 = b.cmp(CmpOp::Eq, v17, v18);
            let v21 = b.konst(Width::new(2), 0x0);
            let v22 = b.concat(v13, v21);
            let v23 = b.sext(v22, Width::new(64));
            let v26 = b.konst(Width::new(1), 0x0);
            let v27 = b.concat(v13, v26);
            let v28 = b.sext(v27, Width::new(64));
            let v29 = b.select(v19, v23, v28);
            let v31 = b.extract(v11, 0, Width::new(1));
            let v32 = b.konst(Width::new(1), 0x1);
            let v33 = b.cmp(CmpOp::Eq, v31, v32);
            let v35 = b.extract(v13, 1, Width::new(32));
            let v36 = b.sext(v35, Width::new(64));
            let v39 = b.sext(v13, Width::new(64));
            let v40 = b.select(v33, v36, v39);
            let v41 = b.select(v16, v29, v40);
            let s43: bool = s2 == 0x18u128;
            let v45 = b.get(alu::ACC[0x2u128 as usize]);
            let s48: bool = s2 == 0x19u128;
            let v50 = b.get(alu::ACC[0x3u128 as usize]);
            let v53 = if s48 { v50 } else { v7 };
            let v54 = if s43 { v45 } else { v53 };
            let v55 = if s8 { v41 } else { v54 };
            let s56: u128 = (w >> 8) & 0x3;
            let v57 = b.get(alu::ACC[s56 as usize]);
            let v58 = b.get(FLAGS);
            let v59 = b.extract(v57, 0, Width::new(40));
            let v60 = b.konst(Width::new(1), 0x0);
            let v61 = b.concat(v60, v59);
            let v62 = b.extract(v55, 0, Width::new(40));
            let v63 = b.konst(Width::new(1), 0x0);
            let v64 = b.concat(v63, v62);
            let v65 = b.bin(BinOp::Sub, v61, v64);
            let v66 = b.bin(BinOp::Xor, v61, v64);
            let v67 = b.bin(BinOp::Xor, v61, v65);
            let v68 = b.bin(BinOp::And, v66, v67);
            let v69 = b.extract(v58, 7, Width::new(1));
            let v70 = b.extract(v68, 39, Width::new(1));
            let v71 = b.bin(BinOp::Or, v69, v70);
            let v72 = b.extract(v65, 0, Width::new(40));
            let v73 = b.sext(v72, Width::new(64));
            let v74 = b.extract(v58, 8, Width::new(8));
            let v75 = b.extract(v58, 5, Width::new(2));
            let v76 = b.extract(v68, 39, Width::new(1));
            let v77 = b.extract(v65, 40, Width::new(1));
            let v78 = b.extract(v58, 0, Width::new(3));
            let v79 = b.concat(v77, v78);
            let v80 = b.concat(v76, v79);
            let v81 = b.concat(v75, v80);
            let v82 = b.concat(v71, v81);
            let v83 = b.concat(v74, v82);
            let v84 = b.get(M0);
            let v85 = b.konst(Width::new(64), 0x0);
            let v86 = b.cmp(CmpOp::Eq, v73, v85);
            let v87 = b.extract(v73, 0, Width::new(32));
            let v88 = b.sext(v87, Width::new(64));
            let v89 = b.cmp(CmpOp::Ne, v73, v88);
            let v90 = b.not(v89);
            let v91 = b.extract(v73, 31, Width::new(1));
            let v92 = b.extract(v73, 30, Width::new(1));
            let v93 = b.cmp(CmpOp::Ne, v91, v92);
            let v94 = b.and(v90, v93);
            let v95 = b.or(v86, v94);
            let v96 = b.extract(v83, 6, Width::new(10));
            let v98 = b.konst(Width::new(1), 0x1);
            let v99 = b.konst(Width::new(1), 0x0);
            let v100 = b.select(v89, v98, v99);
            let v101 = b.extract(v83, 3, Width::new(2));
            let v103 = b.konst(Width::new(1), 0x1);
            let v104 = b.konst(Width::new(1), 0x0);
            let v105 = b.select(v95, v103, v104);
            let v106 = b.extract(v73, 39, Width::new(1));
            let v108 = b.konst(Width::new(1), 0x1);
            let v109 = b.konst(Width::new(1), 0x0);
            let v110 = b.select(v86, v108, v109);
            let v111 = b.concat(v106, v110);
            let v112 = b.concat(v105, v111);
            let v113 = b.concat(v101, v112);
            let v114 = b.concat(v100, v113);
            let v115 = b.concat(v96, v114);
            let v116 = b.extract(v115, 5, Width::new(1));
            let v117 = b.konst(Width::new(1), 0x1);
            let v118 = b.cmp(CmpOp::Eq, v116, v117);
            let v119 = b.extract(v84, 1, Width::new(1));
            let v120 = b.konst(Width::new(1), 0x0);
            let v121 = b.cmp(CmpOp::Eq, v119, v120);
            let v122 = b.and(v118, v121);
            let v123 = b.extract(v73, 39, Width::new(1));
            let v124 = b.konst(Width::new(1), 0x1);
            let v125 = b.cmp(CmpOp::Eq, v123, v124);
            let v127 = b.konst(Width::new(64), 0xffffffff80000000);
            let v128 = b.konst(Width::new(64), 0x7fffffff);
            let v129 = b.select(v125, v127, v128);
            let v131 = b.select(v122, v129, v73);
            let v132 = b.extract(v115, 7, Width::new(9));
            let v133 = b.extract(v115, 6, Width::new(1));
            let v135 = b.konst(Width::new(1), 0x1);
            let v136 = b.konst(Width::new(1), 0x0);
            let v137 = b.select(v122, v135, v136);
            let v138 = b.bin(BinOp::Or, v133, v137);
            let v139 = b.extract(v115, 0, Width::new(6));
            let v140 = b.concat(v138, v139);
            let v141 = b.concat(v132, v140);
            b.set(FLAGS, v141);
            b.set(alu::ACC[s56 as usize], v131);
        }
        6 if w & 0xfee0 == 0x98a0 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.zext(v4, Width::new(64));
            let s6: bool = s2 == 0xbu128;
            let v7 = b.get([P0, P1][0x0u128 as usize]);
            let v8 = b.get([PE0, PE1][0x0u128 as usize]);
            let v9 = b.get([PS0, PS1][0x0u128 as usize]);
            let v10 = b.extract(v8, 0, Width::new(1));
            let v11 = b.concat(v10, v7);
            let v12 = b.extract(v9, 1, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v15 = b.extract(v9, 0, Width::new(1));
            let v16 = b.konst(Width::new(1), 0x1);
            let v17 = b.cmp(CmpOp::Eq, v15, v16);
            let v19 = b.konst(Width::new(2), 0x0);
            let v20 = b.concat(v11, v19);
            let v21 = b.sext(v20, Width::new(64));
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.concat(v11, v24);
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.select(v17, v21, v26);
            let v29 = b.extract(v9, 0, Width::new(1));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.cmp(CmpOp::Eq, v29, v30);
            let v33 = b.extract(v11, 1, Width::new(32));
            let v34 = b.sext(v33, Width::new(64));
            let v37 = b.sext(v11, Width::new(64));
            let v38 = b.select(v31, v34, v37);
            let v39 = b.select(v14, v27, v38);
            let s41: bool = s2 == 0x18u128;
            let v43 = b.get(alu::ACC[0x2u128 as usize]);
            let s46: bool = s2 == 0x19u128;
            let v48 = b.get(alu::ACC[0x3u128 as usize]);
            let v51 = if s46 { v48 } else { v5 };
            let v52 = if s41 { v43 } else { v51 };
            let v53 = if s6 { v39 } else { v52 };
            let s54: u128 = (0x1u128 << 1) | s1;
            let v55 = b.get(alu::ACC[s54 as usize]);
            let v56 = b.get(FLAGS);
            let v57 = b.extract(v55, 0, Width::new(40));
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.concat(v58, v57);
            let v60 = b.extract(v53, 0, Width::new(40));
            let v61 = b.konst(Width::new(1), 0x0);
            let v62 = b.concat(v61, v60);
            let v63 = b.bin(BinOp::Sub, v59, v62);
            let v64 = b.bin(BinOp::Xor, v59, v62);
            let v65 = b.bin(BinOp::Xor, v59, v63);
            let v66 = b.bin(BinOp::And, v64, v65);
            let v67 = b.extract(v56, 7, Width::new(1));
            let v68 = b.extract(v66, 39, Width::new(1));
            let v69 = b.bin(BinOp::Or, v67, v68);
            let v70 = b.extract(v63, 0, Width::new(40));
            let v71 = b.sext(v70, Width::new(64));
            let v72 = b.extract(v56, 8, Width::new(8));
            let v73 = b.extract(v56, 5, Width::new(2));
            let v74 = b.extract(v66, 39, Width::new(1));
            let v75 = b.extract(v63, 40, Width::new(1));
            let v76 = b.extract(v56, 0, Width::new(3));
            let v77 = b.concat(v75, v76);
            let v78 = b.concat(v74, v77);
            let v79 = b.concat(v73, v78);
            let v80 = b.concat(v69, v79);
            let v81 = b.concat(v72, v80);
            let v82 = b.get(M0);
            let v83 = b.konst(Width::new(64), 0x0);
            let v84 = b.cmp(CmpOp::Eq, v71, v83);
            let v85 = b.extract(v71, 0, Width::new(32));
            let v86 = b.sext(v85, Width::new(64));
            let v87 = b.cmp(CmpOp::Ne, v71, v86);
            let v88 = b.not(v87);
            let v89 = b.extract(v71, 31, Width::new(1));
            let v90 = b.extract(v71, 30, Width::new(1));
            let v91 = b.cmp(CmpOp::Ne, v89, v90);
            let v92 = b.and(v88, v91);
            let v93 = b.or(v84, v92);
            let v94 = b.extract(v81, 6, Width::new(10));
            let v96 = b.konst(Width::new(1), 0x1);
            let v97 = b.konst(Width::new(1), 0x0);
            let v98 = b.select(v87, v96, v97);
            let v99 = b.extract(v81, 3, Width::new(2));
            let v101 = b.konst(Width::new(1), 0x1);
            let v102 = b.konst(Width::new(1), 0x0);
            let v103 = b.select(v93, v101, v102);
            let v104 = b.extract(v71, 39, Width::new(1));
            let v106 = b.konst(Width::new(1), 0x1);
            let v107 = b.konst(Width::new(1), 0x0);
            let v108 = b.select(v84, v106, v107);
            let v109 = b.concat(v104, v108);
            let v110 = b.concat(v103, v109);
            let v111 = b.concat(v99, v110);
            let v112 = b.concat(v98, v111);
            let v113 = b.concat(v94, v112);
            let v114 = b.extract(v113, 5, Width::new(1));
            let v115 = b.konst(Width::new(1), 0x1);
            let v116 = b.cmp(CmpOp::Eq, v114, v115);
            let v117 = b.extract(v82, 1, Width::new(1));
            let v118 = b.konst(Width::new(1), 0x0);
            let v119 = b.cmp(CmpOp::Eq, v117, v118);
            let v120 = b.and(v116, v119);
            let v121 = b.extract(v71, 39, Width::new(1));
            let v122 = b.konst(Width::new(1), 0x1);
            let v123 = b.cmp(CmpOp::Eq, v121, v122);
            let v125 = b.konst(Width::new(64), 0xffffffff80000000);
            let v126 = b.konst(Width::new(64), 0x7fffffff);
            let v127 = b.select(v123, v125, v126);
            let v129 = b.select(v120, v127, v71);
            let v130 = b.extract(v113, 7, Width::new(9));
            let v131 = b.extract(v113, 6, Width::new(1));
            let v133 = b.konst(Width::new(1), 0x1);
            let v134 = b.konst(Width::new(1), 0x0);
            let v135 = b.select(v120, v133, v134);
            let v136 = b.bin(BinOp::Or, v131, v135);
            let v137 = b.extract(v113, 0, Width::new(6));
            let v138 = b.concat(v136, v137);
            let v139 = b.concat(v130, v138);
            b.set(FLAGS, v139);
            b.set(alu::ACC[s54 as usize], v129);
        }
        6 if w & 0xfee0 == 0x9aa0 => {
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.zext(v4, Width::new(64));
            let s6: bool = s2 == 0xbu128;
            let v7 = b.get([P0, P1][0x0u128 as usize]);
            let v8 = b.get([PE0, PE1][0x0u128 as usize]);
            let v9 = b.get([PS0, PS1][0x0u128 as usize]);
            let v10 = b.extract(v8, 0, Width::new(1));
            let v11 = b.concat(v10, v7);
            let v12 = b.extract(v9, 1, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v15 = b.extract(v9, 0, Width::new(1));
            let v16 = b.konst(Width::new(1), 0x1);
            let v17 = b.cmp(CmpOp::Eq, v15, v16);
            let v19 = b.konst(Width::new(2), 0x0);
            let v20 = b.concat(v11, v19);
            let v21 = b.sext(v20, Width::new(64));
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.concat(v11, v24);
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.select(v17, v21, v26);
            let v29 = b.extract(v9, 0, Width::new(1));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.cmp(CmpOp::Eq, v29, v30);
            let v33 = b.extract(v11, 1, Width::new(32));
            let v34 = b.sext(v33, Width::new(64));
            let v37 = b.sext(v11, Width::new(64));
            let v38 = b.select(v31, v34, v37);
            let v39 = b.select(v14, v27, v38);
            let s41: bool = s2 == 0x18u128;
            let v43 = b.get(alu::ACC[0x2u128 as usize]);
            let s46: bool = s2 == 0x19u128;
            let v48 = b.get(alu::ACC[0x3u128 as usize]);
            let v51 = if s46 { v48 } else { v5 };
            let v52 = if s41 { v43 } else { v51 };
            let v53 = if s6 { v39 } else { v52 };
            let v55 = b.extract(v53, 0, Width::new(16));
            let v56 = b.get(M0);
            let v57 = b.extract(v56, 5, Width::new(1));
            let v58 = b.konst(Width::new(1), 0x1);
            let v59 = b.cmp(CmpOp::Eq, v57, v58);
            let v60 = b.extract(v55, 8, Width::new(8));
            let v61 = b.konst(Width::new(8), 0x0);
            let v62 = b.concat(v61, v60);
            let v64 = b.get(M0);
            let v65 = b.extract(v64, 6, Width::new(1));
            let v66 = b.konst(Width::new(1), 0x1);
            let v67 = b.cmp(CmpOp::Eq, v65, v66);
            let v69 = b.extract(v55, 0, Width::new(8));
            let v70 = b.konst(Width::new(8), 0x0);
            let v71 = b.concat(v70, v69);
            let v74 = b.select(v67, v71, v55);
            let v75 = b.select(v59, v62, v74);
            let v76 = b.sext(v55, Width::new(32));
            let v77 = b.sext(v75, Width::new(32));
            let v78 = b.bin(BinOp::Mul, v76, v77);
            b.set(X0, v55);
            b.set(Y0, v55);
            b.set(P0, v78);
            let v79 = b.extract(v78, 31, Width::new(1));
            let v80 = b.konst(Width::new(15), 0x0);
            let v81 = b.concat(v80, v79);
            b.set(PE0, v81);
        }
        6 if w & 0xfee0 == 0x9ca0 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.zext(v4, Width::new(64));
            let s6: bool = s2 == 0xbu128;
            let v7 = b.get([P0, P1][0x0u128 as usize]);
            let v8 = b.get([PE0, PE1][0x0u128 as usize]);
            let v9 = b.get([PS0, PS1][0x0u128 as usize]);
            let v10 = b.extract(v8, 0, Width::new(1));
            let v11 = b.concat(v10, v7);
            let v12 = b.extract(v9, 1, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v15 = b.extract(v9, 0, Width::new(1));
            let v16 = b.konst(Width::new(1), 0x1);
            let v17 = b.cmp(CmpOp::Eq, v15, v16);
            let v19 = b.konst(Width::new(2), 0x0);
            let v20 = b.concat(v11, v19);
            let v21 = b.sext(v20, Width::new(64));
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.concat(v11, v24);
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.select(v17, v21, v26);
            let v29 = b.extract(v9, 0, Width::new(1));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.cmp(CmpOp::Eq, v29, v30);
            let v33 = b.extract(v11, 1, Width::new(32));
            let v34 = b.sext(v33, Width::new(64));
            let v37 = b.sext(v11, Width::new(64));
            let v38 = b.select(v31, v34, v37);
            let v39 = b.select(v14, v27, v38);
            let s41: bool = s2 == 0x18u128;
            let v43 = b.get(alu::ACC[0x2u128 as usize]);
            let s46: bool = s2 == 0x19u128;
            let v48 = b.get(alu::ACC[0x3u128 as usize]);
            let v51 = if s46 { v48 } else { v5 };
            let v52 = if s41 { v43 } else { v51 };
            let v53 = if s6 { v39 } else { v52 };
            let s54: u128 = (0x1u128 << 1) | s1;
            let v55 = b.get([P0, P1][0x0u128 as usize]);
            let v56 = b.get([PE0, PE1][0x0u128 as usize]);
            let v57 = b.get([PS0, PS1][0x0u128 as usize]);
            let v58 = b.extract(v56, 0, Width::new(1));
            let v59 = b.concat(v58, v55);
            let v60 = b.extract(v57, 1, Width::new(1));
            let v61 = b.konst(Width::new(1), 0x1);
            let v62 = b.cmp(CmpOp::Eq, v60, v61);
            let v63 = b.extract(v57, 0, Width::new(1));
            let v64 = b.konst(Width::new(1), 0x1);
            let v65 = b.cmp(CmpOp::Eq, v63, v64);
            let v67 = b.konst(Width::new(2), 0x0);
            let v68 = b.concat(v59, v67);
            let v69 = b.sext(v68, Width::new(64));
            let v72 = b.konst(Width::new(1), 0x0);
            let v73 = b.concat(v59, v72);
            let v74 = b.sext(v73, Width::new(64));
            let v75 = b.select(v65, v69, v74);
            let v77 = b.extract(v57, 0, Width::new(1));
            let v78 = b.konst(Width::new(1), 0x1);
            let v79 = b.cmp(CmpOp::Eq, v77, v78);
            let v81 = b.extract(v59, 1, Width::new(32));
            let v82 = b.sext(v81, Width::new(64));
            let v85 = b.sext(v59, Width::new(64));
            let v86 = b.select(v79, v82, v85);
            let v87 = b.select(v62, v75, v86);
            let v88 = b.get(alu::ACC[s54 as usize]);
            let v89 = b.get(FLAGS);
            let v90 = b.extract(v88, 0, Width::new(40));
            let v91 = b.konst(Width::new(1), 0x0);
            let v92 = b.concat(v91, v90);
            let v93 = b.extract(v87, 0, Width::new(40));
            let v94 = b.konst(Width::new(1), 0x0);
            let v95 = b.concat(v94, v93);
            let v96 = b.bin(BinOp::Add, v92, v95);
            let v97 = b.bin(BinOp::Xor, v92, v95);
            let v98 = b.not(v97);
            let v99 = b.bin(BinOp::Xor, v92, v96);
            let v100 = b.bin(BinOp::And, v98, v99);
            let v101 = b.extract(v89, 7, Width::new(1));
            let v102 = b.extract(v100, 39, Width::new(1));
            let v103 = b.bin(BinOp::Or, v101, v102);
            let v104 = b.extract(v96, 0, Width::new(40));
            let v105 = b.sext(v104, Width::new(64));
            let v106 = b.extract(v89, 8, Width::new(8));
            let v107 = b.extract(v89, 5, Width::new(2));
            let v108 = b.extract(v100, 39, Width::new(1));
            let v109 = b.extract(v96, 40, Width::new(1));
            let v110 = b.extract(v89, 0, Width::new(3));
            let v111 = b.concat(v109, v110);
            let v112 = b.concat(v108, v111);
            let v113 = b.concat(v107, v112);
            let v114 = b.concat(v103, v113);
            let v115 = b.concat(v106, v114);
            let v116 = b.get(M0);
            let v117 = b.konst(Width::new(64), 0x0);
            let v118 = b.cmp(CmpOp::Eq, v105, v117);
            let v119 = b.extract(v105, 0, Width::new(32));
            let v120 = b.sext(v119, Width::new(64));
            let v121 = b.cmp(CmpOp::Ne, v105, v120);
            let v122 = b.not(v121);
            let v123 = b.extract(v105, 31, Width::new(1));
            let v124 = b.extract(v105, 30, Width::new(1));
            let v125 = b.cmp(CmpOp::Ne, v123, v124);
            let v126 = b.and(v122, v125);
            let v127 = b.or(v118, v126);
            let v128 = b.extract(v115, 6, Width::new(10));
            let v130 = b.konst(Width::new(1), 0x1);
            let v131 = b.konst(Width::new(1), 0x0);
            let v132 = b.select(v121, v130, v131);
            let v133 = b.extract(v115, 3, Width::new(2));
            let v135 = b.konst(Width::new(1), 0x1);
            let v136 = b.konst(Width::new(1), 0x0);
            let v137 = b.select(v127, v135, v136);
            let v138 = b.extract(v105, 39, Width::new(1));
            let v140 = b.konst(Width::new(1), 0x1);
            let v141 = b.konst(Width::new(1), 0x0);
            let v142 = b.select(v118, v140, v141);
            let v143 = b.concat(v138, v142);
            let v144 = b.concat(v137, v143);
            let v145 = b.concat(v133, v144);
            let v146 = b.concat(v132, v145);
            let v147 = b.concat(v128, v146);
            let v148 = b.extract(v147, 5, Width::new(1));
            let v149 = b.konst(Width::new(1), 0x1);
            let v150 = b.cmp(CmpOp::Eq, v148, v149);
            let v151 = b.extract(v116, 1, Width::new(1));
            let v152 = b.konst(Width::new(1), 0x0);
            let v153 = b.cmp(CmpOp::Eq, v151, v152);
            let v154 = b.and(v150, v153);
            let v155 = b.extract(v105, 39, Width::new(1));
            let v156 = b.konst(Width::new(1), 0x1);
            let v157 = b.cmp(CmpOp::Eq, v155, v156);
            let v159 = b.konst(Width::new(64), 0xffffffff80000000);
            let v160 = b.konst(Width::new(64), 0x7fffffff);
            let v161 = b.select(v157, v159, v160);
            let v163 = b.select(v154, v161, v105);
            let v164 = b.extract(v147, 7, Width::new(9));
            let v165 = b.extract(v147, 6, Width::new(1));
            let v167 = b.konst(Width::new(1), 0x1);
            let v168 = b.konst(Width::new(1), 0x0);
            let v169 = b.select(v154, v167, v168);
            let v170 = b.bin(BinOp::Or, v165, v169);
            let v171 = b.extract(v147, 0, Width::new(6));
            let v172 = b.concat(v170, v171);
            let v173 = b.concat(v164, v172);
            b.set(FLAGS, v173);
            b.set(alu::ACC[s54 as usize], v163);
            let v174 = b.extract(v53, 0, Width::new(16));
            let v175 = b.get(M0);
            let v176 = b.extract(v175, 5, Width::new(1));
            let v177 = b.konst(Width::new(1), 0x1);
            let v178 = b.cmp(CmpOp::Eq, v176, v177);
            let v179 = b.extract(v174, 8, Width::new(8));
            let v180 = b.konst(Width::new(8), 0x0);
            let v181 = b.concat(v180, v179);
            let v183 = b.get(M0);
            let v184 = b.extract(v183, 6, Width::new(1));
            let v185 = b.konst(Width::new(1), 0x1);
            let v186 = b.cmp(CmpOp::Eq, v184, v185);
            let v188 = b.extract(v174, 0, Width::new(8));
            let v189 = b.konst(Width::new(8), 0x0);
            let v190 = b.concat(v189, v188);
            let v193 = b.select(v186, v190, v174);
            let v194 = b.select(v178, v181, v193);
            let v195 = b.sext(v174, Width::new(32));
            let v196 = b.sext(v194, Width::new(32));
            let v197 = b.bin(BinOp::Mul, v195, v196);
            b.set(X0, v174);
            b.set(Y0, v174);
            b.set(P0, v197);
            let v198 = b.extract(v197, 31, Width::new(1));
            let v199 = b.konst(Width::new(15), 0x0);
            let v200 = b.concat(v199, v198);
            b.set(PE0, v200);
        }
        6 if w & 0xfee0 == 0x9ea0 => {
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.zext(v4, Width::new(64));
            let s6: bool = s2 == 0xbu128;
            let v7 = b.get([P0, P1][0x0u128 as usize]);
            let v8 = b.get([PE0, PE1][0x0u128 as usize]);
            let v9 = b.get([PS0, PS1][0x0u128 as usize]);
            let v10 = b.extract(v8, 0, Width::new(1));
            let v11 = b.concat(v10, v7);
            let v12 = b.extract(v9, 1, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v15 = b.extract(v9, 0, Width::new(1));
            let v16 = b.konst(Width::new(1), 0x1);
            let v17 = b.cmp(CmpOp::Eq, v15, v16);
            let v19 = b.konst(Width::new(2), 0x0);
            let v20 = b.concat(v11, v19);
            let v21 = b.sext(v20, Width::new(64));
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.concat(v11, v24);
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.select(v17, v21, v26);
            let v29 = b.extract(v9, 0, Width::new(1));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.cmp(CmpOp::Eq, v29, v30);
            let v33 = b.extract(v11, 1, Width::new(32));
            let v34 = b.sext(v33, Width::new(64));
            let v37 = b.sext(v11, Width::new(64));
            let v38 = b.select(v31, v34, v37);
            let v39 = b.select(v14, v27, v38);
            let s41: bool = s2 == 0x18u128;
            let v43 = b.get(alu::ACC[0x2u128 as usize]);
            let s46: bool = s2 == 0x19u128;
            let v48 = b.get(alu::ACC[0x3u128 as usize]);
            let v51 = if s46 { v48 } else { v5 };
            let v52 = if s41 { v43 } else { v51 };
            let v53 = if s6 { v39 } else { v52 };
            let s54: u128 = (w >> 8) & 0x3;
            let v55 = b.get(alu::ACC[s54 as usize]);
            let v56 = b.get(FLAGS);
            let v57 = b.extract(v55, 0, Width::new(40));
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.concat(v58, v57);
            let v60 = b.extract(v53, 0, Width::new(40));
            let v61 = b.konst(Width::new(1), 0x0);
            let v62 = b.concat(v61, v60);
            let v63 = b.bin(BinOp::Sub, v59, v62);
            let v64 = b.bin(BinOp::Xor, v59, v62);
            let v65 = b.bin(BinOp::Xor, v59, v63);
            let v66 = b.bin(BinOp::And, v64, v65);
            let v67 = b.extract(v56, 7, Width::new(1));
            let v68 = b.extract(v66, 39, Width::new(1));
            let v69 = b.bin(BinOp::Or, v67, v68);
            let v70 = b.extract(v63, 0, Width::new(40));
            let v71 = b.sext(v70, Width::new(64));
            let v72 = b.extract(v56, 8, Width::new(8));
            let v73 = b.extract(v56, 5, Width::new(2));
            let v74 = b.extract(v66, 39, Width::new(1));
            let v75 = b.extract(v63, 40, Width::new(1));
            let v76 = b.extract(v56, 0, Width::new(3));
            let v77 = b.concat(v75, v76);
            let v78 = b.concat(v74, v77);
            let v79 = b.concat(v73, v78);
            let v80 = b.concat(v69, v79);
            let v81 = b.concat(v72, v80);
            let v82 = b.konst(Width::new(64), 0x0);
            let v83 = b.cmp(CmpOp::Eq, v71, v82);
            let v84 = b.extract(v71, 0, Width::new(32));
            let v85 = b.sext(v84, Width::new(64));
            let v86 = b.cmp(CmpOp::Ne, v71, v85);
            let v87 = b.not(v86);
            let v88 = b.extract(v71, 31, Width::new(1));
            let v89 = b.extract(v71, 30, Width::new(1));
            let v90 = b.cmp(CmpOp::Ne, v88, v89);
            let v91 = b.and(v87, v90);
            let v92 = b.or(v83, v91);
            let v93 = b.extract(v81, 6, Width::new(10));
            let v95 = b.konst(Width::new(1), 0x1);
            let v96 = b.konst(Width::new(1), 0x0);
            let v97 = b.select(v86, v95, v96);
            let v98 = b.extract(v81, 3, Width::new(2));
            let v100 = b.konst(Width::new(1), 0x1);
            let v101 = b.konst(Width::new(1), 0x0);
            let v102 = b.select(v92, v100, v101);
            let v103 = b.extract(v71, 39, Width::new(1));
            let v105 = b.konst(Width::new(1), 0x1);
            let v106 = b.konst(Width::new(1), 0x0);
            let v107 = b.select(v83, v105, v106);
            let v108 = b.concat(v103, v107);
            let v109 = b.concat(v102, v108);
            let v110 = b.concat(v98, v109);
            let v111 = b.concat(v97, v110);
            let v112 = b.concat(v93, v111);
            b.set(FLAGS, v112);
        }
        7 => {
            let s1: u128 = (w >> 4) & 0x1;
            let v2 = b.get(R6);
            let v3 = b.zext(v2, Width::new(64));
            let s4: u128 = (0x1u128 << 1) | s1;
            let v5 = b.get(alu::ACC[s4 as usize]);
            let v6 = b.bin(BinOp::Or, v5, v3);
            let v7 = b.get(FLAGS);
            let v8 = b.konst(Width::new(64), 0x0);
            let v9 = b.cmp(CmpOp::Eq, v6, v8);
            let v10 = b.extract(v6, 0, Width::new(32));
            let v11 = b.sext(v10, Width::new(64));
            let v12 = b.cmp(CmpOp::Ne, v6, v11);
            let v13 = b.not(v12);
            let v14 = b.extract(v6, 31, Width::new(1));
            let v15 = b.extract(v6, 30, Width::new(1));
            let v16 = b.cmp(CmpOp::Ne, v14, v15);
            let v17 = b.and(v13, v16);
            let v18 = b.or(v9, v17);
            let v19 = b.extract(v7, 6, Width::new(10));
            let v21 = b.konst(Width::new(1), 0x1);
            let v22 = b.konst(Width::new(1), 0x0);
            let v23 = b.select(v12, v21, v22);
            let v24 = b.extract(v7, 3, Width::new(2));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.konst(Width::new(1), 0x0);
            let v28 = b.select(v18, v26, v27);
            let v29 = b.extract(v6, 39, Width::new(1));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.konst(Width::new(1), 0x0);
            let v33 = b.select(v9, v31, v32);
            let v34 = b.concat(v29, v33);
            let v35 = b.concat(v28, v34);
            let v36 = b.concat(v24, v35);
            let v37 = b.concat(v23, v36);
            let v38 = b.concat(v19, v37);
            b.set(FLAGS, v38);
            b.set(alu::ACC[s4 as usize], v6);
        }
        8 => {
            let s1: u128 = (w >> 4) & 0x1;
            let v2 = b.get(R6);
            let v3 = b.zext(v2, Width::new(64));
            let s4: u128 = (0x1u128 << 1) | s1;
            let v5 = b.get(alu::ACC[s4 as usize]);
            let v6 = b.bin(BinOp::And, v5, v3);
            let v7 = b.get(FLAGS);
            let v8 = b.konst(Width::new(64), 0x0);
            let v9 = b.cmp(CmpOp::Eq, v6, v8);
            let v10 = b.extract(v6, 0, Width::new(32));
            let v11 = b.sext(v10, Width::new(64));
            let v12 = b.cmp(CmpOp::Ne, v6, v11);
            let v13 = b.not(v12);
            let v14 = b.extract(v6, 31, Width::new(1));
            let v15 = b.extract(v6, 30, Width::new(1));
            let v16 = b.cmp(CmpOp::Ne, v14, v15);
            let v17 = b.and(v13, v16);
            let v18 = b.or(v9, v17);
            let v19 = b.extract(v7, 6, Width::new(10));
            let v21 = b.konst(Width::new(1), 0x1);
            let v22 = b.konst(Width::new(1), 0x0);
            let v23 = b.select(v12, v21, v22);
            let v24 = b.extract(v7, 3, Width::new(2));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.konst(Width::new(1), 0x0);
            let v28 = b.select(v18, v26, v27);
            let v29 = b.extract(v6, 39, Width::new(1));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.konst(Width::new(1), 0x0);
            let v33 = b.select(v9, v31, v32);
            let v34 = b.concat(v29, v33);
            let v35 = b.concat(v28, v34);
            let v36 = b.concat(v24, v35);
            let v37 = b.concat(v23, v36);
            let v38 = b.concat(v19, v37);
            b.set(FLAGS, v38);
            b.set(alu::ACC[s4 as usize], v6);
        }
        9 => {
            let s1: u128 = (w >> 4) & 0x1;
            let v2 = b.get(R6);
            let v3 = b.zext(v2, Width::new(64));
            let s4: u128 = (0x1u128 << 1) | s1;
            let v5 = b.get(alu::ACC[s4 as usize]);
            let v6 = b.bin(BinOp::Xor, v5, v3);
            let v7 = b.get(FLAGS);
            let v8 = b.konst(Width::new(64), 0x0);
            let v9 = b.cmp(CmpOp::Eq, v6, v8);
            let v10 = b.extract(v6, 0, Width::new(32));
            let v11 = b.sext(v10, Width::new(64));
            let v12 = b.cmp(CmpOp::Ne, v6, v11);
            let v13 = b.not(v12);
            let v14 = b.extract(v6, 31, Width::new(1));
            let v15 = b.extract(v6, 30, Width::new(1));
            let v16 = b.cmp(CmpOp::Ne, v14, v15);
            let v17 = b.and(v13, v16);
            let v18 = b.or(v9, v17);
            let v19 = b.extract(v7, 6, Width::new(10));
            let v21 = b.konst(Width::new(1), 0x1);
            let v22 = b.konst(Width::new(1), 0x0);
            let v23 = b.select(v12, v21, v22);
            let v24 = b.extract(v7, 3, Width::new(2));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.konst(Width::new(1), 0x0);
            let v28 = b.select(v18, v26, v27);
            let v29 = b.extract(v6, 39, Width::new(1));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.konst(Width::new(1), 0x0);
            let v33 = b.select(v9, v31, v32);
            let v34 = b.concat(v29, v33);
            let v35 = b.concat(v28, v34);
            let v36 = b.concat(v24, v35);
            let v37 = b.concat(v23, v36);
            let v38 = b.concat(v19, v37);
            b.set(FLAGS, v38);
            b.set(alu::ACC[s4 as usize], v6);
        }
        10 => {
            let s1: u128 = (w >> 4) & 0x1;
            let v2 = b.get(R6);
            let v3 = b.sext(v2, Width::new(64));
            let s4: u128 = (0x1u128 << 1) | s1;
            let v5 = b.get(alu::ACC[s4 as usize]);
            let v6 = b.get(FLAGS);
            let v7 = b.extract(v5, 0, Width::new(40));
            let v8 = b.konst(Width::new(1), 0x0);
            let v9 = b.concat(v8, v7);
            let v10 = b.extract(v3, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.bin(BinOp::Add, v9, v12);
            let v14 = b.bin(BinOp::Xor, v9, v12);
            let v15 = b.not(v14);
            let v16 = b.bin(BinOp::Xor, v9, v13);
            let v17 = b.bin(BinOp::And, v15, v16);
            let v18 = b.extract(v6, 7, Width::new(1));
            let v19 = b.extract(v17, 39, Width::new(1));
            let v20 = b.bin(BinOp::Or, v18, v19);
            let v21 = b.extract(v13, 0, Width::new(40));
            let v22 = b.sext(v21, Width::new(64));
            let v23 = b.extract(v6, 8, Width::new(8));
            let v24 = b.extract(v6, 5, Width::new(2));
            let v25 = b.extract(v17, 39, Width::new(1));
            let v26 = b.extract(v13, 40, Width::new(1));
            let v27 = b.extract(v6, 0, Width::new(3));
            let v28 = b.concat(v26, v27);
            let v29 = b.concat(v25, v28);
            let v30 = b.concat(v24, v29);
            let v31 = b.concat(v20, v30);
            let v32 = b.concat(v23, v31);
            let v33 = b.get(M0);
            let v34 = b.konst(Width::new(64), 0x0);
            let v35 = b.cmp(CmpOp::Eq, v22, v34);
            let v36 = b.extract(v22, 0, Width::new(32));
            let v37 = b.sext(v36, Width::new(64));
            let v38 = b.cmp(CmpOp::Ne, v22, v37);
            let v39 = b.not(v38);
            let v40 = b.extract(v22, 31, Width::new(1));
            let v41 = b.extract(v22, 30, Width::new(1));
            let v42 = b.cmp(CmpOp::Ne, v40, v41);
            let v43 = b.and(v39, v42);
            let v44 = b.or(v35, v43);
            let v45 = b.extract(v32, 6, Width::new(10));
            let v47 = b.konst(Width::new(1), 0x1);
            let v48 = b.konst(Width::new(1), 0x0);
            let v49 = b.select(v38, v47, v48);
            let v50 = b.extract(v32, 3, Width::new(2));
            let v52 = b.konst(Width::new(1), 0x1);
            let v53 = b.konst(Width::new(1), 0x0);
            let v54 = b.select(v44, v52, v53);
            let v55 = b.extract(v22, 39, Width::new(1));
            let v57 = b.konst(Width::new(1), 0x1);
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.select(v35, v57, v58);
            let v60 = b.concat(v55, v59);
            let v61 = b.concat(v54, v60);
            let v62 = b.concat(v50, v61);
            let v63 = b.concat(v49, v62);
            let v64 = b.concat(v45, v63);
            let v65 = b.extract(v64, 5, Width::new(1));
            let v66 = b.konst(Width::new(1), 0x1);
            let v67 = b.cmp(CmpOp::Eq, v65, v66);
            let v68 = b.extract(v33, 1, Width::new(1));
            let v69 = b.konst(Width::new(1), 0x0);
            let v70 = b.cmp(CmpOp::Eq, v68, v69);
            let v71 = b.and(v67, v70);
            let v72 = b.extract(v22, 39, Width::new(1));
            let v73 = b.konst(Width::new(1), 0x1);
            let v74 = b.cmp(CmpOp::Eq, v72, v73);
            let v76 = b.konst(Width::new(64), 0xffffffff80000000);
            let v77 = b.konst(Width::new(64), 0x7fffffff);
            let v78 = b.select(v74, v76, v77);
            let v80 = b.select(v71, v78, v22);
            let v81 = b.extract(v64, 7, Width::new(9));
            let v82 = b.extract(v64, 6, Width::new(1));
            let v84 = b.konst(Width::new(1), 0x1);
            let v85 = b.konst(Width::new(1), 0x0);
            let v86 = b.select(v71, v84, v85);
            let v87 = b.bin(BinOp::Or, v82, v86);
            let v88 = b.extract(v64, 0, Width::new(6));
            let v89 = b.concat(v87, v88);
            let v90 = b.concat(v81, v89);
            b.set(FLAGS, v90);
            b.set(alu::ACC[s4 as usize], v80);
        }
        11 => {
            let s1: u128 = (w >> 4) & 0x1;
            let v2 = b.get(R6);
            let v3 = b.zext(v2, Width::new(64));
            let s4: u128 = (0x1u128 << 1) | s1;
            let v5 = b.get(FLAGS);
            let v6 = b.extract(v5, 1, Width::new(15));
            let v7 = b.get(alu::ACC[s4 as usize]);
            let v8 = b.extract(v7, 0, Width::new(16));
            let v9 = b.extract(v3, 0, Width::new(16));
            let v10 = b.bin(BinOp::And, v8, v9);
            let v11 = b.konst(Width::new(16), 0x0);
            let v12 = b.cmp(CmpOp::Eq, v10, v11);
            let v14 = b.konst(Width::new(1), 0x1);
            let v15 = b.konst(Width::new(1), 0x0);
            let v16 = b.select(v12, v14, v15);
            let v17 = b.concat(v6, v16);
            b.set(FLAGS, v17);
        }
        12 => {
            let s1: u128 = (w >> 4) & 0x1;
            let v2 = b.get(R6);
            let v3 = b.zext(v2, Width::new(64));
            let s4: u128 = (0x1u128 << 1) | s1;
            let v5 = b.get(FLAGS);
            let v6 = b.extract(v5, 1, Width::new(15));
            let v7 = b.get(alu::ACC[s4 as usize]);
            let v8 = b.extract(v7, 0, Width::new(16));
            let v9 = b.extract(v3, 0, Width::new(16));
            let v10 = b.not(v9);
            let v11 = b.bin(BinOp::And, v8, v10);
            let v12 = b.konst(Width::new(16), 0x0);
            let v13 = b.cmp(CmpOp::Eq, v11, v12);
            let v15 = b.konst(Width::new(1), 0x1);
            let v16 = b.konst(Width::new(1), 0x0);
            let v17 = b.select(v13, v15, v16);
            let v18 = b.concat(v6, v17);
            b.set(FLAGS, v18);
        }
        13 => {
            let s1: u128 = (w >> 4) & 0x1;
            let v2 = b.get(R6);
            let v3 = b.sext(v2, Width::new(64));
            let s4: u128 = (0x1u128 << 1) | s1;
            let v5 = b.get(alu::ACC[s4 as usize]);
            let v6 = b.get(FLAGS);
            let v7 = b.extract(v5, 0, Width::new(40));
            let v8 = b.konst(Width::new(1), 0x0);
            let v9 = b.concat(v8, v7);
            let v10 = b.extract(v3, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.bin(BinOp::Sub, v9, v12);
            let v14 = b.bin(BinOp::Xor, v9, v12);
            let v15 = b.bin(BinOp::Xor, v9, v13);
            let v16 = b.bin(BinOp::And, v14, v15);
            let v17 = b.extract(v6, 7, Width::new(1));
            let v18 = b.extract(v16, 39, Width::new(1));
            let v19 = b.bin(BinOp::Or, v17, v18);
            let v20 = b.extract(v13, 0, Width::new(40));
            let v21 = b.sext(v20, Width::new(64));
            let v22 = b.extract(v6, 8, Width::new(8));
            let v23 = b.extract(v6, 5, Width::new(2));
            let v24 = b.extract(v16, 39, Width::new(1));
            let v25 = b.extract(v13, 40, Width::new(1));
            let v26 = b.extract(v6, 0, Width::new(3));
            let v27 = b.concat(v25, v26);
            let v28 = b.concat(v24, v27);
            let v29 = b.concat(v23, v28);
            let v30 = b.concat(v19, v29);
            let v31 = b.concat(v22, v30);
            let v32 = b.konst(Width::new(64), 0x0);
            let v33 = b.cmp(CmpOp::Eq, v21, v32);
            let v34 = b.extract(v21, 0, Width::new(32));
            let v35 = b.sext(v34, Width::new(64));
            let v36 = b.cmp(CmpOp::Ne, v21, v35);
            let v37 = b.not(v36);
            let v38 = b.extract(v21, 31, Width::new(1));
            let v39 = b.extract(v21, 30, Width::new(1));
            let v40 = b.cmp(CmpOp::Ne, v38, v39);
            let v41 = b.and(v37, v40);
            let v42 = b.or(v33, v41);
            let v43 = b.extract(v31, 6, Width::new(10));
            let v45 = b.konst(Width::new(1), 0x1);
            let v46 = b.konst(Width::new(1), 0x0);
            let v47 = b.select(v36, v45, v46);
            let v48 = b.extract(v31, 3, Width::new(2));
            let v50 = b.konst(Width::new(1), 0x1);
            let v51 = b.konst(Width::new(1), 0x0);
            let v52 = b.select(v42, v50, v51);
            let v53 = b.extract(v21, 39, Width::new(1));
            let v55 = b.konst(Width::new(1), 0x1);
            let v56 = b.konst(Width::new(1), 0x0);
            let v57 = b.select(v33, v55, v56);
            let v58 = b.concat(v53, v57);
            let v59 = b.concat(v52, v58);
            let v60 = b.concat(v48, v59);
            let v61 = b.concat(v47, v60);
            let v62 = b.concat(v43, v61);
            b.set(FLAGS, v62);
        }
        14 => {
            let s1: u128 = (w >> 4) & 0x1;
            let v2 = b.get(R6);
            let v3 = b.sext(v2, Width::new(64));
            let s4: u128 = (0x1u128 << 1) | s1;
            let v5 = b.get(alu::ACC[s4 as usize]);
            let v6 = b.get(FLAGS);
            let v7 = b.extract(v5, 0, Width::new(40));
            let v8 = b.konst(Width::new(1), 0x0);
            let v9 = b.concat(v8, v7);
            let v10 = b.extract(v3, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.bin(BinOp::Sub, v9, v12);
            let v14 = b.bin(BinOp::Xor, v9, v12);
            let v15 = b.bin(BinOp::Xor, v9, v13);
            let v16 = b.bin(BinOp::And, v14, v15);
            let v17 = b.extract(v6, 7, Width::new(1));
            let v18 = b.extract(v16, 39, Width::new(1));
            let v19 = b.bin(BinOp::Or, v17, v18);
            let v20 = b.extract(v13, 0, Width::new(40));
            let v21 = b.sext(v20, Width::new(64));
            let v22 = b.extract(v6, 8, Width::new(8));
            let v23 = b.extract(v6, 5, Width::new(2));
            let v24 = b.extract(v16, 39, Width::new(1));
            let v25 = b.extract(v13, 40, Width::new(1));
            let v26 = b.extract(v6, 0, Width::new(3));
            let v27 = b.concat(v25, v26);
            let v28 = b.concat(v24, v27);
            let v29 = b.concat(v23, v28);
            let v30 = b.concat(v19, v29);
            let v31 = b.concat(v22, v30);
            let v32 = b.get(M0);
            let v33 = b.konst(Width::new(64), 0x0);
            let v34 = b.cmp(CmpOp::Eq, v21, v33);
            let v35 = b.extract(v21, 0, Width::new(32));
            let v36 = b.sext(v35, Width::new(64));
            let v37 = b.cmp(CmpOp::Ne, v21, v36);
            let v38 = b.not(v37);
            let v39 = b.extract(v21, 31, Width::new(1));
            let v40 = b.extract(v21, 30, Width::new(1));
            let v41 = b.cmp(CmpOp::Ne, v39, v40);
            let v42 = b.and(v38, v41);
            let v43 = b.or(v34, v42);
            let v44 = b.extract(v31, 6, Width::new(10));
            let v46 = b.konst(Width::new(1), 0x1);
            let v47 = b.konst(Width::new(1), 0x0);
            let v48 = b.select(v37, v46, v47);
            let v49 = b.extract(v31, 3, Width::new(2));
            let v51 = b.konst(Width::new(1), 0x1);
            let v52 = b.konst(Width::new(1), 0x0);
            let v53 = b.select(v43, v51, v52);
            let v54 = b.extract(v21, 39, Width::new(1));
            let v56 = b.konst(Width::new(1), 0x1);
            let v57 = b.konst(Width::new(1), 0x0);
            let v58 = b.select(v34, v56, v57);
            let v59 = b.concat(v54, v58);
            let v60 = b.concat(v53, v59);
            let v61 = b.concat(v49, v60);
            let v62 = b.concat(v48, v61);
            let v63 = b.concat(v44, v62);
            let v64 = b.extract(v63, 5, Width::new(1));
            let v65 = b.konst(Width::new(1), 0x1);
            let v66 = b.cmp(CmpOp::Eq, v64, v65);
            let v67 = b.extract(v32, 1, Width::new(1));
            let v68 = b.konst(Width::new(1), 0x0);
            let v69 = b.cmp(CmpOp::Eq, v67, v68);
            let v70 = b.and(v66, v69);
            let v71 = b.extract(v21, 39, Width::new(1));
            let v72 = b.konst(Width::new(1), 0x1);
            let v73 = b.cmp(CmpOp::Eq, v71, v72);
            let v75 = b.konst(Width::new(64), 0xffffffff80000000);
            let v76 = b.konst(Width::new(64), 0x7fffffff);
            let v77 = b.select(v73, v75, v76);
            let v79 = b.select(v70, v77, v21);
            let v80 = b.extract(v63, 7, Width::new(9));
            let v81 = b.extract(v63, 6, Width::new(1));
            let v83 = b.konst(Width::new(1), 0x1);
            let v84 = b.konst(Width::new(1), 0x0);
            let v85 = b.select(v70, v83, v84);
            let v86 = b.bin(BinOp::Or, v81, v85);
            let v87 = b.extract(v63, 0, Width::new(6));
            let v88 = b.concat(v86, v87);
            let v89 = b.concat(v80, v88);
            b.set(FLAGS, v89);
            b.set(alu::ACC[s4 as usize], v79);
        }
        15 => {
            let v2 = b.get(R6);
            let v3 = b.zext(v2, Width::new(64));
            let s4: u128 = w & 0x3;
            let v5 = b.get([P0, P1][0x0u128 as usize]);
            let v6 = b.get([PE0, PE1][0x0u128 as usize]);
            let v7 = b.get([PS0, PS1][0x0u128 as usize]);
            let v8 = b.extract(v6, 0, Width::new(1));
            let v9 = b.concat(v8, v5);
            let v10 = b.extract(v7, 1, Width::new(1));
            let v11 = b.konst(Width::new(1), 0x1);
            let v12 = b.cmp(CmpOp::Eq, v10, v11);
            let v13 = b.extract(v7, 0, Width::new(1));
            let v14 = b.konst(Width::new(1), 0x1);
            let v15 = b.cmp(CmpOp::Eq, v13, v14);
            let v17 = b.konst(Width::new(2), 0x0);
            let v18 = b.concat(v9, v17);
            let v19 = b.sext(v18, Width::new(64));
            let v22 = b.konst(Width::new(1), 0x0);
            let v23 = b.concat(v9, v22);
            let v24 = b.sext(v23, Width::new(64));
            let v25 = b.select(v15, v19, v24);
            let v27 = b.extract(v7, 0, Width::new(1));
            let v28 = b.konst(Width::new(1), 0x1);
            let v29 = b.cmp(CmpOp::Eq, v27, v28);
            let v31 = b.extract(v9, 1, Width::new(32));
            let v32 = b.sext(v31, Width::new(64));
            let v35 = b.sext(v9, Width::new(64));
            let v36 = b.select(v29, v32, v35);
            let v37 = b.select(v12, v25, v36);
            let v38 = b.get(alu::ACC[s4 as usize]);
            let v39 = b.get(FLAGS);
            let v40 = b.extract(v38, 0, Width::new(40));
            let v41 = b.konst(Width::new(1), 0x0);
            let v42 = b.concat(v41, v40);
            let v43 = b.extract(v37, 0, Width::new(40));
            let v44 = b.konst(Width::new(1), 0x0);
            let v45 = b.concat(v44, v43);
            let v46 = b.bin(BinOp::Sub, v42, v45);
            let v47 = b.bin(BinOp::Xor, v42, v45);
            let v48 = b.bin(BinOp::Xor, v42, v46);
            let v49 = b.bin(BinOp::And, v47, v48);
            let v50 = b.extract(v39, 7, Width::new(1));
            let v51 = b.extract(v49, 39, Width::new(1));
            let v52 = b.bin(BinOp::Or, v50, v51);
            let v53 = b.extract(v46, 0, Width::new(40));
            let v54 = b.sext(v53, Width::new(64));
            let v55 = b.extract(v39, 8, Width::new(8));
            let v56 = b.extract(v39, 5, Width::new(2));
            let v57 = b.extract(v49, 39, Width::new(1));
            let v58 = b.extract(v46, 40, Width::new(1));
            let v59 = b.extract(v39, 0, Width::new(3));
            let v60 = b.concat(v58, v59);
            let v61 = b.concat(v57, v60);
            let v62 = b.concat(v56, v61);
            let v63 = b.concat(v52, v62);
            let v64 = b.concat(v55, v63);
            let v65 = b.get(M0);
            let v66 = b.konst(Width::new(64), 0x0);
            let v67 = b.cmp(CmpOp::Eq, v54, v66);
            let v68 = b.extract(v54, 0, Width::new(32));
            let v69 = b.sext(v68, Width::new(64));
            let v70 = b.cmp(CmpOp::Ne, v54, v69);
            let v71 = b.not(v70);
            let v72 = b.extract(v54, 31, Width::new(1));
            let v73 = b.extract(v54, 30, Width::new(1));
            let v74 = b.cmp(CmpOp::Ne, v72, v73);
            let v75 = b.and(v71, v74);
            let v76 = b.or(v67, v75);
            let v77 = b.extract(v64, 6, Width::new(10));
            let v79 = b.konst(Width::new(1), 0x1);
            let v80 = b.konst(Width::new(1), 0x0);
            let v81 = b.select(v70, v79, v80);
            let v82 = b.extract(v64, 3, Width::new(2));
            let v84 = b.konst(Width::new(1), 0x1);
            let v85 = b.konst(Width::new(1), 0x0);
            let v86 = b.select(v76, v84, v85);
            let v87 = b.extract(v54, 39, Width::new(1));
            let v89 = b.konst(Width::new(1), 0x1);
            let v90 = b.konst(Width::new(1), 0x0);
            let v91 = b.select(v67, v89, v90);
            let v92 = b.concat(v87, v91);
            let v93 = b.concat(v86, v92);
            let v94 = b.concat(v82, v93);
            let v95 = b.concat(v81, v94);
            let v96 = b.concat(v77, v95);
            let v97 = b.extract(v96, 5, Width::new(1));
            let v98 = b.konst(Width::new(1), 0x1);
            let v99 = b.cmp(CmpOp::Eq, v97, v98);
            let v100 = b.extract(v65, 1, Width::new(1));
            let v101 = b.konst(Width::new(1), 0x0);
            let v102 = b.cmp(CmpOp::Eq, v100, v101);
            let v103 = b.and(v99, v102);
            let v104 = b.extract(v54, 39, Width::new(1));
            let v105 = b.konst(Width::new(1), 0x1);
            let v106 = b.cmp(CmpOp::Eq, v104, v105);
            let v108 = b.konst(Width::new(64), 0xffffffff80000000);
            let v109 = b.konst(Width::new(64), 0x7fffffff);
            let v110 = b.select(v106, v108, v109);
            let v112 = b.select(v103, v110, v54);
            let v113 = b.extract(v96, 7, Width::new(9));
            let v114 = b.extract(v96, 6, Width::new(1));
            let v116 = b.konst(Width::new(1), 0x1);
            let v117 = b.konst(Width::new(1), 0x0);
            let v118 = b.select(v103, v116, v117);
            let v119 = b.bin(BinOp::Or, v114, v118);
            let v120 = b.extract(v96, 0, Width::new(6));
            let v121 = b.concat(v119, v120);
            let v122 = b.concat(v113, v121);
            b.set(FLAGS, v122);
            b.set(alu::ACC[s4 as usize], v112);
            let v123 = b.extract(v3, 0, Width::new(16));
            let v124 = b.get(Y0);
            let v125 = b.get(M0);
            let v126 = b.extract(v125, 5, Width::new(1));
            let v127 = b.konst(Width::new(1), 0x1);
            let v128 = b.cmp(CmpOp::Eq, v126, v127);
            let v129 = b.extract(v124, 8, Width::new(8));
            let v130 = b.konst(Width::new(8), 0x0);
            let v131 = b.concat(v130, v129);
            let v133 = b.get(M0);
            let v134 = b.extract(v133, 6, Width::new(1));
            let v135 = b.konst(Width::new(1), 0x1);
            let v136 = b.cmp(CmpOp::Eq, v134, v135);
            let v138 = b.extract(v124, 0, Width::new(8));
            let v139 = b.konst(Width::new(8), 0x0);
            let v140 = b.concat(v139, v138);
            let v143 = b.select(v136, v140, v124);
            let v144 = b.select(v128, v131, v143);
            let v145 = b.sext(v123, Width::new(32));
            let v146 = b.sext(v144, Width::new(32));
            let v147 = b.bin(BinOp::Mul, v145, v146);
            b.set(X0, v123);
            b.set(P0, v147);
            let v148 = b.extract(v147, 31, Width::new(1));
            let v149 = b.konst(Width::new(15), 0x0);
            let v150 = b.concat(v149, v148);
            b.set(PE0, v150);
        }
        16 => {
            let s1: u128 = w & 0x1;
            let v2 = b.get(R6);
            let v3 = b.konst(Width::new(16), 0x0);
            let v4 = b.concat(v2, v3);
            let v5 = b.sext(v4, Width::new(64));
            let s6: u128 = (0x1u128 << 1) | s1;
            let v7 = b.get(alu::ACC[s6 as usize]);
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v7, 0, Width::new(40));
            let v10 = b.konst(Width::new(1), 0x0);
            let v11 = b.concat(v10, v9);
            let v12 = b.extract(v5, 0, Width::new(40));
            let v13 = b.konst(Width::new(1), 0x0);
            let v14 = b.concat(v13, v12);
            let v15 = b.bin(BinOp::Add, v11, v14);
            let v16 = b.bin(BinOp::Xor, v11, v14);
            let v17 = b.not(v16);
            let v18 = b.bin(BinOp::Xor, v11, v15);
            let v19 = b.bin(BinOp::And, v17, v18);
            let v20 = b.extract(v8, 7, Width::new(1));
            let v21 = b.extract(v19, 39, Width::new(1));
            let v22 = b.bin(BinOp::Or, v20, v21);
            let v23 = b.extract(v15, 0, Width::new(40));
            let v24 = b.sext(v23, Width::new(64));
            let v25 = b.extract(v8, 8, Width::new(8));
            let v26 = b.extract(v8, 5, Width::new(2));
            let v27 = b.extract(v19, 39, Width::new(1));
            let v28 = b.extract(v15, 40, Width::new(1));
            let v29 = b.extract(v8, 0, Width::new(3));
            let v30 = b.concat(v28, v29);
            let v31 = b.concat(v27, v30);
            let v32 = b.concat(v26, v31);
            let v33 = b.concat(v22, v32);
            let v34 = b.concat(v25, v33);
            let v35 = b.get(M0);
            let v36 = b.konst(Width::new(64), 0x0);
            let v37 = b.cmp(CmpOp::Eq, v24, v36);
            let v38 = b.extract(v24, 0, Width::new(32));
            let v39 = b.sext(v38, Width::new(64));
            let v40 = b.cmp(CmpOp::Ne, v24, v39);
            let v41 = b.not(v40);
            let v42 = b.extract(v24, 31, Width::new(1));
            let v43 = b.extract(v24, 30, Width::new(1));
            let v44 = b.cmp(CmpOp::Ne, v42, v43);
            let v45 = b.and(v41, v44);
            let v46 = b.or(v37, v45);
            let v47 = b.extract(v34, 6, Width::new(10));
            let v49 = b.konst(Width::new(1), 0x1);
            let v50 = b.konst(Width::new(1), 0x0);
            let v51 = b.select(v40, v49, v50);
            let v52 = b.extract(v34, 3, Width::new(2));
            let v54 = b.konst(Width::new(1), 0x1);
            let v55 = b.konst(Width::new(1), 0x0);
            let v56 = b.select(v46, v54, v55);
            let v57 = b.extract(v24, 39, Width::new(1));
            let v59 = b.konst(Width::new(1), 0x1);
            let v60 = b.konst(Width::new(1), 0x0);
            let v61 = b.select(v37, v59, v60);
            let v62 = b.concat(v57, v61);
            let v63 = b.concat(v56, v62);
            let v64 = b.concat(v52, v63);
            let v65 = b.concat(v51, v64);
            let v66 = b.concat(v47, v65);
            let v67 = b.extract(v66, 5, Width::new(1));
            let v68 = b.konst(Width::new(1), 0x1);
            let v69 = b.cmp(CmpOp::Eq, v67, v68);
            let v70 = b.extract(v35, 1, Width::new(1));
            let v71 = b.konst(Width::new(1), 0x0);
            let v72 = b.cmp(CmpOp::Eq, v70, v71);
            let v73 = b.and(v69, v72);
            let v74 = b.extract(v24, 39, Width::new(1));
            let v75 = b.konst(Width::new(1), 0x1);
            let v76 = b.cmp(CmpOp::Eq, v74, v75);
            let v78 = b.konst(Width::new(64), 0xffffffff80000000);
            let v79 = b.konst(Width::new(64), 0x7fffffff);
            let v80 = b.select(v76, v78, v79);
            let v82 = b.select(v73, v80, v24);
            let v83 = b.extract(v66, 7, Width::new(9));
            let v84 = b.extract(v66, 6, Width::new(1));
            let v86 = b.konst(Width::new(1), 0x1);
            let v87 = b.konst(Width::new(1), 0x0);
            let v88 = b.select(v73, v86, v87);
            let v89 = b.bin(BinOp::Or, v84, v88);
            let v90 = b.extract(v66, 0, Width::new(6));
            let v91 = b.concat(v89, v90);
            let v92 = b.concat(v83, v91);
            b.set(FLAGS, v92);
            b.set(alu::ACC[s6 as usize], v82);
        }
        17 => {
            let v2 = b.get(R6);
            let v3 = b.zext(v2, Width::new(64));
            let s4: u128 = w & 0x3;
            let v5 = b.get(alu::ACC[s4 as usize]);
            let v6 = b.get(FLAGS);
            let v7 = b.extract(v5, 0, Width::new(40));
            let v8 = b.konst(Width::new(1), 0x0);
            let v9 = b.concat(v8, v7);
            let v10 = b.extract(v3, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.bin(BinOp::Add, v9, v12);
            let v14 = b.bin(BinOp::Xor, v9, v12);
            let v15 = b.not(v14);
            let v16 = b.bin(BinOp::Xor, v9, v13);
            let v17 = b.bin(BinOp::And, v15, v16);
            let v18 = b.extract(v6, 7, Width::new(1));
            let v19 = b.extract(v17, 39, Width::new(1));
            let v20 = b.bin(BinOp::Or, v18, v19);
            let v21 = b.extract(v13, 0, Width::new(40));
            let v22 = b.sext(v21, Width::new(64));
            let v23 = b.extract(v6, 8, Width::new(8));
            let v24 = b.extract(v6, 5, Width::new(2));
            let v25 = b.extract(v17, 39, Width::new(1));
            let v26 = b.extract(v13, 40, Width::new(1));
            let v27 = b.extract(v6, 0, Width::new(3));
            let v28 = b.concat(v26, v27);
            let v29 = b.concat(v25, v28);
            let v30 = b.concat(v24, v29);
            let v31 = b.concat(v20, v30);
            let v32 = b.concat(v23, v31);
            let v33 = b.get(M0);
            let v34 = b.konst(Width::new(64), 0x0);
            let v35 = b.cmp(CmpOp::Eq, v22, v34);
            let v36 = b.extract(v22, 0, Width::new(32));
            let v37 = b.sext(v36, Width::new(64));
            let v38 = b.cmp(CmpOp::Ne, v22, v37);
            let v39 = b.not(v38);
            let v40 = b.extract(v22, 31, Width::new(1));
            let v41 = b.extract(v22, 30, Width::new(1));
            let v42 = b.cmp(CmpOp::Ne, v40, v41);
            let v43 = b.and(v39, v42);
            let v44 = b.or(v35, v43);
            let v45 = b.extract(v32, 6, Width::new(10));
            let v47 = b.konst(Width::new(1), 0x1);
            let v48 = b.konst(Width::new(1), 0x0);
            let v49 = b.select(v38, v47, v48);
            let v50 = b.extract(v32, 3, Width::new(2));
            let v52 = b.konst(Width::new(1), 0x1);
            let v53 = b.konst(Width::new(1), 0x0);
            let v54 = b.select(v44, v52, v53);
            let v55 = b.extract(v22, 39, Width::new(1));
            let v57 = b.konst(Width::new(1), 0x1);
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.select(v35, v57, v58);
            let v60 = b.concat(v55, v59);
            let v61 = b.concat(v54, v60);
            let v62 = b.concat(v50, v61);
            let v63 = b.concat(v49, v62);
            let v64 = b.concat(v45, v63);
            let v65 = b.extract(v64, 5, Width::new(1));
            let v66 = b.konst(Width::new(1), 0x1);
            let v67 = b.cmp(CmpOp::Eq, v65, v66);
            let v68 = b.extract(v33, 1, Width::new(1));
            let v69 = b.konst(Width::new(1), 0x0);
            let v70 = b.cmp(CmpOp::Eq, v68, v69);
            let v71 = b.and(v67, v70);
            let v72 = b.extract(v22, 39, Width::new(1));
            let v73 = b.konst(Width::new(1), 0x1);
            let v74 = b.cmp(CmpOp::Eq, v72, v73);
            let v76 = b.konst(Width::new(64), 0xffffffff80000000);
            let v77 = b.konst(Width::new(64), 0x7fffffff);
            let v78 = b.select(v74, v76, v77);
            let v80 = b.select(v71, v78, v22);
            let v81 = b.extract(v64, 7, Width::new(9));
            let v82 = b.extract(v64, 6, Width::new(1));
            let v84 = b.konst(Width::new(1), 0x1);
            let v85 = b.konst(Width::new(1), 0x0);
            let v86 = b.select(v71, v84, v85);
            let v87 = b.bin(BinOp::Or, v82, v86);
            let v88 = b.extract(v64, 0, Width::new(6));
            let v89 = b.concat(v87, v88);
            let v90 = b.concat(v81, v89);
            b.set(FLAGS, v90);
            b.set(alu::ACC[s4 as usize], v80);
        }
        18 => {
            let v2 = b.get(R6);
            let v3 = b.konst(Width::new(16), 0x0);
            let v4 = b.concat(v2, v3);
            let v5 = b.sext(v4, Width::new(64));
            let s6: u128 = (w >> 8) & 0x3;
            let v7 = b.get(alu::ACC[s6 as usize]);
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v7, 0, Width::new(40));
            let v10 = b.konst(Width::new(1), 0x0);
            let v11 = b.concat(v10, v9);
            let v12 = b.extract(v5, 0, Width::new(40));
            let v13 = b.konst(Width::new(1), 0x0);
            let v14 = b.concat(v13, v12);
            let v15 = b.bin(BinOp::Sub, v11, v14);
            let v16 = b.bin(BinOp::Xor, v11, v14);
            let v17 = b.bin(BinOp::Xor, v11, v15);
            let v18 = b.bin(BinOp::And, v16, v17);
            let v19 = b.extract(v8, 7, Width::new(1));
            let v20 = b.extract(v18, 39, Width::new(1));
            let v21 = b.bin(BinOp::Or, v19, v20);
            let v22 = b.extract(v15, 0, Width::new(40));
            let v23 = b.sext(v22, Width::new(64));
            let v24 = b.extract(v8, 8, Width::new(8));
            let v25 = b.extract(v8, 5, Width::new(2));
            let v26 = b.extract(v18, 39, Width::new(1));
            let v27 = b.extract(v15, 40, Width::new(1));
            let v28 = b.extract(v8, 0, Width::new(3));
            let v29 = b.concat(v27, v28);
            let v30 = b.concat(v26, v29);
            let v31 = b.concat(v25, v30);
            let v32 = b.concat(v21, v31);
            let v33 = b.concat(v24, v32);
            let v34 = b.get(M0);
            let v35 = b.konst(Width::new(64), 0x0);
            let v36 = b.cmp(CmpOp::Eq, v23, v35);
            let v37 = b.extract(v23, 0, Width::new(32));
            let v38 = b.sext(v37, Width::new(64));
            let v39 = b.cmp(CmpOp::Ne, v23, v38);
            let v40 = b.not(v39);
            let v41 = b.extract(v23, 31, Width::new(1));
            let v42 = b.extract(v23, 30, Width::new(1));
            let v43 = b.cmp(CmpOp::Ne, v41, v42);
            let v44 = b.and(v40, v43);
            let v45 = b.or(v36, v44);
            let v46 = b.extract(v33, 6, Width::new(10));
            let v48 = b.konst(Width::new(1), 0x1);
            let v49 = b.konst(Width::new(1), 0x0);
            let v50 = b.select(v39, v48, v49);
            let v51 = b.extract(v33, 3, Width::new(2));
            let v53 = b.konst(Width::new(1), 0x1);
            let v54 = b.konst(Width::new(1), 0x0);
            let v55 = b.select(v45, v53, v54);
            let v56 = b.extract(v23, 39, Width::new(1));
            let v58 = b.konst(Width::new(1), 0x1);
            let v59 = b.konst(Width::new(1), 0x0);
            let v60 = b.select(v36, v58, v59);
            let v61 = b.concat(v56, v60);
            let v62 = b.concat(v55, v61);
            let v63 = b.concat(v51, v62);
            let v64 = b.concat(v50, v63);
            let v65 = b.concat(v46, v64);
            let v66 = b.extract(v65, 5, Width::new(1));
            let v67 = b.konst(Width::new(1), 0x1);
            let v68 = b.cmp(CmpOp::Eq, v66, v67);
            let v69 = b.extract(v34, 1, Width::new(1));
            let v70 = b.konst(Width::new(1), 0x0);
            let v71 = b.cmp(CmpOp::Eq, v69, v70);
            let v72 = b.and(v68, v71);
            let v73 = b.extract(v23, 39, Width::new(1));
            let v74 = b.konst(Width::new(1), 0x1);
            let v75 = b.cmp(CmpOp::Eq, v73, v74);
            let v77 = b.konst(Width::new(64), 0xffffffff80000000);
            let v78 = b.konst(Width::new(64), 0x7fffffff);
            let v79 = b.select(v75, v77, v78);
            let v81 = b.select(v72, v79, v23);
            let v82 = b.extract(v65, 7, Width::new(9));
            let v83 = b.extract(v65, 6, Width::new(1));
            let v85 = b.konst(Width::new(1), 0x1);
            let v86 = b.konst(Width::new(1), 0x0);
            let v87 = b.select(v72, v85, v86);
            let v88 = b.bin(BinOp::Or, v83, v87);
            let v89 = b.extract(v65, 0, Width::new(6));
            let v90 = b.concat(v88, v89);
            let v91 = b.concat(v82, v90);
            b.set(FLAGS, v91);
            b.set(alu::ACC[s6 as usize], v81);
        }
        19 => {
            let v2 = b.get(R6);
            let v3 = b.zext(v2, Width::new(64));
            let s4: u128 = (w >> 8) & 0x3;
            let v5 = b.get(alu::ACC[s4 as usize]);
            let v6 = b.get(FLAGS);
            let v7 = b.extract(v5, 0, Width::new(40));
            let v8 = b.konst(Width::new(1), 0x0);
            let v9 = b.concat(v8, v7);
            let v10 = b.extract(v3, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.bin(BinOp::Sub, v9, v12);
            let v14 = b.bin(BinOp::Xor, v9, v12);
            let v15 = b.bin(BinOp::Xor, v9, v13);
            let v16 = b.bin(BinOp::And, v14, v15);
            let v17 = b.extract(v6, 7, Width::new(1));
            let v18 = b.extract(v16, 39, Width::new(1));
            let v19 = b.bin(BinOp::Or, v17, v18);
            let v20 = b.extract(v13, 0, Width::new(40));
            let v21 = b.sext(v20, Width::new(64));
            let v22 = b.extract(v6, 8, Width::new(8));
            let v23 = b.extract(v6, 5, Width::new(2));
            let v24 = b.extract(v16, 39, Width::new(1));
            let v25 = b.extract(v13, 40, Width::new(1));
            let v26 = b.extract(v6, 0, Width::new(3));
            let v27 = b.concat(v25, v26);
            let v28 = b.concat(v24, v27);
            let v29 = b.concat(v23, v28);
            let v30 = b.concat(v19, v29);
            let v31 = b.concat(v22, v30);
            let v32 = b.get(M0);
            let v33 = b.konst(Width::new(64), 0x0);
            let v34 = b.cmp(CmpOp::Eq, v21, v33);
            let v35 = b.extract(v21, 0, Width::new(32));
            let v36 = b.sext(v35, Width::new(64));
            let v37 = b.cmp(CmpOp::Ne, v21, v36);
            let v38 = b.not(v37);
            let v39 = b.extract(v21, 31, Width::new(1));
            let v40 = b.extract(v21, 30, Width::new(1));
            let v41 = b.cmp(CmpOp::Ne, v39, v40);
            let v42 = b.and(v38, v41);
            let v43 = b.or(v34, v42);
            let v44 = b.extract(v31, 6, Width::new(10));
            let v46 = b.konst(Width::new(1), 0x1);
            let v47 = b.konst(Width::new(1), 0x0);
            let v48 = b.select(v37, v46, v47);
            let v49 = b.extract(v31, 3, Width::new(2));
            let v51 = b.konst(Width::new(1), 0x1);
            let v52 = b.konst(Width::new(1), 0x0);
            let v53 = b.select(v43, v51, v52);
            let v54 = b.extract(v21, 39, Width::new(1));
            let v56 = b.konst(Width::new(1), 0x1);
            let v57 = b.konst(Width::new(1), 0x0);
            let v58 = b.select(v34, v56, v57);
            let v59 = b.concat(v54, v58);
            let v60 = b.concat(v53, v59);
            let v61 = b.concat(v49, v60);
            let v62 = b.concat(v48, v61);
            let v63 = b.concat(v44, v62);
            let v64 = b.extract(v63, 5, Width::new(1));
            let v65 = b.konst(Width::new(1), 0x1);
            let v66 = b.cmp(CmpOp::Eq, v64, v65);
            let v67 = b.extract(v32, 1, Width::new(1));
            let v68 = b.konst(Width::new(1), 0x0);
            let v69 = b.cmp(CmpOp::Eq, v67, v68);
            let v70 = b.and(v66, v69);
            let v71 = b.extract(v21, 39, Width::new(1));
            let v72 = b.konst(Width::new(1), 0x1);
            let v73 = b.cmp(CmpOp::Eq, v71, v72);
            let v75 = b.konst(Width::new(64), 0xffffffff80000000);
            let v76 = b.konst(Width::new(64), 0x7fffffff);
            let v77 = b.select(v73, v75, v76);
            let v79 = b.select(v70, v77, v21);
            let v80 = b.extract(v63, 7, Width::new(9));
            let v81 = b.extract(v63, 6, Width::new(1));
            let v83 = b.konst(Width::new(1), 0x1);
            let v84 = b.konst(Width::new(1), 0x0);
            let v85 = b.select(v70, v83, v84);
            let v86 = b.bin(BinOp::Or, v81, v85);
            let v87 = b.extract(v63, 0, Width::new(6));
            let v88 = b.concat(v86, v87);
            let v89 = b.concat(v80, v88);
            b.set(FLAGS, v89);
            b.set(alu::ACC[s4 as usize], v79);
        }
        20 => {
            let v1 = b.get(R6);
            let v2 = b.zext(v1, Width::new(64));
            let v3 = b.extract(v2, 0, Width::new(16));
            let v4 = b.get(M0);
            let v5 = b.extract(v4, 5, Width::new(1));
            let v6 = b.konst(Width::new(1), 0x1);
            let v7 = b.cmp(CmpOp::Eq, v5, v6);
            let v8 = b.extract(v3, 8, Width::new(8));
            let v9 = b.konst(Width::new(8), 0x0);
            let v10 = b.concat(v9, v8);
            let v12 = b.get(M0);
            let v13 = b.extract(v12, 6, Width::new(1));
            let v14 = b.konst(Width::new(1), 0x1);
            let v15 = b.cmp(CmpOp::Eq, v13, v14);
            let v17 = b.extract(v3, 0, Width::new(8));
            let v18 = b.konst(Width::new(8), 0x0);
            let v19 = b.concat(v18, v17);
            let v22 = b.select(v15, v19, v3);
            let v23 = b.select(v7, v10, v22);
            let v24 = b.sext(v3, Width::new(32));
            let v25 = b.sext(v23, Width::new(32));
            let v26 = b.bin(BinOp::Mul, v24, v25);
            b.set(X0, v3);
            b.set(Y0, v3);
            b.set(P0, v26);
            let v27 = b.extract(v26, 31, Width::new(1));
            let v28 = b.konst(Width::new(15), 0x0);
            let v29 = b.concat(v28, v27);
            b.set(PE0, v29);
        }
        21 => {
            let s1: u128 = (w >> 8) & 0x1;
            let v3 = b.get(R6);
            let v4 = b.zext(v3, Width::new(64));
            let s5: u128 = (0x1u128 << 1) | s1;
            let v6 = b.get([P0, P1][0x0u128 as usize]);
            let v7 = b.get([PE0, PE1][0x0u128 as usize]);
            let v8 = b.get([PS0, PS1][0x0u128 as usize]);
            let v9 = b.extract(v7, 0, Width::new(1));
            let v10 = b.concat(v9, v6);
            let v11 = b.extract(v8, 1, Width::new(1));
            let v12 = b.konst(Width::new(1), 0x1);
            let v13 = b.cmp(CmpOp::Eq, v11, v12);
            let v14 = b.extract(v8, 0, Width::new(1));
            let v15 = b.konst(Width::new(1), 0x1);
            let v16 = b.cmp(CmpOp::Eq, v14, v15);
            let v18 = b.konst(Width::new(2), 0x0);
            let v19 = b.concat(v10, v18);
            let v20 = b.sext(v19, Width::new(64));
            let v23 = b.konst(Width::new(1), 0x0);
            let v24 = b.concat(v10, v23);
            let v25 = b.sext(v24, Width::new(64));
            let v26 = b.select(v16, v20, v25);
            let v28 = b.extract(v8, 0, Width::new(1));
            let v29 = b.konst(Width::new(1), 0x1);
            let v30 = b.cmp(CmpOp::Eq, v28, v29);
            let v32 = b.extract(v10, 1, Width::new(32));
            let v33 = b.sext(v32, Width::new(64));
            let v36 = b.sext(v10, Width::new(64));
            let v37 = b.select(v30, v33, v36);
            let v38 = b.select(v13, v26, v37);
            let v39 = b.get(alu::ACC[s5 as usize]);
            let v40 = b.get(FLAGS);
            let v41 = b.extract(v39, 0, Width::new(40));
            let v42 = b.konst(Width::new(1), 0x0);
            let v43 = b.concat(v42, v41);
            let v44 = b.extract(v38, 0, Width::new(40));
            let v45 = b.konst(Width::new(1), 0x0);
            let v46 = b.concat(v45, v44);
            let v47 = b.bin(BinOp::Add, v43, v46);
            let v48 = b.bin(BinOp::Xor, v43, v46);
            let v49 = b.not(v48);
            let v50 = b.bin(BinOp::Xor, v43, v47);
            let v51 = b.bin(BinOp::And, v49, v50);
            let v52 = b.extract(v40, 7, Width::new(1));
            let v53 = b.extract(v51, 39, Width::new(1));
            let v54 = b.bin(BinOp::Or, v52, v53);
            let v55 = b.extract(v47, 0, Width::new(40));
            let v56 = b.sext(v55, Width::new(64));
            let v57 = b.extract(v40, 8, Width::new(8));
            let v58 = b.extract(v40, 5, Width::new(2));
            let v59 = b.extract(v51, 39, Width::new(1));
            let v60 = b.extract(v47, 40, Width::new(1));
            let v61 = b.extract(v40, 0, Width::new(3));
            let v62 = b.concat(v60, v61);
            let v63 = b.concat(v59, v62);
            let v64 = b.concat(v58, v63);
            let v65 = b.concat(v54, v64);
            let v66 = b.concat(v57, v65);
            let v67 = b.get(M0);
            let v68 = b.konst(Width::new(64), 0x0);
            let v69 = b.cmp(CmpOp::Eq, v56, v68);
            let v70 = b.extract(v56, 0, Width::new(32));
            let v71 = b.sext(v70, Width::new(64));
            let v72 = b.cmp(CmpOp::Ne, v56, v71);
            let v73 = b.not(v72);
            let v74 = b.extract(v56, 31, Width::new(1));
            let v75 = b.extract(v56, 30, Width::new(1));
            let v76 = b.cmp(CmpOp::Ne, v74, v75);
            let v77 = b.and(v73, v76);
            let v78 = b.or(v69, v77);
            let v79 = b.extract(v66, 6, Width::new(10));
            let v81 = b.konst(Width::new(1), 0x1);
            let v82 = b.konst(Width::new(1), 0x0);
            let v83 = b.select(v72, v81, v82);
            let v84 = b.extract(v66, 3, Width::new(2));
            let v86 = b.konst(Width::new(1), 0x1);
            let v87 = b.konst(Width::new(1), 0x0);
            let v88 = b.select(v78, v86, v87);
            let v89 = b.extract(v56, 39, Width::new(1));
            let v91 = b.konst(Width::new(1), 0x1);
            let v92 = b.konst(Width::new(1), 0x0);
            let v93 = b.select(v69, v91, v92);
            let v94 = b.concat(v89, v93);
            let v95 = b.concat(v88, v94);
            let v96 = b.concat(v84, v95);
            let v97 = b.concat(v83, v96);
            let v98 = b.concat(v79, v97);
            let v99 = b.extract(v98, 5, Width::new(1));
            let v100 = b.konst(Width::new(1), 0x1);
            let v101 = b.cmp(CmpOp::Eq, v99, v100);
            let v102 = b.extract(v67, 1, Width::new(1));
            let v103 = b.konst(Width::new(1), 0x0);
            let v104 = b.cmp(CmpOp::Eq, v102, v103);
            let v105 = b.and(v101, v104);
            let v106 = b.extract(v56, 39, Width::new(1));
            let v107 = b.konst(Width::new(1), 0x1);
            let v108 = b.cmp(CmpOp::Eq, v106, v107);
            let v110 = b.konst(Width::new(64), 0xffffffff80000000);
            let v111 = b.konst(Width::new(64), 0x7fffffff);
            let v112 = b.select(v108, v110, v111);
            let v114 = b.select(v105, v112, v56);
            let v115 = b.extract(v98, 7, Width::new(9));
            let v116 = b.extract(v98, 6, Width::new(1));
            let v118 = b.konst(Width::new(1), 0x1);
            let v119 = b.konst(Width::new(1), 0x0);
            let v120 = b.select(v105, v118, v119);
            let v121 = b.bin(BinOp::Or, v116, v120);
            let v122 = b.extract(v98, 0, Width::new(6));
            let v123 = b.concat(v121, v122);
            let v124 = b.concat(v115, v123);
            b.set(FLAGS, v124);
            b.set(alu::ACC[s5 as usize], v114);
            let v125 = b.extract(v4, 0, Width::new(16));
            let v126 = b.get(M0);
            let v127 = b.extract(v126, 5, Width::new(1));
            let v128 = b.konst(Width::new(1), 0x1);
            let v129 = b.cmp(CmpOp::Eq, v127, v128);
            let v130 = b.extract(v125, 8, Width::new(8));
            let v131 = b.konst(Width::new(8), 0x0);
            let v132 = b.concat(v131, v130);
            let v134 = b.get(M0);
            let v135 = b.extract(v134, 6, Width::new(1));
            let v136 = b.konst(Width::new(1), 0x1);
            let v137 = b.cmp(CmpOp::Eq, v135, v136);
            let v139 = b.extract(v125, 0, Width::new(8));
            let v140 = b.konst(Width::new(8), 0x0);
            let v141 = b.concat(v140, v139);
            let v144 = b.select(v137, v141, v125);
            let v145 = b.select(v129, v132, v144);
            let v146 = b.sext(v125, Width::new(32));
            let v147 = b.sext(v145, Width::new(32));
            let v148 = b.bin(BinOp::Mul, v146, v147);
            b.set(X0, v125);
            b.set(Y0, v125);
            b.set(P0, v148);
            let v149 = b.extract(v148, 31, Width::new(1));
            let v150 = b.konst(Width::new(15), 0x0);
            let v151 = b.concat(v150, v149);
            b.set(PE0, v151);
        }
        22 => {
            let s1: u128 = (w >> 3) & 0x1;
            let v2 = b.get(R6);
            let v3 = b.zext(v2, Width::new(64));
            let s4: u128 = (0x1u128 << 1) | s1;
            let v5 = b.get(alu::ACC[s4 as usize]);
            let v6 = b.get(FLAGS);
            let v7 = b.extract(v5, 0, Width::new(40));
            let v8 = b.konst(Width::new(1), 0x0);
            let v9 = b.concat(v8, v7);
            let v10 = b.extract(v3, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.bin(BinOp::Sub, v9, v12);
            let v14 = b.bin(BinOp::Xor, v9, v12);
            let v15 = b.bin(BinOp::Xor, v9, v13);
            let v16 = b.bin(BinOp::And, v14, v15);
            let v17 = b.extract(v6, 7, Width::new(1));
            let v18 = b.extract(v16, 39, Width::new(1));
            let v19 = b.bin(BinOp::Or, v17, v18);
            let v20 = b.extract(v13, 0, Width::new(40));
            let v21 = b.sext(v20, Width::new(64));
            let v22 = b.extract(v6, 8, Width::new(8));
            let v23 = b.extract(v6, 5, Width::new(2));
            let v24 = b.extract(v16, 39, Width::new(1));
            let v25 = b.extract(v13, 40, Width::new(1));
            let v26 = b.extract(v6, 0, Width::new(3));
            let v27 = b.concat(v25, v26);
            let v28 = b.concat(v24, v27);
            let v29 = b.concat(v23, v28);
            let v30 = b.concat(v19, v29);
            let v31 = b.concat(v22, v30);
            let v32 = b.konst(Width::new(64), 0x0);
            let v33 = b.cmp(CmpOp::Eq, v21, v32);
            let v34 = b.extract(v21, 0, Width::new(32));
            let v35 = b.sext(v34, Width::new(64));
            let v36 = b.cmp(CmpOp::Ne, v21, v35);
            let v37 = b.not(v36);
            let v38 = b.extract(v21, 31, Width::new(1));
            let v39 = b.extract(v21, 30, Width::new(1));
            let v40 = b.cmp(CmpOp::Ne, v38, v39);
            let v41 = b.and(v37, v40);
            let v42 = b.or(v33, v41);
            let v43 = b.extract(v31, 6, Width::new(10));
            let v45 = b.konst(Width::new(1), 0x1);
            let v46 = b.konst(Width::new(1), 0x0);
            let v47 = b.select(v36, v45, v46);
            let v48 = b.extract(v31, 3, Width::new(2));
            let v50 = b.konst(Width::new(1), 0x1);
            let v51 = b.konst(Width::new(1), 0x0);
            let v52 = b.select(v42, v50, v51);
            let v53 = b.extract(v21, 39, Width::new(1));
            let v55 = b.konst(Width::new(1), 0x1);
            let v56 = b.konst(Width::new(1), 0x0);
            let v57 = b.select(v33, v55, v56);
            let v58 = b.concat(v53, v57);
            let v59 = b.concat(v52, v58);
            let v60 = b.concat(v48, v59);
            let v61 = b.concat(v47, v60);
            let v62 = b.concat(v43, v61);
            b.set(FLAGS, v62);
        }
        26 if w & 0xfe00 == 0xc000 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            let s3: u128 = (0x1u128 << 1) | s1;
            let v4 = b.get(alu::ACC[s3 as usize]);
            let v5 = b.konst(Width::new(64), s2);
            let v6 = b.bin(BinOp::Or, v4, v5);
            let v7 = b.get(FLAGS);
            let v8 = b.konst(Width::new(64), 0x0);
            let v9 = b.cmp(CmpOp::Eq, v6, v8);
            let v10 = b.extract(v6, 0, Width::new(32));
            let v11 = b.sext(v10, Width::new(64));
            let v12 = b.cmp(CmpOp::Ne, v6, v11);
            let v13 = b.not(v12);
            let v14 = b.extract(v6, 31, Width::new(1));
            let v15 = b.extract(v6, 30, Width::new(1));
            let v16 = b.cmp(CmpOp::Ne, v14, v15);
            let v17 = b.and(v13, v16);
            let v18 = b.or(v9, v17);
            let v19 = b.extract(v7, 6, Width::new(10));
            let v21 = b.konst(Width::new(1), 0x1);
            let v22 = b.konst(Width::new(1), 0x0);
            let v23 = b.select(v12, v21, v22);
            let v24 = b.extract(v7, 3, Width::new(2));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.konst(Width::new(1), 0x0);
            let v28 = b.select(v18, v26, v27);
            let v29 = b.extract(v6, 39, Width::new(1));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.konst(Width::new(1), 0x0);
            let v33 = b.select(v9, v31, v32);
            let v34 = b.concat(v29, v33);
            let v35 = b.concat(v28, v34);
            let v36 = b.concat(v24, v35);
            let v37 = b.concat(v23, v36);
            let v38 = b.concat(v19, v37);
            b.set(FLAGS, v38);
            b.set(alu::ACC[s3 as usize], v6);
        }
        26 if w & 0xfe00 == 0xc200 => {
            let s2: u128 = w & 0xff;
            let s3: u128 = (w >> 8) & 0x3;
            let v4 = b.get(alu::ACC[s3 as usize]);
            let v5 = b.konst(Width::new(64), s2);
            let v6 = b.bin(BinOp::And, v4, v5);
            let v7 = b.get(FLAGS);
            let v8 = b.konst(Width::new(64), 0x0);
            let v9 = b.cmp(CmpOp::Eq, v6, v8);
            let v10 = b.extract(v6, 0, Width::new(32));
            let v11 = b.sext(v10, Width::new(64));
            let v12 = b.cmp(CmpOp::Ne, v6, v11);
            let v13 = b.not(v12);
            let v14 = b.extract(v6, 31, Width::new(1));
            let v15 = b.extract(v6, 30, Width::new(1));
            let v16 = b.cmp(CmpOp::Ne, v14, v15);
            let v17 = b.and(v13, v16);
            let v18 = b.or(v9, v17);
            let v19 = b.extract(v7, 6, Width::new(10));
            let v21 = b.konst(Width::new(1), 0x1);
            let v22 = b.konst(Width::new(1), 0x0);
            let v23 = b.select(v12, v21, v22);
            let v24 = b.extract(v7, 3, Width::new(2));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.konst(Width::new(1), 0x0);
            let v28 = b.select(v18, v26, v27);
            let v29 = b.extract(v6, 39, Width::new(1));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.konst(Width::new(1), 0x0);
            let v33 = b.select(v9, v31, v32);
            let v34 = b.concat(v29, v33);
            let v35 = b.concat(v28, v34);
            let v36 = b.concat(v24, v35);
            let v37 = b.concat(v23, v36);
            let v38 = b.concat(v19, v37);
            b.set(FLAGS, v38);
            let v39 = b.get(alu::ACC[s3 as usize]);
            let v40 = b.konst(Width::new(64), 0xff00);
            let v41 = b.bin(BinOp::And, v39, v40);
            let v42 = b.bin(BinOp::Or, v6, v41);
            b.set(alu::ACC[s3 as usize], v42);
        }
        26 if w & 0xfe00 == 0xc400 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            let s3: u128 = (0x1u128 << 1) | s1;
            let v4 = b.get(alu::ACC[s3 as usize]);
            let v5 = b.konst(Width::new(64), s2);
            let v6 = b.bin(BinOp::Xor, v4, v5);
            let v7 = b.get(FLAGS);
            let v8 = b.konst(Width::new(64), 0x0);
            let v9 = b.cmp(CmpOp::Eq, v6, v8);
            let v10 = b.extract(v6, 0, Width::new(32));
            let v11 = b.sext(v10, Width::new(64));
            let v12 = b.cmp(CmpOp::Ne, v6, v11);
            let v13 = b.not(v12);
            let v14 = b.extract(v6, 31, Width::new(1));
            let v15 = b.extract(v6, 30, Width::new(1));
            let v16 = b.cmp(CmpOp::Ne, v14, v15);
            let v17 = b.and(v13, v16);
            let v18 = b.or(v9, v17);
            let v19 = b.extract(v7, 6, Width::new(10));
            let v21 = b.konst(Width::new(1), 0x1);
            let v22 = b.konst(Width::new(1), 0x0);
            let v23 = b.select(v12, v21, v22);
            let v24 = b.extract(v7, 3, Width::new(2));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.konst(Width::new(1), 0x0);
            let v28 = b.select(v18, v26, v27);
            let v29 = b.extract(v6, 39, Width::new(1));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.konst(Width::new(1), 0x0);
            let v33 = b.select(v9, v31, v32);
            let v34 = b.concat(v29, v33);
            let v35 = b.concat(v28, v34);
            let v36 = b.concat(v24, v35);
            let v37 = b.concat(v23, v36);
            let v38 = b.concat(v19, v37);
            b.set(FLAGS, v38);
            b.set(alu::ACC[s3 as usize], v6);
        }
        26 if w & 0xfe00 == 0xc600 => {
            let s3: u128 = (w >> 8) & 0x3;
            let v4 = b.get(alu::ACC[s3 as usize]);
            let v5 = b.get(FLAGS);
            let v6 = b.extract(v4, 0, Width::new(40));
            let v7 = b.konst(Width::new(1), 0x0);
            let v8 = b.concat(v7, v6);
            let s9: u128 = w & 0xff;
            let s10: u128 = s9;
            let v11 = b.konst(Width::new(41), s10);
            let v12 = b.bin(BinOp::Add, v8, v11);
            let v13 = b.konst(Width::new(41), s10);
            let v14 = b.bin(BinOp::Xor, v8, v13);
            let v15 = b.not(v14);
            let v16 = b.bin(BinOp::Xor, v8, v12);
            let v17 = b.bin(BinOp::And, v15, v16);
            let v18 = b.extract(v5, 7, Width::new(1));
            let v19 = b.extract(v17, 39, Width::new(1));
            let v20 = b.bin(BinOp::Or, v18, v19);
            let v21 = b.extract(v12, 0, Width::new(40));
            let v22 = b.sext(v21, Width::new(64));
            let v23 = b.extract(v5, 8, Width::new(8));
            let v24 = b.extract(v5, 5, Width::new(2));
            let v25 = b.extract(v17, 39, Width::new(1));
            let v26 = b.extract(v12, 40, Width::new(1));
            let v27 = b.extract(v5, 0, Width::new(3));
            let v28 = b.concat(v26, v27);
            let v29 = b.concat(v25, v28);
            let v30 = b.concat(v24, v29);
            let v31 = b.concat(v20, v30);
            let v32 = b.concat(v23, v31);
            let v33 = b.get(M0);
            let v34 = b.konst(Width::new(64), 0x0);
            let v35 = b.cmp(CmpOp::Eq, v22, v34);
            let v36 = b.extract(v22, 0, Width::new(32));
            let v37 = b.sext(v36, Width::new(64));
            let v38 = b.cmp(CmpOp::Ne, v22, v37);
            let v39 = b.not(v38);
            let v40 = b.extract(v22, 31, Width::new(1));
            let v41 = b.extract(v22, 30, Width::new(1));
            let v42 = b.cmp(CmpOp::Ne, v40, v41);
            let v43 = b.and(v39, v42);
            let v44 = b.or(v35, v43);
            let v45 = b.extract(v32, 6, Width::new(10));
            let v47 = b.konst(Width::new(1), 0x1);
            let v48 = b.konst(Width::new(1), 0x0);
            let v49 = b.select(v38, v47, v48);
            let v50 = b.extract(v32, 3, Width::new(2));
            let v52 = b.konst(Width::new(1), 0x1);
            let v53 = b.konst(Width::new(1), 0x0);
            let v54 = b.select(v44, v52, v53);
            let v55 = b.extract(v22, 39, Width::new(1));
            let v57 = b.konst(Width::new(1), 0x1);
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.select(v35, v57, v58);
            let v60 = b.concat(v55, v59);
            let v61 = b.concat(v54, v60);
            let v62 = b.concat(v50, v61);
            let v63 = b.concat(v49, v62);
            let v64 = b.concat(v45, v63);
            let v65 = b.extract(v64, 5, Width::new(1));
            let v66 = b.konst(Width::new(1), 0x1);
            let v67 = b.cmp(CmpOp::Eq, v65, v66);
            let v68 = b.extract(v33, 1, Width::new(1));
            let v69 = b.konst(Width::new(1), 0x0);
            let v70 = b.cmp(CmpOp::Eq, v68, v69);
            let v71 = b.and(v67, v70);
            let v72 = b.extract(v22, 39, Width::new(1));
            let v73 = b.konst(Width::new(1), 0x1);
            let v74 = b.cmp(CmpOp::Eq, v72, v73);
            let v76 = b.konst(Width::new(64), 0xffffffff80000000);
            let v77 = b.konst(Width::new(64), 0x7fffffff);
            let v78 = b.select(v74, v76, v77);
            let v80 = b.select(v71, v78, v22);
            let v81 = b.extract(v64, 7, Width::new(9));
            let v82 = b.extract(v64, 6, Width::new(1));
            let v84 = b.konst(Width::new(1), 0x1);
            let v85 = b.konst(Width::new(1), 0x0);
            let v86 = b.select(v71, v84, v85);
            let v87 = b.bin(BinOp::Or, v82, v86);
            let v88 = b.extract(v64, 0, Width::new(6));
            let v89 = b.concat(v87, v88);
            let v90 = b.concat(v81, v89);
            b.set(FLAGS, v90);
            b.set(alu::ACC[s3 as usize], v80);
        }
        26 if w & 0xfe00 == 0xcc00 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s3: u128 = (0x1u128 << 1) | s1;
            let v4 = b.get(alu::ACC[s3 as usize]);
            let v5 = b.get(FLAGS);
            let v6 = b.extract(v4, 0, Width::new(40));
            let v7 = b.konst(Width::new(1), 0x0);
            let v8 = b.concat(v7, v6);
            let s9: u128 = w & 0xff;
            let s10: u128 = s9;
            let v11 = b.konst(Width::new(41), s10);
            let v12 = b.bin(BinOp::Sub, v8, v11);
            let v13 = b.konst(Width::new(41), s10);
            let v14 = b.bin(BinOp::Xor, v8, v13);
            let v15 = b.bin(BinOp::Xor, v8, v12);
            let v16 = b.bin(BinOp::And, v14, v15);
            let v17 = b.extract(v5, 7, Width::new(1));
            let v18 = b.extract(v16, 39, Width::new(1));
            let v19 = b.bin(BinOp::Or, v17, v18);
            let v20 = b.extract(v12, 0, Width::new(40));
            let v21 = b.sext(v20, Width::new(64));
            let v22 = b.extract(v5, 8, Width::new(8));
            let v23 = b.extract(v5, 5, Width::new(2));
            let v24 = b.extract(v16, 39, Width::new(1));
            let v25 = b.extract(v12, 40, Width::new(1));
            let v26 = b.extract(v5, 0, Width::new(3));
            let v27 = b.concat(v25, v26);
            let v28 = b.concat(v24, v27);
            let v29 = b.concat(v23, v28);
            let v30 = b.concat(v19, v29);
            let v31 = b.concat(v22, v30);
            let v32 = b.konst(Width::new(64), 0x0);
            let v33 = b.cmp(CmpOp::Eq, v21, v32);
            let v34 = b.extract(v21, 0, Width::new(32));
            let v35 = b.sext(v34, Width::new(64));
            let v36 = b.cmp(CmpOp::Ne, v21, v35);
            let v37 = b.not(v36);
            let v38 = b.extract(v21, 31, Width::new(1));
            let v39 = b.extract(v21, 30, Width::new(1));
            let v40 = b.cmp(CmpOp::Ne, v38, v39);
            let v41 = b.and(v37, v40);
            let v42 = b.or(v33, v41);
            let v43 = b.extract(v31, 6, Width::new(10));
            let v45 = b.konst(Width::new(1), 0x1);
            let v46 = b.konst(Width::new(1), 0x0);
            let v47 = b.select(v36, v45, v46);
            let v48 = b.extract(v31, 3, Width::new(2));
            let v50 = b.konst(Width::new(1), 0x1);
            let v51 = b.konst(Width::new(1), 0x0);
            let v52 = b.select(v42, v50, v51);
            let v53 = b.extract(v21, 39, Width::new(1));
            let v55 = b.konst(Width::new(1), 0x1);
            let v56 = b.konst(Width::new(1), 0x0);
            let v57 = b.select(v33, v55, v56);
            let v58 = b.concat(v53, v57);
            let v59 = b.concat(v52, v58);
            let v60 = b.concat(v48, v59);
            let v61 = b.concat(v47, v60);
            let v62 = b.concat(v43, v61);
            b.set(FLAGS, v62);
        }
        26 if w & 0xfe00 == 0xce00 => {
            let s3: u128 = (w >> 8) & 0x3;
            let v4 = b.get(alu::ACC[s3 as usize]);
            let v5 = b.get(FLAGS);
            let v6 = b.extract(v4, 0, Width::new(40));
            let v7 = b.konst(Width::new(1), 0x0);
            let v8 = b.concat(v7, v6);
            let s9: u128 = w & 0xff;
            let s10: u128 = s9;
            let v11 = b.konst(Width::new(41), s10);
            let v12 = b.bin(BinOp::Sub, v8, v11);
            let v13 = b.konst(Width::new(41), s10);
            let v14 = b.bin(BinOp::Xor, v8, v13);
            let v15 = b.bin(BinOp::Xor, v8, v12);
            let v16 = b.bin(BinOp::And, v14, v15);
            let v17 = b.extract(v5, 7, Width::new(1));
            let v18 = b.extract(v16, 39, Width::new(1));
            let v19 = b.bin(BinOp::Or, v17, v18);
            let v20 = b.extract(v12, 0, Width::new(40));
            let v21 = b.sext(v20, Width::new(64));
            let v22 = b.extract(v5, 8, Width::new(8));
            let v23 = b.extract(v5, 5, Width::new(2));
            let v24 = b.extract(v16, 39, Width::new(1));
            let v25 = b.extract(v12, 40, Width::new(1));
            let v26 = b.extract(v5, 0, Width::new(3));
            let v27 = b.concat(v25, v26);
            let v28 = b.concat(v24, v27);
            let v29 = b.concat(v23, v28);
            let v30 = b.concat(v19, v29);
            let v31 = b.concat(v22, v30);
            let v32 = b.get(M0);
            let v33 = b.konst(Width::new(64), 0x0);
            let v34 = b.cmp(CmpOp::Eq, v21, v33);
            let v35 = b.extract(v21, 0, Width::new(32));
            let v36 = b.sext(v35, Width::new(64));
            let v37 = b.cmp(CmpOp::Ne, v21, v36);
            let v38 = b.not(v37);
            let v39 = b.extract(v21, 31, Width::new(1));
            let v40 = b.extract(v21, 30, Width::new(1));
            let v41 = b.cmp(CmpOp::Ne, v39, v40);
            let v42 = b.and(v38, v41);
            let v43 = b.or(v34, v42);
            let v44 = b.extract(v31, 6, Width::new(10));
            let v46 = b.konst(Width::new(1), 0x1);
            let v47 = b.konst(Width::new(1), 0x0);
            let v48 = b.select(v37, v46, v47);
            let v49 = b.extract(v31, 3, Width::new(2));
            let v51 = b.konst(Width::new(1), 0x1);
            let v52 = b.konst(Width::new(1), 0x0);
            let v53 = b.select(v43, v51, v52);
            let v54 = b.extract(v21, 39, Width::new(1));
            let v56 = b.konst(Width::new(1), 0x1);
            let v57 = b.konst(Width::new(1), 0x0);
            let v58 = b.select(v34, v56, v57);
            let v59 = b.concat(v54, v58);
            let v60 = b.concat(v53, v59);
            let v61 = b.concat(v49, v60);
            let v62 = b.concat(v48, v61);
            let v63 = b.concat(v44, v62);
            let v64 = b.extract(v63, 5, Width::new(1));
            let v65 = b.konst(Width::new(1), 0x1);
            let v66 = b.cmp(CmpOp::Eq, v64, v65);
            let v67 = b.extract(v32, 1, Width::new(1));
            let v68 = b.konst(Width::new(1), 0x0);
            let v69 = b.cmp(CmpOp::Eq, v67, v68);
            let v70 = b.and(v66, v69);
            let v71 = b.extract(v21, 39, Width::new(1));
            let v72 = b.konst(Width::new(1), 0x1);
            let v73 = b.cmp(CmpOp::Eq, v71, v72);
            let v75 = b.konst(Width::new(64), 0xffffffff80000000);
            let v76 = b.konst(Width::new(64), 0x7fffffff);
            let v77 = b.select(v73, v75, v76);
            let v79 = b.select(v70, v77, v21);
            let v80 = b.extract(v63, 7, Width::new(9));
            let v81 = b.extract(v63, 6, Width::new(1));
            let v83 = b.konst(Width::new(1), 0x1);
            let v84 = b.konst(Width::new(1), 0x0);
            let v85 = b.select(v70, v83, v84);
            let v86 = b.bin(BinOp::Or, v81, v85);
            let v87 = b.extract(v63, 0, Width::new(6));
            let v88 = b.concat(v86, v87);
            let v89 = b.concat(v80, v88);
            b.set(FLAGS, v89);
            b.set(alu::ACC[s3 as usize], v79);
        }
        27 if w & 0xfe80 == 0x4000 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            let v4 = b.get(R7);
            let v5 = b.konst(Width::new(16), s3);
            let v6 = b.bin(BinOp::Add, v4, v5);
            let v7 = data_read(b, v6);
            let v8 = b.zext(v7, Width::new(64));
            let s9: u128 = (0x1u128 << 1) | s1;
            let v10 = b.get(alu::ACC[s9 as usize]);
            let v11 = b.bin(BinOp::Or, v10, v8);
            let v12 = b.get(FLAGS);
            let v13 = b.konst(Width::new(64), 0x0);
            let v14 = b.cmp(CmpOp::Eq, v11, v13);
            let v15 = b.extract(v11, 0, Width::new(32));
            let v16 = b.sext(v15, Width::new(64));
            let v17 = b.cmp(CmpOp::Ne, v11, v16);
            let v18 = b.not(v17);
            let v19 = b.extract(v11, 31, Width::new(1));
            let v20 = b.extract(v11, 30, Width::new(1));
            let v21 = b.cmp(CmpOp::Ne, v19, v20);
            let v22 = b.and(v18, v21);
            let v23 = b.or(v14, v22);
            let v24 = b.extract(v12, 6, Width::new(10));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.konst(Width::new(1), 0x0);
            let v28 = b.select(v17, v26, v27);
            let v29 = b.extract(v12, 3, Width::new(2));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.konst(Width::new(1), 0x0);
            let v33 = b.select(v23, v31, v32);
            let v34 = b.extract(v11, 39, Width::new(1));
            let v36 = b.konst(Width::new(1), 0x1);
            let v37 = b.konst(Width::new(1), 0x0);
            let v38 = b.select(v14, v36, v37);
            let v39 = b.concat(v34, v38);
            let v40 = b.concat(v33, v39);
            let v41 = b.concat(v29, v40);
            let v42 = b.concat(v28, v41);
            let v43 = b.concat(v24, v42);
            b.set(FLAGS, v43);
            b.set(alu::ACC[s9 as usize], v11);
        }
        27 if w & 0xfe80 == 0x4200 => {
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            let v4 = b.get(R7);
            let v5 = b.konst(Width::new(16), s3);
            let v6 = b.bin(BinOp::Add, v4, v5);
            let v7 = data_read(b, v6);
            let v8 = b.zext(v7, Width::new(64));
            let s9: u128 = (w >> 8) & 0x3;
            let v10 = b.get(alu::ACC[s9 as usize]);
            let v11 = b.bin(BinOp::And, v10, v8);
            let v12 = b.get(FLAGS);
            let v13 = b.konst(Width::new(64), 0x0);
            let v14 = b.cmp(CmpOp::Eq, v11, v13);
            let v15 = b.extract(v11, 0, Width::new(32));
            let v16 = b.sext(v15, Width::new(64));
            let v17 = b.cmp(CmpOp::Ne, v11, v16);
            let v18 = b.not(v17);
            let v19 = b.extract(v11, 31, Width::new(1));
            let v20 = b.extract(v11, 30, Width::new(1));
            let v21 = b.cmp(CmpOp::Ne, v19, v20);
            let v22 = b.and(v18, v21);
            let v23 = b.or(v14, v22);
            let v24 = b.extract(v12, 6, Width::new(10));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.konst(Width::new(1), 0x0);
            let v28 = b.select(v17, v26, v27);
            let v29 = b.extract(v12, 3, Width::new(2));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.konst(Width::new(1), 0x0);
            let v33 = b.select(v23, v31, v32);
            let v34 = b.extract(v11, 39, Width::new(1));
            let v36 = b.konst(Width::new(1), 0x1);
            let v37 = b.konst(Width::new(1), 0x0);
            let v38 = b.select(v14, v36, v37);
            let v39 = b.concat(v34, v38);
            let v40 = b.concat(v33, v39);
            let v41 = b.concat(v29, v40);
            let v42 = b.concat(v28, v41);
            let v43 = b.concat(v24, v42);
            b.set(FLAGS, v43);
            b.set(alu::ACC[s9 as usize], v11);
        }
        27 if w & 0xfe80 == 0x4400 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            let v4 = b.get(R7);
            let v5 = b.konst(Width::new(16), s3);
            let v6 = b.bin(BinOp::Add, v4, v5);
            let v7 = data_read(b, v6);
            let v8 = b.zext(v7, Width::new(64));
            let s9: u128 = (0x1u128 << 1) | s1;
            let v10 = b.get(alu::ACC[s9 as usize]);
            let v11 = b.bin(BinOp::Xor, v10, v8);
            let v12 = b.get(FLAGS);
            let v13 = b.konst(Width::new(64), 0x0);
            let v14 = b.cmp(CmpOp::Eq, v11, v13);
            let v15 = b.extract(v11, 0, Width::new(32));
            let v16 = b.sext(v15, Width::new(64));
            let v17 = b.cmp(CmpOp::Ne, v11, v16);
            let v18 = b.not(v17);
            let v19 = b.extract(v11, 31, Width::new(1));
            let v20 = b.extract(v11, 30, Width::new(1));
            let v21 = b.cmp(CmpOp::Ne, v19, v20);
            let v22 = b.and(v18, v21);
            let v23 = b.or(v14, v22);
            let v24 = b.extract(v12, 6, Width::new(10));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.konst(Width::new(1), 0x0);
            let v28 = b.select(v17, v26, v27);
            let v29 = b.extract(v12, 3, Width::new(2));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.konst(Width::new(1), 0x0);
            let v33 = b.select(v23, v31, v32);
            let v34 = b.extract(v11, 39, Width::new(1));
            let v36 = b.konst(Width::new(1), 0x1);
            let v37 = b.konst(Width::new(1), 0x0);
            let v38 = b.select(v14, v36, v37);
            let v39 = b.concat(v34, v38);
            let v40 = b.concat(v33, v39);
            let v41 = b.concat(v29, v40);
            let v42 = b.concat(v28, v41);
            let v43 = b.concat(v24, v42);
            b.set(FLAGS, v43);
            b.set(alu::ACC[s9 as usize], v11);
        }
        27 if w & 0xfe80 == 0x4600 => {
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            let v4 = b.get(R7);
            let v5 = b.konst(Width::new(16), s3);
            let v6 = b.bin(BinOp::Add, v4, v5);
            let v7 = data_read(b, v6);
            let v8 = b.sext(v7, Width::new(64));
            let s9: u128 = (w >> 8) & 0x3;
            let v10 = b.get(alu::ACC[s9 as usize]);
            let v11 = b.get(FLAGS);
            let v12 = b.extract(v10, 0, Width::new(40));
            let v13 = b.konst(Width::new(1), 0x0);
            let v14 = b.concat(v13, v12);
            let v15 = b.extract(v8, 0, Width::new(40));
            let v16 = b.konst(Width::new(1), 0x0);
            let v17 = b.concat(v16, v15);
            let v18 = b.bin(BinOp::Add, v14, v17);
            let v19 = b.bin(BinOp::Xor, v14, v17);
            let v20 = b.not(v19);
            let v21 = b.bin(BinOp::Xor, v14, v18);
            let v22 = b.bin(BinOp::And, v20, v21);
            let v23 = b.extract(v11, 7, Width::new(1));
            let v24 = b.extract(v22, 39, Width::new(1));
            let v25 = b.bin(BinOp::Or, v23, v24);
            let v26 = b.extract(v18, 0, Width::new(40));
            let v27 = b.sext(v26, Width::new(64));
            let v28 = b.extract(v11, 8, Width::new(8));
            let v29 = b.extract(v11, 5, Width::new(2));
            let v30 = b.extract(v22, 39, Width::new(1));
            let v31 = b.extract(v18, 40, Width::new(1));
            let v32 = b.extract(v11, 0, Width::new(3));
            let v33 = b.concat(v31, v32);
            let v34 = b.concat(v30, v33);
            let v35 = b.concat(v29, v34);
            let v36 = b.concat(v25, v35);
            let v37 = b.concat(v28, v36);
            let v38 = b.get(M0);
            let v39 = b.konst(Width::new(64), 0x0);
            let v40 = b.cmp(CmpOp::Eq, v27, v39);
            let v41 = b.extract(v27, 0, Width::new(32));
            let v42 = b.sext(v41, Width::new(64));
            let v43 = b.cmp(CmpOp::Ne, v27, v42);
            let v44 = b.not(v43);
            let v45 = b.extract(v27, 31, Width::new(1));
            let v46 = b.extract(v27, 30, Width::new(1));
            let v47 = b.cmp(CmpOp::Ne, v45, v46);
            let v48 = b.and(v44, v47);
            let v49 = b.or(v40, v48);
            let v50 = b.extract(v37, 6, Width::new(10));
            let v52 = b.konst(Width::new(1), 0x1);
            let v53 = b.konst(Width::new(1), 0x0);
            let v54 = b.select(v43, v52, v53);
            let v55 = b.extract(v37, 3, Width::new(2));
            let v57 = b.konst(Width::new(1), 0x1);
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.select(v49, v57, v58);
            let v60 = b.extract(v27, 39, Width::new(1));
            let v62 = b.konst(Width::new(1), 0x1);
            let v63 = b.konst(Width::new(1), 0x0);
            let v64 = b.select(v40, v62, v63);
            let v65 = b.concat(v60, v64);
            let v66 = b.concat(v59, v65);
            let v67 = b.concat(v55, v66);
            let v68 = b.concat(v54, v67);
            let v69 = b.concat(v50, v68);
            let v70 = b.extract(v69, 5, Width::new(1));
            let v71 = b.konst(Width::new(1), 0x1);
            let v72 = b.cmp(CmpOp::Eq, v70, v71);
            let v73 = b.extract(v38, 1, Width::new(1));
            let v74 = b.konst(Width::new(1), 0x0);
            let v75 = b.cmp(CmpOp::Eq, v73, v74);
            let v76 = b.and(v72, v75);
            let v77 = b.extract(v27, 39, Width::new(1));
            let v78 = b.konst(Width::new(1), 0x1);
            let v79 = b.cmp(CmpOp::Eq, v77, v78);
            let v81 = b.konst(Width::new(64), 0xffffffff80000000);
            let v82 = b.konst(Width::new(64), 0x7fffffff);
            let v83 = b.select(v79, v81, v82);
            let v85 = b.select(v76, v83, v27);
            let v86 = b.extract(v69, 7, Width::new(9));
            let v87 = b.extract(v69, 6, Width::new(1));
            let v89 = b.konst(Width::new(1), 0x1);
            let v90 = b.konst(Width::new(1), 0x0);
            let v91 = b.select(v76, v89, v90);
            let v92 = b.bin(BinOp::Or, v87, v91);
            let v93 = b.extract(v69, 0, Width::new(6));
            let v94 = b.concat(v92, v93);
            let v95 = b.concat(v86, v94);
            b.set(FLAGS, v95);
            b.set(alu::ACC[s9 as usize], v85);
        }
        27 if w & 0xfe80 == 0x4c00 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            let v4 = b.get(R7);
            let v5 = b.konst(Width::new(16), s3);
            let v6 = b.bin(BinOp::Add, v4, v5);
            let v7 = data_read(b, v6);
            let v8 = b.sext(v7, Width::new(64));
            let s9: u128 = (0x1u128 << 1) | s1;
            let v10 = b.get(alu::ACC[s9 as usize]);
            let v11 = b.get(FLAGS);
            let v12 = b.extract(v10, 0, Width::new(40));
            let v13 = b.konst(Width::new(1), 0x0);
            let v14 = b.concat(v13, v12);
            let v15 = b.extract(v8, 0, Width::new(40));
            let v16 = b.konst(Width::new(1), 0x0);
            let v17 = b.concat(v16, v15);
            let v18 = b.bin(BinOp::Sub, v14, v17);
            let v19 = b.bin(BinOp::Xor, v14, v17);
            let v20 = b.bin(BinOp::Xor, v14, v18);
            let v21 = b.bin(BinOp::And, v19, v20);
            let v22 = b.extract(v11, 7, Width::new(1));
            let v23 = b.extract(v21, 39, Width::new(1));
            let v24 = b.bin(BinOp::Or, v22, v23);
            let v25 = b.extract(v18, 0, Width::new(40));
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.extract(v11, 8, Width::new(8));
            let v28 = b.extract(v11, 5, Width::new(2));
            let v29 = b.extract(v21, 39, Width::new(1));
            let v30 = b.extract(v18, 40, Width::new(1));
            let v31 = b.extract(v11, 0, Width::new(3));
            let v32 = b.concat(v30, v31);
            let v33 = b.concat(v29, v32);
            let v34 = b.concat(v28, v33);
            let v35 = b.concat(v24, v34);
            let v36 = b.concat(v27, v35);
            let v37 = b.konst(Width::new(64), 0x0);
            let v38 = b.cmp(CmpOp::Eq, v26, v37);
            let v39 = b.extract(v26, 0, Width::new(32));
            let v40 = b.sext(v39, Width::new(64));
            let v41 = b.cmp(CmpOp::Ne, v26, v40);
            let v42 = b.not(v41);
            let v43 = b.extract(v26, 31, Width::new(1));
            let v44 = b.extract(v26, 30, Width::new(1));
            let v45 = b.cmp(CmpOp::Ne, v43, v44);
            let v46 = b.and(v42, v45);
            let v47 = b.or(v38, v46);
            let v48 = b.extract(v36, 6, Width::new(10));
            let v50 = b.konst(Width::new(1), 0x1);
            let v51 = b.konst(Width::new(1), 0x0);
            let v52 = b.select(v41, v50, v51);
            let v53 = b.extract(v36, 3, Width::new(2));
            let v55 = b.konst(Width::new(1), 0x1);
            let v56 = b.konst(Width::new(1), 0x0);
            let v57 = b.select(v47, v55, v56);
            let v58 = b.extract(v26, 39, Width::new(1));
            let v60 = b.konst(Width::new(1), 0x1);
            let v61 = b.konst(Width::new(1), 0x0);
            let v62 = b.select(v38, v60, v61);
            let v63 = b.concat(v58, v62);
            let v64 = b.concat(v57, v63);
            let v65 = b.concat(v53, v64);
            let v66 = b.concat(v52, v65);
            let v67 = b.concat(v48, v66);
            b.set(FLAGS, v67);
        }
        27 if w & 0xfe80 == 0x4e00 => {
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            let v4 = b.get(R7);
            let v5 = b.konst(Width::new(16), s3);
            let v6 = b.bin(BinOp::Add, v4, v5);
            let v7 = data_read(b, v6);
            let v8 = b.sext(v7, Width::new(64));
            let s9: u128 = (w >> 8) & 0x3;
            let v10 = b.get(alu::ACC[s9 as usize]);
            let v11 = b.get(FLAGS);
            let v12 = b.extract(v10, 0, Width::new(40));
            let v13 = b.konst(Width::new(1), 0x0);
            let v14 = b.concat(v13, v12);
            let v15 = b.extract(v8, 0, Width::new(40));
            let v16 = b.konst(Width::new(1), 0x0);
            let v17 = b.concat(v16, v15);
            let v18 = b.bin(BinOp::Sub, v14, v17);
            let v19 = b.bin(BinOp::Xor, v14, v17);
            let v20 = b.bin(BinOp::Xor, v14, v18);
            let v21 = b.bin(BinOp::And, v19, v20);
            let v22 = b.extract(v11, 7, Width::new(1));
            let v23 = b.extract(v21, 39, Width::new(1));
            let v24 = b.bin(BinOp::Or, v22, v23);
            let v25 = b.extract(v18, 0, Width::new(40));
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.extract(v11, 8, Width::new(8));
            let v28 = b.extract(v11, 5, Width::new(2));
            let v29 = b.extract(v21, 39, Width::new(1));
            let v30 = b.extract(v18, 40, Width::new(1));
            let v31 = b.extract(v11, 0, Width::new(3));
            let v32 = b.concat(v30, v31);
            let v33 = b.concat(v29, v32);
            let v34 = b.concat(v28, v33);
            let v35 = b.concat(v24, v34);
            let v36 = b.concat(v27, v35);
            let v37 = b.get(M0);
            let v38 = b.konst(Width::new(64), 0x0);
            let v39 = b.cmp(CmpOp::Eq, v26, v38);
            let v40 = b.extract(v26, 0, Width::new(32));
            let v41 = b.sext(v40, Width::new(64));
            let v42 = b.cmp(CmpOp::Ne, v26, v41);
            let v43 = b.not(v42);
            let v44 = b.extract(v26, 31, Width::new(1));
            let v45 = b.extract(v26, 30, Width::new(1));
            let v46 = b.cmp(CmpOp::Ne, v44, v45);
            let v47 = b.and(v43, v46);
            let v48 = b.or(v39, v47);
            let v49 = b.extract(v36, 6, Width::new(10));
            let v51 = b.konst(Width::new(1), 0x1);
            let v52 = b.konst(Width::new(1), 0x0);
            let v53 = b.select(v42, v51, v52);
            let v54 = b.extract(v36, 3, Width::new(2));
            let v56 = b.konst(Width::new(1), 0x1);
            let v57 = b.konst(Width::new(1), 0x0);
            let v58 = b.select(v48, v56, v57);
            let v59 = b.extract(v26, 39, Width::new(1));
            let v61 = b.konst(Width::new(1), 0x1);
            let v62 = b.konst(Width::new(1), 0x0);
            let v63 = b.select(v39, v61, v62);
            let v64 = b.concat(v59, v63);
            let v65 = b.concat(v58, v64);
            let v66 = b.concat(v54, v65);
            let v67 = b.concat(v53, v66);
            let v68 = b.concat(v49, v67);
            let v69 = b.extract(v68, 5, Width::new(1));
            let v70 = b.konst(Width::new(1), 0x1);
            let v71 = b.cmp(CmpOp::Eq, v69, v70);
            let v72 = b.extract(v37, 1, Width::new(1));
            let v73 = b.konst(Width::new(1), 0x0);
            let v74 = b.cmp(CmpOp::Eq, v72, v73);
            let v75 = b.and(v71, v74);
            let v76 = b.extract(v26, 39, Width::new(1));
            let v77 = b.konst(Width::new(1), 0x1);
            let v78 = b.cmp(CmpOp::Eq, v76, v77);
            let v80 = b.konst(Width::new(64), 0xffffffff80000000);
            let v81 = b.konst(Width::new(64), 0x7fffffff);
            let v82 = b.select(v78, v80, v81);
            let v84 = b.select(v75, v82, v26);
            let v85 = b.extract(v68, 7, Width::new(9));
            let v86 = b.extract(v68, 6, Width::new(1));
            let v88 = b.konst(Width::new(1), 0x1);
            let v89 = b.konst(Width::new(1), 0x0);
            let v90 = b.select(v75, v88, v89);
            let v91 = b.bin(BinOp::Or, v86, v90);
            let v92 = b.extract(v68, 0, Width::new(6));
            let v93 = b.concat(v91, v92);
            let v94 = b.concat(v85, v93);
            b.set(FLAGS, v94);
            b.set(alu::ACC[s9 as usize], v84);
        }
        28 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s3: u128 = (w >> 5) & 0x1;
            let s4: u128 = (w >> 6) & 0x3;
            let v5 = b.get(alu::ACC[s1 as usize]);
            let v6 = b.get(alu::ACC[s4 as usize]);
            let v7 = b.bin(BinOp::Or, v5, v6);
            let v8 = b.get(FLAGS);
            let v9 = b.konst(Width::new(64), 0x0);
            let v10 = b.cmp(CmpOp::Eq, v7, v9);
            let v11 = b.extract(v7, 0, Width::new(32));
            let v12 = b.sext(v11, Width::new(64));
            let v13 = b.cmp(CmpOp::Ne, v7, v12);
            let v14 = b.not(v13);
            let v15 = b.extract(v7, 31, Width::new(1));
            let v16 = b.extract(v7, 30, Width::new(1));
            let v17 = b.cmp(CmpOp::Ne, v15, v16);
            let v18 = b.and(v14, v17);
            let v19 = b.or(v10, v18);
            let v20 = b.extract(v8, 6, Width::new(10));
            let v22 = b.konst(Width::new(1), 0x1);
            let v23 = b.konst(Width::new(1), 0x0);
            let v24 = b.select(v13, v22, v23);
            let v25 = b.extract(v8, 3, Width::new(2));
            let v27 = b.konst(Width::new(1), 0x1);
            let v28 = b.konst(Width::new(1), 0x0);
            let v29 = b.select(v19, v27, v28);
            let v30 = b.extract(v7, 39, Width::new(1));
            let v32 = b.konst(Width::new(1), 0x1);
            let v33 = b.konst(Width::new(1), 0x0);
            let v34 = b.select(v10, v32, v33);
            let v35 = b.concat(v30, v34);
            let v36 = b.concat(v29, v35);
            let v37 = b.concat(v25, v36);
            let v38 = b.concat(v24, v37);
            let v39 = b.concat(v20, v38);
            b.set(FLAGS, v39);
            let s40: u128 = (0x1u128 << 1) | s3;
            b.set(alu::ACC[s40 as usize], v7);
        }
        29 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 1) & 0x1;
            let s3: u128 = w & 0x1;
            let s4: u128 = (0x1u128 << 1) | s1;
            let s5: u128 = s2;
            let v6 = b.get(alu::ACC[s4 as usize]);
            let v7 = b.get(alu::ACC[s5 as usize]);
            let v8 = b.bin(BinOp::Or, v6, v7);
            let v9 = b.get(FLAGS);
            let v10 = b.konst(Width::new(64), 0x0);
            let v11 = b.cmp(CmpOp::Eq, v8, v10);
            let v12 = b.extract(v8, 0, Width::new(32));
            let v13 = b.sext(v12, Width::new(64));
            let v14 = b.cmp(CmpOp::Ne, v8, v13);
            let v15 = b.not(v14);
            let v16 = b.extract(v8, 31, Width::new(1));
            let v17 = b.extract(v8, 30, Width::new(1));
            let v18 = b.cmp(CmpOp::Ne, v16, v17);
            let v19 = b.and(v15, v18);
            let v20 = b.or(v11, v19);
            let v21 = b.extract(v9, 6, Width::new(10));
            let v23 = b.konst(Width::new(1), 0x1);
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.select(v14, v23, v24);
            let v26 = b.extract(v9, 3, Width::new(2));
            let v28 = b.konst(Width::new(1), 0x1);
            let v29 = b.konst(Width::new(1), 0x0);
            let v30 = b.select(v20, v28, v29);
            let v31 = b.extract(v8, 39, Width::new(1));
            let v33 = b.konst(Width::new(1), 0x1);
            let v34 = b.konst(Width::new(1), 0x0);
            let v35 = b.select(v11, v33, v34);
            let v36 = b.concat(v31, v35);
            let v37 = b.concat(v30, v36);
            let v38 = b.concat(v26, v37);
            let v39 = b.concat(v25, v38);
            let v40 = b.concat(v21, v39);
            b.set(FLAGS, v40);
            let s41: u128 = (0x1u128 << 1) | s3;
            b.set(alu::ACC[s41 as usize], v8);
        }
        30 => {
            let s2: u128 = (w >> 1) & 0x1;
            let s3: u128 = w & 0x1;
            let s4: u128 = (w >> 10) & 0x3;
            let s5: u128 = s2;
            let v6 = b.get(alu::ACC[s4 as usize]);
            let v7 = b.get(alu::ACC[s5 as usize]);
            let v8 = b.bin(BinOp::Or, v6, v7);
            let v9 = b.get(FLAGS);
            let v10 = b.konst(Width::new(64), 0x0);
            let v11 = b.cmp(CmpOp::Eq, v8, v10);
            let v12 = b.extract(v8, 0, Width::new(32));
            let v13 = b.sext(v12, Width::new(64));
            let v14 = b.cmp(CmpOp::Ne, v8, v13);
            let v15 = b.not(v14);
            let v16 = b.extract(v8, 31, Width::new(1));
            let v17 = b.extract(v8, 30, Width::new(1));
            let v18 = b.cmp(CmpOp::Ne, v16, v17);
            let v19 = b.and(v15, v18);
            let v20 = b.or(v11, v19);
            let v21 = b.extract(v9, 6, Width::new(10));
            let v23 = b.konst(Width::new(1), 0x1);
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.select(v14, v23, v24);
            let v26 = b.extract(v9, 3, Width::new(2));
            let v28 = b.konst(Width::new(1), 0x1);
            let v29 = b.konst(Width::new(1), 0x0);
            let v30 = b.select(v20, v28, v29);
            let v31 = b.extract(v8, 39, Width::new(1));
            let v33 = b.konst(Width::new(1), 0x1);
            let v34 = b.konst(Width::new(1), 0x0);
            let v35 = b.select(v11, v33, v34);
            let v36 = b.concat(v31, v35);
            let v37 = b.concat(v30, v36);
            let v38 = b.concat(v26, v37);
            let v39 = b.concat(v25, v38);
            let v40 = b.concat(v21, v39);
            b.set(FLAGS, v40);
            let s41: u128 = (0x1u128 << 1) | s3;
            b.set(alu::ACC[s41 as usize], v8);
        }
        40 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = w & 0x1;
            let s3: u128 = s2;
            let v4 = b.get(alu::ACC[s1 as usize]);
            let v5 = b.get(alu::ACC[s3 as usize]);
            let v6 = b.get(FLAGS);
            let v7 = b.extract(v5, 0, Width::new(40));
            let v8 = b.konst(Width::new(1), 0x0);
            let v9 = b.concat(v8, v7);
            let v10 = b.extract(v4, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.bin(BinOp::Add, v9, v12);
            let v14 = b.bin(BinOp::Xor, v9, v12);
            let v15 = b.not(v14);
            let v16 = b.bin(BinOp::Xor, v9, v13);
            let v17 = b.bin(BinOp::And, v15, v16);
            let v18 = b.extract(v6, 7, Width::new(1));
            let v19 = b.extract(v17, 39, Width::new(1));
            let v20 = b.bin(BinOp::Or, v18, v19);
            let v21 = b.extract(v13, 0, Width::new(40));
            let v22 = b.sext(v21, Width::new(64));
            let v23 = b.extract(v6, 8, Width::new(8));
            let v24 = b.extract(v6, 5, Width::new(2));
            let v25 = b.extract(v17, 39, Width::new(1));
            let v26 = b.extract(v13, 40, Width::new(1));
            let v27 = b.extract(v6, 0, Width::new(3));
            let v28 = b.concat(v26, v27);
            let v29 = b.concat(v25, v28);
            let v30 = b.concat(v24, v29);
            let v31 = b.concat(v20, v30);
            let v32 = b.concat(v23, v31);
            let v33 = b.get(M0);
            let v34 = b.konst(Width::new(64), 0x0);
            let v35 = b.cmp(CmpOp::Eq, v22, v34);
            let v36 = b.extract(v22, 0, Width::new(32));
            let v37 = b.sext(v36, Width::new(64));
            let v38 = b.cmp(CmpOp::Ne, v22, v37);
            let v39 = b.not(v38);
            let v40 = b.extract(v22, 31, Width::new(1));
            let v41 = b.extract(v22, 30, Width::new(1));
            let v42 = b.cmp(CmpOp::Ne, v40, v41);
            let v43 = b.and(v39, v42);
            let v44 = b.or(v35, v43);
            let v45 = b.extract(v32, 6, Width::new(10));
            let v47 = b.konst(Width::new(1), 0x1);
            let v48 = b.konst(Width::new(1), 0x0);
            let v49 = b.select(v38, v47, v48);
            let v50 = b.extract(v32, 3, Width::new(2));
            let v52 = b.konst(Width::new(1), 0x1);
            let v53 = b.konst(Width::new(1), 0x0);
            let v54 = b.select(v44, v52, v53);
            let v55 = b.extract(v22, 39, Width::new(1));
            let v57 = b.konst(Width::new(1), 0x1);
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.select(v35, v57, v58);
            let v60 = b.concat(v55, v59);
            let v61 = b.concat(v54, v60);
            let v62 = b.concat(v50, v61);
            let v63 = b.concat(v49, v62);
            let v64 = b.concat(v45, v63);
            let v65 = b.extract(v64, 5, Width::new(1));
            let v66 = b.konst(Width::new(1), 0x1);
            let v67 = b.cmp(CmpOp::Eq, v65, v66);
            let v68 = b.extract(v33, 1, Width::new(1));
            let v69 = b.konst(Width::new(1), 0x0);
            let v70 = b.cmp(CmpOp::Eq, v68, v69);
            let v71 = b.and(v67, v70);
            let v72 = b.extract(v22, 39, Width::new(1));
            let v73 = b.konst(Width::new(1), 0x1);
            let v74 = b.cmp(CmpOp::Eq, v72, v73);
            let v76 = b.konst(Width::new(64), 0xffffffff80000000);
            let v77 = b.konst(Width::new(64), 0x7fffffff);
            let v78 = b.select(v74, v76, v77);
            let v80 = b.select(v71, v78, v22);
            let v81 = b.extract(v64, 7, Width::new(9));
            let v82 = b.extract(v64, 6, Width::new(1));
            let v84 = b.konst(Width::new(1), 0x1);
            let v85 = b.konst(Width::new(1), 0x0);
            let v86 = b.select(v71, v84, v85);
            let v87 = b.bin(BinOp::Or, v82, v86);
            let v88 = b.extract(v64, 0, Width::new(6));
            let v89 = b.concat(v87, v88);
            let v90 = b.concat(v81, v89);
            b.set(FLAGS, v90);
            b.set(alu::ACC[s3 as usize], v80);
        }
        41 => {
            let s2: u128 = w & 0x1;
            let s3: u128 = (w >> 1) & 0x3;
            let s4: u128 = (0x1u128 << 1) | s2;
            let v5 = b.get(alu::ACC[s3 as usize]);
            let v6 = b.get(alu::ACC[s4 as usize]);
            let v7 = b.get(FLAGS);
            let v8 = b.extract(v6, 0, Width::new(40));
            let v9 = b.konst(Width::new(1), 0x0);
            let v10 = b.concat(v9, v8);
            let v11 = b.extract(v5, 0, Width::new(40));
            let v12 = b.konst(Width::new(1), 0x0);
            let v13 = b.concat(v12, v11);
            let v14 = b.bin(BinOp::Add, v10, v13);
            let v15 = b.bin(BinOp::Xor, v10, v13);
            let v16 = b.not(v15);
            let v17 = b.bin(BinOp::Xor, v10, v14);
            let v18 = b.bin(BinOp::And, v16, v17);
            let v19 = b.extract(v7, 7, Width::new(1));
            let v20 = b.extract(v18, 39, Width::new(1));
            let v21 = b.bin(BinOp::Or, v19, v20);
            let v22 = b.extract(v14, 0, Width::new(40));
            let v23 = b.sext(v22, Width::new(64));
            let v24 = b.extract(v7, 8, Width::new(8));
            let v25 = b.extract(v7, 5, Width::new(2));
            let v26 = b.extract(v18, 39, Width::new(1));
            let v27 = b.extract(v14, 40, Width::new(1));
            let v28 = b.extract(v7, 0, Width::new(3));
            let v29 = b.concat(v27, v28);
            let v30 = b.concat(v26, v29);
            let v31 = b.concat(v25, v30);
            let v32 = b.concat(v21, v31);
            let v33 = b.concat(v24, v32);
            let v34 = b.get(M0);
            let v35 = b.konst(Width::new(64), 0x0);
            let v36 = b.cmp(CmpOp::Eq, v23, v35);
            let v37 = b.extract(v23, 0, Width::new(32));
            let v38 = b.sext(v37, Width::new(64));
            let v39 = b.cmp(CmpOp::Ne, v23, v38);
            let v40 = b.not(v39);
            let v41 = b.extract(v23, 31, Width::new(1));
            let v42 = b.extract(v23, 30, Width::new(1));
            let v43 = b.cmp(CmpOp::Ne, v41, v42);
            let v44 = b.and(v40, v43);
            let v45 = b.or(v36, v44);
            let v46 = b.extract(v33, 6, Width::new(10));
            let v48 = b.konst(Width::new(1), 0x1);
            let v49 = b.konst(Width::new(1), 0x0);
            let v50 = b.select(v39, v48, v49);
            let v51 = b.extract(v33, 3, Width::new(2));
            let v53 = b.konst(Width::new(1), 0x1);
            let v54 = b.konst(Width::new(1), 0x0);
            let v55 = b.select(v45, v53, v54);
            let v56 = b.extract(v23, 39, Width::new(1));
            let v58 = b.konst(Width::new(1), 0x1);
            let v59 = b.konst(Width::new(1), 0x0);
            let v60 = b.select(v36, v58, v59);
            let v61 = b.concat(v56, v60);
            let v62 = b.concat(v55, v61);
            let v63 = b.concat(v51, v62);
            let v64 = b.concat(v50, v63);
            let v65 = b.concat(v46, v64);
            let v66 = b.extract(v65, 5, Width::new(1));
            let v67 = b.konst(Width::new(1), 0x1);
            let v68 = b.cmp(CmpOp::Eq, v66, v67);
            let v69 = b.extract(v34, 1, Width::new(1));
            let v70 = b.konst(Width::new(1), 0x0);
            let v71 = b.cmp(CmpOp::Eq, v69, v70);
            let v72 = b.and(v68, v71);
            let v73 = b.extract(v23, 39, Width::new(1));
            let v74 = b.konst(Width::new(1), 0x1);
            let v75 = b.cmp(CmpOp::Eq, v73, v74);
            let v77 = b.konst(Width::new(64), 0xffffffff80000000);
            let v78 = b.konst(Width::new(64), 0x7fffffff);
            let v79 = b.select(v75, v77, v78);
            let v81 = b.select(v72, v79, v23);
            let v82 = b.extract(v65, 7, Width::new(9));
            let v83 = b.extract(v65, 6, Width::new(1));
            let v85 = b.konst(Width::new(1), 0x1);
            let v86 = b.konst(Width::new(1), 0x0);
            let v87 = b.select(v72, v85, v86);
            let v88 = b.bin(BinOp::Or, v83, v87);
            let v89 = b.extract(v65, 0, Width::new(6));
            let v90 = b.concat(v88, v89);
            let v91 = b.concat(v82, v90);
            b.set(FLAGS, v91);
            b.set(alu::ACC[s4 as usize], v81);
        }
        42 => {
            let s2: u128 = w & 0x3;
            let v3 = b.get([P0, P1][0x1u128 as usize]);
            let v4 = b.get([PE0, PE1][0x1u128 as usize]);
            let v5 = b.get([PS0, PS1][0x1u128 as usize]);
            let v6 = b.extract(v4, 0, Width::new(1));
            let v7 = b.concat(v6, v3);
            let v8 = b.extract(v5, 1, Width::new(1));
            let v9 = b.konst(Width::new(1), 0x1);
            let v10 = b.cmp(CmpOp::Eq, v8, v9);
            let v11 = b.extract(v5, 0, Width::new(1));
            let v12 = b.konst(Width::new(1), 0x1);
            let v13 = b.cmp(CmpOp::Eq, v11, v12);
            let v15 = b.konst(Width::new(2), 0x0);
            let v16 = b.concat(v7, v15);
            let v17 = b.sext(v16, Width::new(64));
            let v20 = b.konst(Width::new(1), 0x0);
            let v21 = b.concat(v7, v20);
            let v22 = b.sext(v21, Width::new(64));
            let v23 = b.select(v13, v17, v22);
            let v25 = b.extract(v5, 0, Width::new(1));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.cmp(CmpOp::Eq, v25, v26);
            let v29 = b.extract(v7, 1, Width::new(32));
            let v30 = b.sext(v29, Width::new(64));
            let v33 = b.sext(v7, Width::new(64));
            let v34 = b.select(v27, v30, v33);
            let v35 = b.select(v10, v23, v34);
            let v36 = b.get(alu::ACC[s2 as usize]);
            let v37 = b.get(FLAGS);
            let v38 = b.extract(v36, 0, Width::new(40));
            let v39 = b.konst(Width::new(1), 0x0);
            let v40 = b.concat(v39, v38);
            let v41 = b.extract(v35, 0, Width::new(40));
            let v42 = b.konst(Width::new(1), 0x0);
            let v43 = b.concat(v42, v41);
            let v44 = b.bin(BinOp::Add, v40, v43);
            let v45 = b.bin(BinOp::Xor, v40, v43);
            let v46 = b.not(v45);
            let v47 = b.bin(BinOp::Xor, v40, v44);
            let v48 = b.bin(BinOp::And, v46, v47);
            let v49 = b.extract(v37, 7, Width::new(1));
            let v50 = b.extract(v48, 39, Width::new(1));
            let v51 = b.bin(BinOp::Or, v49, v50);
            let v52 = b.extract(v44, 0, Width::new(40));
            let v53 = b.sext(v52, Width::new(64));
            let v54 = b.extract(v37, 8, Width::new(8));
            let v55 = b.extract(v37, 5, Width::new(2));
            let v56 = b.extract(v48, 39, Width::new(1));
            let v57 = b.extract(v44, 40, Width::new(1));
            let v58 = b.extract(v37, 0, Width::new(3));
            let v59 = b.concat(v57, v58);
            let v60 = b.concat(v56, v59);
            let v61 = b.concat(v55, v60);
            let v62 = b.concat(v51, v61);
            let v63 = b.concat(v54, v62);
            let v64 = b.get(M0);
            let v65 = b.konst(Width::new(64), 0x0);
            let v66 = b.cmp(CmpOp::Eq, v53, v65);
            let v67 = b.extract(v53, 0, Width::new(32));
            let v68 = b.sext(v67, Width::new(64));
            let v69 = b.cmp(CmpOp::Ne, v53, v68);
            let v70 = b.not(v69);
            let v71 = b.extract(v53, 31, Width::new(1));
            let v72 = b.extract(v53, 30, Width::new(1));
            let v73 = b.cmp(CmpOp::Ne, v71, v72);
            let v74 = b.and(v70, v73);
            let v75 = b.or(v66, v74);
            let v76 = b.extract(v63, 6, Width::new(10));
            let v78 = b.konst(Width::new(1), 0x1);
            let v79 = b.konst(Width::new(1), 0x0);
            let v80 = b.select(v69, v78, v79);
            let v81 = b.extract(v63, 3, Width::new(2));
            let v83 = b.konst(Width::new(1), 0x1);
            let v84 = b.konst(Width::new(1), 0x0);
            let v85 = b.select(v75, v83, v84);
            let v86 = b.extract(v53, 39, Width::new(1));
            let v88 = b.konst(Width::new(1), 0x1);
            let v89 = b.konst(Width::new(1), 0x0);
            let v90 = b.select(v66, v88, v89);
            let v91 = b.concat(v86, v90);
            let v92 = b.concat(v85, v91);
            let v93 = b.concat(v81, v92);
            let v94 = b.concat(v80, v93);
            let v95 = b.concat(v76, v94);
            let v96 = b.extract(v95, 5, Width::new(1));
            let v97 = b.konst(Width::new(1), 0x1);
            let v98 = b.cmp(CmpOp::Eq, v96, v97);
            let v99 = b.extract(v64, 1, Width::new(1));
            let v100 = b.konst(Width::new(1), 0x0);
            let v101 = b.cmp(CmpOp::Eq, v99, v100);
            let v102 = b.and(v98, v101);
            let v103 = b.extract(v53, 39, Width::new(1));
            let v104 = b.konst(Width::new(1), 0x1);
            let v105 = b.cmp(CmpOp::Eq, v103, v104);
            let v107 = b.konst(Width::new(64), 0xffffffff80000000);
            let v108 = b.konst(Width::new(64), 0x7fffffff);
            let v109 = b.select(v105, v107, v108);
            let v111 = b.select(v102, v109, v53);
            let v112 = b.extract(v95, 7, Width::new(9));
            let v113 = b.extract(v95, 6, Width::new(1));
            let v115 = b.konst(Width::new(1), 0x1);
            let v116 = b.konst(Width::new(1), 0x0);
            let v117 = b.select(v102, v115, v116);
            let v118 = b.bin(BinOp::Or, v113, v117);
            let v119 = b.extract(v95, 0, Width::new(6));
            let v120 = b.concat(v118, v119);
            let v121 = b.concat(v112, v120);
            b.set(FLAGS, v121);
            b.set(alu::ACC[s2 as usize], v111);
        }
        43 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            let s3: u128 = s2;
            let v4 = b.get([P0, P1][s1 as usize]);
            let v5 = b.get([PE0, PE1][s1 as usize]);
            let v6 = b.get([PS0, PS1][s1 as usize]);
            let v7 = b.extract(v5, 0, Width::new(1));
            let v8 = b.concat(v7, v4);
            let v9 = b.extract(v6, 1, Width::new(1));
            let v10 = b.konst(Width::new(1), 0x1);
            let v11 = b.cmp(CmpOp::Eq, v9, v10);
            let v12 = b.extract(v6, 0, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v16 = b.konst(Width::new(2), 0x0);
            let v17 = b.concat(v8, v16);
            let v18 = b.sext(v17, Width::new(64));
            let v21 = b.konst(Width::new(1), 0x0);
            let v22 = b.concat(v8, v21);
            let v23 = b.sext(v22, Width::new(64));
            let v24 = b.select(v14, v18, v23);
            let v26 = b.extract(v6, 0, Width::new(1));
            let v27 = b.konst(Width::new(1), 0x1);
            let v28 = b.cmp(CmpOp::Eq, v26, v27);
            let v30 = b.extract(v8, 1, Width::new(32));
            let v31 = b.sext(v30, Width::new(64));
            let v34 = b.sext(v8, Width::new(64));
            let v35 = b.select(v28, v31, v34);
            let v36 = b.select(v11, v24, v35);
            let v37 = b.get(alu::ACC[s3 as usize]);
            let v38 = b.get(FLAGS);
            let v39 = b.extract(v37, 0, Width::new(40));
            let v40 = b.konst(Width::new(1), 0x0);
            let v41 = b.concat(v40, v39);
            let v42 = b.extract(v36, 0, Width::new(40));
            let v43 = b.konst(Width::new(1), 0x0);
            let v44 = b.concat(v43, v42);
            let v45 = b.bin(BinOp::Add, v41, v44);
            let v46 = b.bin(BinOp::Xor, v41, v44);
            let v47 = b.not(v46);
            let v48 = b.bin(BinOp::Xor, v41, v45);
            let v49 = b.bin(BinOp::And, v47, v48);
            let v50 = b.extract(v38, 7, Width::new(1));
            let v51 = b.extract(v49, 39, Width::new(1));
            let v52 = b.bin(BinOp::Or, v50, v51);
            let v53 = b.extract(v45, 0, Width::new(40));
            let v54 = b.sext(v53, Width::new(64));
            let v55 = b.extract(v38, 8, Width::new(8));
            let v56 = b.extract(v38, 5, Width::new(2));
            let v57 = b.extract(v49, 39, Width::new(1));
            let v58 = b.extract(v45, 40, Width::new(1));
            let v59 = b.extract(v38, 0, Width::new(3));
            let v60 = b.concat(v58, v59);
            let v61 = b.concat(v57, v60);
            let v62 = b.concat(v56, v61);
            let v63 = b.concat(v52, v62);
            let v64 = b.concat(v55, v63);
            let v65 = b.get(M0);
            let v66 = b.konst(Width::new(64), 0x0);
            let v67 = b.cmp(CmpOp::Eq, v54, v66);
            let v68 = b.extract(v54, 0, Width::new(32));
            let v69 = b.sext(v68, Width::new(64));
            let v70 = b.cmp(CmpOp::Ne, v54, v69);
            let v71 = b.not(v70);
            let v72 = b.extract(v54, 31, Width::new(1));
            let v73 = b.extract(v54, 30, Width::new(1));
            let v74 = b.cmp(CmpOp::Ne, v72, v73);
            let v75 = b.and(v71, v74);
            let v76 = b.or(v67, v75);
            let v77 = b.extract(v64, 6, Width::new(10));
            let v79 = b.konst(Width::new(1), 0x1);
            let v80 = b.konst(Width::new(1), 0x0);
            let v81 = b.select(v70, v79, v80);
            let v82 = b.extract(v64, 3, Width::new(2));
            let v84 = b.konst(Width::new(1), 0x1);
            let v85 = b.konst(Width::new(1), 0x0);
            let v86 = b.select(v76, v84, v85);
            let v87 = b.extract(v54, 39, Width::new(1));
            let v89 = b.konst(Width::new(1), 0x1);
            let v90 = b.konst(Width::new(1), 0x0);
            let v91 = b.select(v67, v89, v90);
            let v92 = b.concat(v87, v91);
            let v93 = b.concat(v86, v92);
            let v94 = b.concat(v82, v93);
            let v95 = b.concat(v81, v94);
            let v96 = b.concat(v77, v95);
            let v97 = b.extract(v96, 5, Width::new(1));
            let v98 = b.konst(Width::new(1), 0x1);
            let v99 = b.cmp(CmpOp::Eq, v97, v98);
            let v100 = b.extract(v65, 1, Width::new(1));
            let v101 = b.konst(Width::new(1), 0x0);
            let v102 = b.cmp(CmpOp::Eq, v100, v101);
            let v103 = b.and(v99, v102);
            let v104 = b.extract(v54, 39, Width::new(1));
            let v105 = b.konst(Width::new(1), 0x1);
            let v106 = b.cmp(CmpOp::Eq, v104, v105);
            let v108 = b.konst(Width::new(64), 0xffffffff80000000);
            let v109 = b.konst(Width::new(64), 0x7fffffff);
            let v110 = b.select(v106, v108, v109);
            let v112 = b.select(v103, v110, v54);
            let v113 = b.extract(v96, 7, Width::new(9));
            let v114 = b.extract(v96, 6, Width::new(1));
            let v116 = b.konst(Width::new(1), 0x1);
            let v117 = b.konst(Width::new(1), 0x0);
            let v118 = b.select(v103, v116, v117);
            let v119 = b.bin(BinOp::Or, v114, v118);
            let v120 = b.extract(v96, 0, Width::new(6));
            let v121 = b.concat(v119, v120);
            let v122 = b.concat(v113, v121);
            b.set(FLAGS, v122);
            b.set(alu::ACC[s3 as usize], v112);
        }
        44 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = s1;
            let v4 = b.get(alu::ACC[s2 as usize]);
            let v5 = b.get(alu::ACC[s3 as usize]);
            let v6 = b.get(FLAGS);
            let v7 = b.extract(v5, 0, Width::new(40));
            let v8 = b.konst(Width::new(1), 0x0);
            let v9 = b.concat(v8, v7);
            let v10 = b.extract(v4, 0, Width::new(40));
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v10);
            let v13 = b.bin(BinOp::Sub, v9, v12);
            let v14 = b.bin(BinOp::Xor, v9, v12);
            let v15 = b.bin(BinOp::Xor, v9, v13);
            let v16 = b.bin(BinOp::And, v14, v15);
            let v17 = b.extract(v6, 7, Width::new(1));
            let v18 = b.extract(v16, 39, Width::new(1));
            let v19 = b.bin(BinOp::Or, v17, v18);
            let v20 = b.extract(v13, 0, Width::new(40));
            let v21 = b.sext(v20, Width::new(64));
            let v22 = b.extract(v6, 8, Width::new(8));
            let v23 = b.extract(v6, 5, Width::new(2));
            let v24 = b.extract(v16, 39, Width::new(1));
            let v25 = b.extract(v13, 40, Width::new(1));
            let v26 = b.extract(v6, 0, Width::new(3));
            let v27 = b.concat(v25, v26);
            let v28 = b.concat(v24, v27);
            let v29 = b.concat(v23, v28);
            let v30 = b.concat(v19, v29);
            let v31 = b.concat(v22, v30);
            let v32 = b.get(M0);
            let v33 = b.konst(Width::new(64), 0x0);
            let v34 = b.cmp(CmpOp::Eq, v21, v33);
            let v35 = b.extract(v21, 0, Width::new(32));
            let v36 = b.sext(v35, Width::new(64));
            let v37 = b.cmp(CmpOp::Ne, v21, v36);
            let v38 = b.not(v37);
            let v39 = b.extract(v21, 31, Width::new(1));
            let v40 = b.extract(v21, 30, Width::new(1));
            let v41 = b.cmp(CmpOp::Ne, v39, v40);
            let v42 = b.and(v38, v41);
            let v43 = b.or(v34, v42);
            let v44 = b.extract(v31, 6, Width::new(10));
            let v46 = b.konst(Width::new(1), 0x1);
            let v47 = b.konst(Width::new(1), 0x0);
            let v48 = b.select(v37, v46, v47);
            let v49 = b.extract(v31, 3, Width::new(2));
            let v51 = b.konst(Width::new(1), 0x1);
            let v52 = b.konst(Width::new(1), 0x0);
            let v53 = b.select(v43, v51, v52);
            let v54 = b.extract(v21, 39, Width::new(1));
            let v56 = b.konst(Width::new(1), 0x1);
            let v57 = b.konst(Width::new(1), 0x0);
            let v58 = b.select(v34, v56, v57);
            let v59 = b.concat(v54, v58);
            let v60 = b.concat(v53, v59);
            let v61 = b.concat(v49, v60);
            let v62 = b.concat(v48, v61);
            let v63 = b.concat(v44, v62);
            let v64 = b.extract(v63, 5, Width::new(1));
            let v65 = b.konst(Width::new(1), 0x1);
            let v66 = b.cmp(CmpOp::Eq, v64, v65);
            let v67 = b.extract(v32, 1, Width::new(1));
            let v68 = b.konst(Width::new(1), 0x0);
            let v69 = b.cmp(CmpOp::Eq, v67, v68);
            let v70 = b.and(v66, v69);
            let v71 = b.extract(v21, 39, Width::new(1));
            let v72 = b.konst(Width::new(1), 0x1);
            let v73 = b.cmp(CmpOp::Eq, v71, v72);
            let v75 = b.konst(Width::new(64), 0xffffffff80000000);
            let v76 = b.konst(Width::new(64), 0x7fffffff);
            let v77 = b.select(v73, v75, v76);
            let v79 = b.select(v70, v77, v21);
            let v80 = b.extract(v63, 7, Width::new(9));
            let v81 = b.extract(v63, 6, Width::new(1));
            let v83 = b.konst(Width::new(1), 0x1);
            let v84 = b.konst(Width::new(1), 0x0);
            let v85 = b.select(v70, v83, v84);
            let v86 = b.bin(BinOp::Or, v81, v85);
            let v87 = b.extract(v63, 0, Width::new(6));
            let v88 = b.concat(v86, v87);
            let v89 = b.concat(v80, v88);
            b.set(FLAGS, v89);
            b.set(alu::ACC[s3 as usize], v79);
        }
        45 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = s1;
            let s4: u128 = (0x1u128 << 1) | s2;
            let v5 = b.get(alu::ACC[s3 as usize]);
            let v6 = b.get(alu::ACC[s4 as usize]);
            let v7 = b.get(FLAGS);
            let v8 = b.extract(v6, 0, Width::new(40));
            let v9 = b.konst(Width::new(1), 0x0);
            let v10 = b.concat(v9, v8);
            let v11 = b.extract(v5, 0, Width::new(40));
            let v12 = b.konst(Width::new(1), 0x0);
            let v13 = b.concat(v12, v11);
            let v14 = b.bin(BinOp::Sub, v10, v13);
            let v15 = b.bin(BinOp::Xor, v10, v13);
            let v16 = b.bin(BinOp::Xor, v10, v14);
            let v17 = b.bin(BinOp::And, v15, v16);
            let v18 = b.extract(v7, 7, Width::new(1));
            let v19 = b.extract(v17, 39, Width::new(1));
            let v20 = b.bin(BinOp::Or, v18, v19);
            let v21 = b.extract(v14, 0, Width::new(40));
            let v22 = b.sext(v21, Width::new(64));
            let v23 = b.extract(v7, 8, Width::new(8));
            let v24 = b.extract(v7, 5, Width::new(2));
            let v25 = b.extract(v17, 39, Width::new(1));
            let v26 = b.extract(v14, 40, Width::new(1));
            let v27 = b.extract(v7, 0, Width::new(3));
            let v28 = b.concat(v26, v27);
            let v29 = b.concat(v25, v28);
            let v30 = b.concat(v24, v29);
            let v31 = b.concat(v20, v30);
            let v32 = b.concat(v23, v31);
            let v33 = b.get(M0);
            let v34 = b.konst(Width::new(64), 0x0);
            let v35 = b.cmp(CmpOp::Eq, v22, v34);
            let v36 = b.extract(v22, 0, Width::new(32));
            let v37 = b.sext(v36, Width::new(64));
            let v38 = b.cmp(CmpOp::Ne, v22, v37);
            let v39 = b.not(v38);
            let v40 = b.extract(v22, 31, Width::new(1));
            let v41 = b.extract(v22, 30, Width::new(1));
            let v42 = b.cmp(CmpOp::Ne, v40, v41);
            let v43 = b.and(v39, v42);
            let v44 = b.or(v35, v43);
            let v45 = b.extract(v32, 6, Width::new(10));
            let v47 = b.konst(Width::new(1), 0x1);
            let v48 = b.konst(Width::new(1), 0x0);
            let v49 = b.select(v38, v47, v48);
            let v50 = b.extract(v32, 3, Width::new(2));
            let v52 = b.konst(Width::new(1), 0x1);
            let v53 = b.konst(Width::new(1), 0x0);
            let v54 = b.select(v44, v52, v53);
            let v55 = b.extract(v22, 39, Width::new(1));
            let v57 = b.konst(Width::new(1), 0x1);
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.select(v35, v57, v58);
            let v60 = b.concat(v55, v59);
            let v61 = b.concat(v54, v60);
            let v62 = b.concat(v50, v61);
            let v63 = b.concat(v49, v62);
            let v64 = b.concat(v45, v63);
            let v65 = b.extract(v64, 5, Width::new(1));
            let v66 = b.konst(Width::new(1), 0x1);
            let v67 = b.cmp(CmpOp::Eq, v65, v66);
            let v68 = b.extract(v33, 1, Width::new(1));
            let v69 = b.konst(Width::new(1), 0x0);
            let v70 = b.cmp(CmpOp::Eq, v68, v69);
            let v71 = b.and(v67, v70);
            let v72 = b.extract(v22, 39, Width::new(1));
            let v73 = b.konst(Width::new(1), 0x1);
            let v74 = b.cmp(CmpOp::Eq, v72, v73);
            let v76 = b.konst(Width::new(64), 0xffffffff80000000);
            let v77 = b.konst(Width::new(64), 0x7fffffff);
            let v78 = b.select(v74, v76, v77);
            let v80 = b.select(v71, v78, v22);
            let v81 = b.extract(v64, 7, Width::new(9));
            let v82 = b.extract(v64, 6, Width::new(1));
            let v84 = b.konst(Width::new(1), 0x1);
            let v85 = b.konst(Width::new(1), 0x0);
            let v86 = b.select(v71, v84, v85);
            let v87 = b.bin(BinOp::Or, v82, v86);
            let v88 = b.extract(v64, 0, Width::new(6));
            let v89 = b.concat(v87, v88);
            let v90 = b.concat(v81, v89);
            b.set(FLAGS, v90);
            b.set(alu::ACC[s4 as usize], v80);
        }
        46 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (0x1u128 << 1) | s1;
            let v3 = b.get([P0, P1][0x1u128 as usize]);
            let v4 = b.get([PE0, PE1][0x1u128 as usize]);
            let v5 = b.get([PS0, PS1][0x1u128 as usize]);
            let v6 = b.extract(v4, 0, Width::new(1));
            let v7 = b.concat(v6, v3);
            let v8 = b.extract(v5, 1, Width::new(1));
            let v9 = b.konst(Width::new(1), 0x1);
            let v10 = b.cmp(CmpOp::Eq, v8, v9);
            let v11 = b.extract(v5, 0, Width::new(1));
            let v12 = b.konst(Width::new(1), 0x1);
            let v13 = b.cmp(CmpOp::Eq, v11, v12);
            let v15 = b.konst(Width::new(2), 0x0);
            let v16 = b.concat(v7, v15);
            let v17 = b.sext(v16, Width::new(64));
            let v20 = b.konst(Width::new(1), 0x0);
            let v21 = b.concat(v7, v20);
            let v22 = b.sext(v21, Width::new(64));
            let v23 = b.select(v13, v17, v22);
            let v25 = b.extract(v5, 0, Width::new(1));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.cmp(CmpOp::Eq, v25, v26);
            let v29 = b.extract(v7, 1, Width::new(32));
            let v30 = b.sext(v29, Width::new(64));
            let v33 = b.sext(v7, Width::new(64));
            let v34 = b.select(v27, v30, v33);
            let v35 = b.select(v10, v23, v34);
            let v36 = b.get(alu::ACC[s2 as usize]);
            let v37 = b.get(FLAGS);
            let v38 = b.extract(v36, 0, Width::new(40));
            let v39 = b.konst(Width::new(1), 0x0);
            let v40 = b.concat(v39, v38);
            let v41 = b.extract(v35, 0, Width::new(40));
            let v42 = b.konst(Width::new(1), 0x0);
            let v43 = b.concat(v42, v41);
            let v44 = b.bin(BinOp::Sub, v40, v43);
            let v45 = b.bin(BinOp::Xor, v40, v43);
            let v46 = b.bin(BinOp::Xor, v40, v44);
            let v47 = b.bin(BinOp::And, v45, v46);
            let v48 = b.extract(v37, 7, Width::new(1));
            let v49 = b.extract(v47, 39, Width::new(1));
            let v50 = b.bin(BinOp::Or, v48, v49);
            let v51 = b.extract(v44, 0, Width::new(40));
            let v52 = b.sext(v51, Width::new(64));
            let v53 = b.extract(v37, 8, Width::new(8));
            let v54 = b.extract(v37, 5, Width::new(2));
            let v55 = b.extract(v47, 39, Width::new(1));
            let v56 = b.extract(v44, 40, Width::new(1));
            let v57 = b.extract(v37, 0, Width::new(3));
            let v58 = b.concat(v56, v57);
            let v59 = b.concat(v55, v58);
            let v60 = b.concat(v54, v59);
            let v61 = b.concat(v50, v60);
            let v62 = b.concat(v53, v61);
            let v63 = b.get(M0);
            let v64 = b.konst(Width::new(64), 0x0);
            let v65 = b.cmp(CmpOp::Eq, v52, v64);
            let v66 = b.extract(v52, 0, Width::new(32));
            let v67 = b.sext(v66, Width::new(64));
            let v68 = b.cmp(CmpOp::Ne, v52, v67);
            let v69 = b.not(v68);
            let v70 = b.extract(v52, 31, Width::new(1));
            let v71 = b.extract(v52, 30, Width::new(1));
            let v72 = b.cmp(CmpOp::Ne, v70, v71);
            let v73 = b.and(v69, v72);
            let v74 = b.or(v65, v73);
            let v75 = b.extract(v62, 6, Width::new(10));
            let v77 = b.konst(Width::new(1), 0x1);
            let v78 = b.konst(Width::new(1), 0x0);
            let v79 = b.select(v68, v77, v78);
            let v80 = b.extract(v62, 3, Width::new(2));
            let v82 = b.konst(Width::new(1), 0x1);
            let v83 = b.konst(Width::new(1), 0x0);
            let v84 = b.select(v74, v82, v83);
            let v85 = b.extract(v52, 39, Width::new(1));
            let v87 = b.konst(Width::new(1), 0x1);
            let v88 = b.konst(Width::new(1), 0x0);
            let v89 = b.select(v65, v87, v88);
            let v90 = b.concat(v85, v89);
            let v91 = b.concat(v84, v90);
            let v92 = b.concat(v80, v91);
            let v93 = b.concat(v79, v92);
            let v94 = b.concat(v75, v93);
            let v95 = b.extract(v94, 5, Width::new(1));
            let v96 = b.konst(Width::new(1), 0x1);
            let v97 = b.cmp(CmpOp::Eq, v95, v96);
            let v98 = b.extract(v63, 1, Width::new(1));
            let v99 = b.konst(Width::new(1), 0x0);
            let v100 = b.cmp(CmpOp::Eq, v98, v99);
            let v101 = b.and(v97, v100);
            let v102 = b.extract(v52, 39, Width::new(1));
            let v103 = b.konst(Width::new(1), 0x1);
            let v104 = b.cmp(CmpOp::Eq, v102, v103);
            let v106 = b.konst(Width::new(64), 0xffffffff80000000);
            let v107 = b.konst(Width::new(64), 0x7fffffff);
            let v108 = b.select(v104, v106, v107);
            let v110 = b.select(v101, v108, v52);
            let v111 = b.extract(v94, 7, Width::new(9));
            let v112 = b.extract(v94, 6, Width::new(1));
            let v114 = b.konst(Width::new(1), 0x1);
            let v115 = b.konst(Width::new(1), 0x0);
            let v116 = b.select(v101, v114, v115);
            let v117 = b.bin(BinOp::Or, v112, v116);
            let v118 = b.extract(v94, 0, Width::new(6));
            let v119 = b.concat(v117, v118);
            let v120 = b.concat(v111, v119);
            b.set(FLAGS, v120);
            b.set(alu::ACC[s2 as usize], v110);
        }
        47 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            let s3: u128 = s2;
            let v4 = b.get([P0, P1][s1 as usize]);
            let v5 = b.get([PE0, PE1][s1 as usize]);
            let v6 = b.get([PS0, PS1][s1 as usize]);
            let v7 = b.extract(v5, 0, Width::new(1));
            let v8 = b.concat(v7, v4);
            let v9 = b.extract(v6, 1, Width::new(1));
            let v10 = b.konst(Width::new(1), 0x1);
            let v11 = b.cmp(CmpOp::Eq, v9, v10);
            let v12 = b.extract(v6, 0, Width::new(1));
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.cmp(CmpOp::Eq, v12, v13);
            let v16 = b.konst(Width::new(2), 0x0);
            let v17 = b.concat(v8, v16);
            let v18 = b.sext(v17, Width::new(64));
            let v21 = b.konst(Width::new(1), 0x0);
            let v22 = b.concat(v8, v21);
            let v23 = b.sext(v22, Width::new(64));
            let v24 = b.select(v14, v18, v23);
            let v26 = b.extract(v6, 0, Width::new(1));
            let v27 = b.konst(Width::new(1), 0x1);
            let v28 = b.cmp(CmpOp::Eq, v26, v27);
            let v30 = b.extract(v8, 1, Width::new(32));
            let v31 = b.sext(v30, Width::new(64));
            let v34 = b.sext(v8, Width::new(64));
            let v35 = b.select(v28, v31, v34);
            let v36 = b.select(v11, v24, v35);
            let v37 = b.get(alu::ACC[s3 as usize]);
            let v38 = b.get(FLAGS);
            let v39 = b.extract(v37, 0, Width::new(40));
            let v40 = b.konst(Width::new(1), 0x0);
            let v41 = b.concat(v40, v39);
            let v42 = b.extract(v36, 0, Width::new(40));
            let v43 = b.konst(Width::new(1), 0x0);
            let v44 = b.concat(v43, v42);
            let v45 = b.bin(BinOp::Sub, v41, v44);
            let v46 = b.bin(BinOp::Xor, v41, v44);
            let v47 = b.bin(BinOp::Xor, v41, v45);
            let v48 = b.bin(BinOp::And, v46, v47);
            let v49 = b.extract(v38, 7, Width::new(1));
            let v50 = b.extract(v48, 39, Width::new(1));
            let v51 = b.bin(BinOp::Or, v49, v50);
            let v52 = b.extract(v45, 0, Width::new(40));
            let v53 = b.sext(v52, Width::new(64));
            let v54 = b.extract(v38, 8, Width::new(8));
            let v55 = b.extract(v38, 5, Width::new(2));
            let v56 = b.extract(v48, 39, Width::new(1));
            let v57 = b.extract(v45, 40, Width::new(1));
            let v58 = b.extract(v38, 0, Width::new(3));
            let v59 = b.concat(v57, v58);
            let v60 = b.concat(v56, v59);
            let v61 = b.concat(v55, v60);
            let v62 = b.concat(v51, v61);
            let v63 = b.concat(v54, v62);
            let v64 = b.get(M0);
            let v65 = b.konst(Width::new(64), 0x0);
            let v66 = b.cmp(CmpOp::Eq, v53, v65);
            let v67 = b.extract(v53, 0, Width::new(32));
            let v68 = b.sext(v67, Width::new(64));
            let v69 = b.cmp(CmpOp::Ne, v53, v68);
            let v70 = b.not(v69);
            let v71 = b.extract(v53, 31, Width::new(1));
            let v72 = b.extract(v53, 30, Width::new(1));
            let v73 = b.cmp(CmpOp::Ne, v71, v72);
            let v74 = b.and(v70, v73);
            let v75 = b.or(v66, v74);
            let v76 = b.extract(v63, 6, Width::new(10));
            let v78 = b.konst(Width::new(1), 0x1);
            let v79 = b.konst(Width::new(1), 0x0);
            let v80 = b.select(v69, v78, v79);
            let v81 = b.extract(v63, 3, Width::new(2));
            let v83 = b.konst(Width::new(1), 0x1);
            let v84 = b.konst(Width::new(1), 0x0);
            let v85 = b.select(v75, v83, v84);
            let v86 = b.extract(v53, 39, Width::new(1));
            let v88 = b.konst(Width::new(1), 0x1);
            let v89 = b.konst(Width::new(1), 0x0);
            let v90 = b.select(v66, v88, v89);
            let v91 = b.concat(v86, v90);
            let v92 = b.concat(v85, v91);
            let v93 = b.concat(v81, v92);
            let v94 = b.concat(v80, v93);
            let v95 = b.concat(v76, v94);
            let v96 = b.extract(v95, 5, Width::new(1));
            let v97 = b.konst(Width::new(1), 0x1);
            let v98 = b.cmp(CmpOp::Eq, v96, v97);
            let v99 = b.extract(v64, 1, Width::new(1));
            let v100 = b.konst(Width::new(1), 0x0);
            let v101 = b.cmp(CmpOp::Eq, v99, v100);
            let v102 = b.and(v98, v101);
            let v103 = b.extract(v53, 39, Width::new(1));
            let v104 = b.konst(Width::new(1), 0x1);
            let v105 = b.cmp(CmpOp::Eq, v103, v104);
            let v107 = b.konst(Width::new(64), 0xffffffff80000000);
            let v108 = b.konst(Width::new(64), 0x7fffffff);
            let v109 = b.select(v105, v107, v108);
            let v111 = b.select(v102, v109, v53);
            let v112 = b.extract(v95, 7, Width::new(9));
            let v113 = b.extract(v95, 6, Width::new(1));
            let v115 = b.konst(Width::new(1), 0x1);
            let v116 = b.konst(Width::new(1), 0x0);
            let v117 = b.select(v102, v115, v116);
            let v118 = b.bin(BinOp::Or, v113, v117);
            let v119 = b.extract(v95, 0, Width::new(6));
            let v120 = b.concat(v118, v119);
            let v121 = b.concat(v112, v120);
            b.set(FLAGS, v121);
            b.set(alu::ACC[s3 as usize], v111);
        }
        48 => {
            let s1: u128 = (w >> 2) & 0x3;
            alu::State::new(b).app(s1, 0x0u128);
        }
        49 => {
            let s1: u128 = (w >> 2) & 0x3;
            alu::State::new(b).app(s1, 0x20u128);
        }
        50 => {
            let s1: u128 = (w >> 2) & 0x3;
            alu::State::new(b).app(s1, 0x1u128);
        }
        51 => {
            let s1: u128 = (w >> 2) & 0x3;
            alu::State::new(b).app(s1, 0x21u128);
        }
        52 => {
            let s1: u128 = (w >> 2) & 0x3;
            alu::State::new(b).app(s1, 0x29u128);
        }
        53 => {
            let s1: u128 = (w >> 2) & 0x3;
            alu::State::new(b).app(s1, 0x10u128);
        }
        54 => {
            let s1: u128 = (w >> 2) & 0x3;
            alu::State::new(b).app(s1, 0x30u128);
        }
        55 => {
            let s1: u128 = (w >> 10) & 0x3;
            alu::State::new(b).app(s1, 0x15u128);
        }
        56 => {
            let s1: u128 = (w >> 10) & 0x3;
            alu::State::new(b).app(s1, 0x35u128);
        }
        57 => {
            let s1: u128 = (w >> 10) & 0x3;
            alu::State::new(b).app(s1, 0x3du128);
        }
        58 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).app(s1, 0x11u128);
        }
        59 => {
            let s1: u128 = (w >> 4) & 0x3;
            alu::State::new(b).app(s1, 0x5u128);
        }
        60 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).app(s1, 0x31u128);
        }
        61 => {
            let s1: u128 = (w >> 4) & 0x3;
            alu::State::new(b).app(s1, 0x25u128);
        }
        62 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s2, s4, s3, s1, 0x0u128);
        }
        63 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s2, s4, s3, s1, 0x1u128);
        }
        64 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s2, s4, s3, s1, 0x2u128);
        }
        65 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s2, s4, s3, s1, 0x3u128);
        }
        66 => {
            let s1: u128 = (w >> 2) & 0x3;
            let s2: u128 = (w >> 1) & 0x1;
            let s3: u128 = w & 0x1;
            alu::State::new(b).pair_sv(s2, s3, s1, 0x4u128);
        }
        67 => {
            let s1: u128 = (w >> 2) & 0x3;
            let s2: u128 = (w >> 1) & 0x1;
            let s3: u128 = w & 0x1;
            alu::State::new(b).pair_sv(s2, s3, s1, 0x5u128);
        }
        68 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s1, s4, s3, s2, 0x6u128);
        }
        69 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s2, s4, s3, s1, 0x7u128);
        }
        70 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s1, s4, s3, s2, 0x8u128);
        }
        71 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s1, s4, s3, s2, 0x9u128);
        }
        73 => {
            let s1: u128 = (w >> 11) & 0x1;
            let s2: u128 = (w >> 8) & 0x7;
            let s3: u128 = (w >> 3) & 0x3;
            let s4: u128 = w & 0x7;
            alu::State::new(b).mul_rn(s2, s4, s3, s1);
        }
        74 => {
            let s1: u128 = (w >> 11) & 0x1;
            let s2: u128 = (w >> 8) & 0x7;
            let s3: u128 = w & 0x1f;
            alu::State::new(b).mul_reg(s2, s3, s1);
        }
        75 => {
            let s1: u128 = (w >> 11) & 0x1;
            let s2: u128 = (w >> 8) & 0x7;
            let s3: u128 = (w >> 5) & 0x3;
            let s4: u128 = (w >> 3) & 0x3;
            let s5: u128 = (w >> 2) & 0x1;
            let s6: u128 = w & 0x3;
            alu::State::new(b).mul_pair(s2, s5, s3, s6, s4, s1);
        }
        76 => {
            let s1: u128 = (w >> 1) & 0x7;
            let s2: u128 = w & 0x1;
            alu::State::new(b).mul_r6(s1, s2);
        }
        77 => {
            let s1: u128 = (w >> 11) & 0x1;
            let s2: u128 = (w >> 9) & 0x3;
            let s3: u128 = w & 0xff;
            alu::State::new(b).mul_page(s2, s3, s1);
        }
        78 => {
            let s1: u128 = w & 0xff;
            alu::State::new(b).mul_byte(s1);
        }
        79 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 5) & 0x3;
            let s3: u128 = (w >> 3) & 0x3;
            let s4: u128 = (w >> 2) & 0x1;
            let s5: u128 = w & 0x3;
            alu::State::new(b).msu_pair(s4, s2, s5, s3, s1);
        }
        81 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x3;
            alu::State::new(b).msusu(s2, s3, s1);
        }
        82 => {
            let s1: u128 = (w >> 1) & 0x1;
            alu::State::new(b).mac_swap(s1);
        }
        83 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).mac_one(s2, s4, s3, s1);
        }
        84 if w & 0xeff0 == 0x6700 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x0u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6710 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x1u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6720 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x2u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6730 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x3u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6740 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x4u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6750 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x5u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6760 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x6u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6780 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x8u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6790 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x9u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x67a0 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0xau128, s3, s2);
        }
        84 if w & 0xeff0 == 0x67b0 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0xbu128, s3, s2);
        }
        84 if w & 0xeff0 == 0x67c0 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0xcu128, s3, s2);
        }
        84 if w & 0xeff0 == 0x67d0 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0xdu128, s3, s2);
        }
        84 if w & 0xeff0 == 0x67e0 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0xeu128, s3, s2);
        }
        84 if w & 0xeff0 == 0x67f0 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0xfu128, s3, s2);
        }
        85 => {
            let s1: u128 = (w >> 12) & 0x1;
            let s3: u128 = w & 0xf;
            let s4: u128 = (w >> 4) & 0xf;
            let s5: u128 = s1;
            alu::State::new(b).modify(s4, s5, s3);
        }
        86 => {
            let s1: u128 = w & 0x1;
            alu::State::new(b).pacr(s1);
        }
        87 => {
            let s1: u128 = (w >> 2) & 0x3;
            let s2: u128 = w & 0x3;
            alu::State::new(b).clear_pair(s1, s2, 0x0u128);
        }
        88 => {
            let s1: u128 = (w >> 2) & 0x3;
            let s2: u128 = w & 0x3;
            alu::State::new(b).clear_pair(s1, s2, 0x1u128);
        }
        92 => {
            let s1: u128 = w & 0x3;
            let s2: u128 = s1;
            alu::State::new(b).repeat_frame(0x1u128, s2);
        }
        93 => {
            alu::State::new(b).repeat_frame(0x1u128, 0x4u128);
        }
        94 => {
            let s2: u128 = w & 0x3;
            let s3: u128 = s2;
            alu::State::new(b).repeat_frame(0x0u128, s3);
        }
        95 => {
            alu::State::new(b).repeat_frame(0x0u128, 0x4u128);
        }
        96 => {
            let s1: u128 = w & 0x3f;
            alu::State::new(b).bank(s1);
        }
        97 => {
            alu::State::new(b).bank_address(0x0u128, 0x0u128, 0x0u128);
        }
        98 => {
            let s2: u128 = w & 0x3;
            alu::State::new(b).bank_address(0x1u128, s2, 0x0u128);
        }
        99 => {
            let s2: u128 = w & 0x3;
            let s3: u128 = (w >> 2) & 0x3;
            alu::State::new(b).bank_address(0x2u128, s3, s2);
        }
        100 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).bank_address(0x3u128, 0x0u128, s1);
        }
        101 => {
            let s1: u128 = w & 0x7;
            alu::State::new(b).reverse(s1, 0x0u128);
        }
        102 => {
            let s1: u128 = w & 0x7;
            alu::State::new(b).reverse(s1, 0x1u128);
        }
        103 => {
            let s1: u128 = w & 0x7;
            alu::State::new(b).reverse(s1, 0x2u128);
        }
        105 => {
            let s1: u128 = (w >> 4) & 0x7f;
            let s2: u128 = w & 0xf;
            let s3: u128 = rt::sext(s1, 7, 18);
            let table = [0x4003002002003001001000u128, 0x4002002001000c0020010008u128];
            let mask = table[(s2 >> 3) as usize] >> (12 * (s2 & 7)) & 0xfff;
            let clear = 0x309du128 >> s2 & 1 != 0;
            *next = branch(b, *next, s3, 0x1u128, mask, clear);
        }
        106 => {
            alu::State::new(b).leave_loop(0x0u128);
        }
        108 => {
            let s1: u128 = (w >> 8) & 0x1;
            alu::State::new(b).call_acc(s1, 0x0u128, next);
        }
        109 => {
            let s1: u128 = (w >> 4) & 0x1;
            alu::State::new(b).call_acc(s1, 0x1u128, next);
        }
        110 => {
            let s1: u128 = (w >> 4) & 0x7f;
            let s2: u128 = w & 0xf;
            let s3: u128 = rt::sext(s1, 7, 18);
            alu::State::new(b).call_direct(s3, 0x1u128, s2, next);
        }
        111 => {
            alu::State::new(b).context(0x0u128);
        }
        112 => {
            alu::State::new(b).context(0x1u128);
        }
        113 => {
            let s1: u128 = w & 0xf;
            alu::State::new(b).return_pc(s1, 0x0u128, 0x0u128, next);
        }
        115 => {
            let s1: u128 = w & 0xf;
            alu::State::new(b).return_pc(s1, 0x1u128, 0x0u128, next);
        }
        116 => {
            let s1: u128 = w & 0xf;
            alu::State::new(b).return_pc(s1, 0x2u128, 0x0u128, next);
        }
        119 => {
            let s1: u128 = w & 0xff;
            alu::State::new(b).return_pc(0x0u128, 0x0u128, s1, next);
        }
        120 => {
            let s1: u128 = w & 0x3;
            write(b, PS0, s1);
        }
        121 => {
            let s1: u128 = w & 0x7f;
            write(b, STEPI, s1);
        }
        122 => {
            let s1: u128 = w & 0x7f;
            write(b, STEPJ, s1);
        }
        123 => {
            let s1: u128 = w & 0xff;
            write(b, PAGE, s1);
        }
        124 => {
            let s1: u128 = w & 0x1ff;
            write(b, MODI, s1);
        }
        125 => {
            let s1: u128 = w & 0x1ff;
            write(b, MODJ, s1);
        }
        126 => {
            let s1: u128 = (w >> 1) & 0x3;
            write(b, PCMHI, s1);
        }
        127 => {
            let s2: u128 = w & 0x3;
            write(b, PS0, s2);
            let s3: u128 = (w >> 2) & 0x3;
            write(b, PS1, s3);
        }
        129 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).stack_bus(s1, 0x0u128);
        }
        130 => {
            let s1: u128 = (w >> 1) & 0x3;
            alu::State::new(b).stack_ext(s1, 0x0u128);
        }
        131 => {
            let s1: u128 = w & 0xf;
            alu::State::new(b).stack_status(s1, 0x0u128);
        }
        132 => {
            alu::State::new(b).stack_special(0x0u128, 0x0u128);
        }
        133 => {
            let s1: u128 = (w >> 1) & 0x1;
            alu::State::new(b).stack_product(s1, 0x0u128);
        }
        134 => {
            alu::State::new(b).stack_special(0x1u128, 0x0u128);
        }
        135 => {
            alu::State::new(b).stack_special(0x2u128, 0x0u128);
        }
        136 => {
            alu::State::new(b).stack_special(0x3u128, 0x0u128);
        }
        137 => {
            alu::State::new(b).stack_special(0x4u128, 0x0u128);
        }
        138 => {
            alu::State::new(b).stack_special(0x5u128, 0x0u128);
        }
        139 => {
            let s4: u128 = (w >> 6) & 0x3;
            alu::State::new(b).stack_acc(s4, 0x0u128);
        }
        140 => {
            let s3: u128 = (w >> 1) & 0x3;
            alu::State::new(b).stack_acc(s3, 0x0u128);
        }
        141 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).stack_bus(s1, 0x1u128);
        }
        142 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).stack_ext(s1, 0x1u128);
        }
        143 => {
            let s1: u128 = (w >> 8) & 0xf;
            alu::State::new(b).stack_status(s1, 0x1u128);
        }
        144 => {
            let s1: u128 = (w >> 5) & 0x1;
            let s3: u128 = (0x3u128 << 1) | s1;
            alu::State::new(b).stack_special(s3, 0x1u128);
        }
        145 => {
            alu::State::new(b).stack_special(0x0u128, 0x1u128);
        }
        146 => {
            let s1: u128 = w & 0x1;
            alu::State::new(b).stack_product(s1, 0x1u128);
        }
        147 => {
            alu::State::new(b).stack_special(0x1u128, 0x1u128);
        }
        148 => {
            alu::State::new(b).stack_special(0x2u128, 0x1u128);
        }
        149 => {
            alu::State::new(b).stack_special(0x3u128, 0x1u128);
        }
        150 => {
            alu::State::new(b).stack_special(0x4u128, 0x1u128);
        }
        151 => {
            alu::State::new(b).stack_special(0x5u128, 0x1u128);
        }
        152 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).stack_acc(s1, 0x1u128);
        }
        153 => {
            let s1: u128 = w & 0xff;
            alu::State::new(b).repeat_one(0x0u128, s1);
        }
        154 => {
            let s2: u128 = w & 0xff;
            alu::State::new(b).repeat_one(0x1u128, s2);
        }
        155 => {
            alu::State::new(b).repeat_one(0x2u128, 0x0u128);
        }
        156 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 5) & 0x3;
            let s3: u128 = w & 0xf;
            alu::State::new(b).shift_cond(s1, s2, s3);
        }
        157 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 7) & 0x3;
            let s3: u128 = w & 0x3f;
            alu::State::new(b).shift_imm(s1, s2, s3);
        }
        158 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 8) & 0x3;
            alu::State::new(b).test_index(s1, s2, 0x0u128);
        }
        159 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = w & 0x3;
            let s4: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).test_index(s2, s3, s4);
        }
        160 => {
            let s1: u128 = (w >> 8) & 0xf;
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let s6: u128 = s1;
            let v7 = b.konst(Width::new(16), 0x0);
            let v8 = b.concat(v7, v5);
            let s9: i128 = s6 as i128;
            let v10 = b.konst(Width::new(128), (s9) as u128);
            let v11 = b.extract(v10, 0, Width::new(32));
            let v12 = b.bin(BinOp::LShr, v8, v11);
            let v13 = b.get(FLAGS);
            let v14 = b.extract(v13, 1, Width::new(15));
            let v15 = b.extract(v12, 0, Width::new(1));
            let v16 = b.concat(v14, v15);
            b.set(FLAGS, v16);
        }
        161 => {
            let s1: u128 = (w >> 8) & 0xf;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let s6: u128 = s1;
            let v7 = b.konst(Width::new(16), 0x0);
            let v8 = b.concat(v7, v5);
            let s9: i128 = s6 as i128;
            let v10 = b.konst(Width::new(128), (s9) as u128);
            let v11 = b.extract(v10, 0, Width::new(32));
            let v12 = b.bin(BinOp::LShr, v8, v11);
            let v13 = b.get(FLAGS);
            let v14 = b.extract(v13, 1, Width::new(15));
            let v15 = b.extract(v12, 0, Width::new(1));
            let v16 = b.concat(v14, v15);
            b.set(FLAGS, v16);
        }
        162 if w & 0xf0ff == 0x9000 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x0u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9001 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x1u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9002 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x2u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9003 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x3u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9004 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x4u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9005 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x5u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9006 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x6u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9007 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x7u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9008 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x8u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9009 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x9u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x900a => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0xau128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x900b => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0xbu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x900c => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0xcu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x900d => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0xdu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x900e => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0xeu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x900f => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0xfu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9010 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x10u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9011 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x11u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9012 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x12u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9013 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x13u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9014 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x14u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9015 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x15u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9016 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x16u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9017 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x17u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9019 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x19u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x901a => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x1au128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x901b => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x1bu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x901c => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x1cu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x901d => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x1du128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x901e => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x1eu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x901f => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x1fu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        163 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x28u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        165 => {
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = w & 0x3;
            let v4 = b.get(alu::ACC[s2 as usize]);
            let v5 = b.get(alu::ACC[s3 as usize]);
            let v6 = b.bin(BinOp::And, v4, v5);
            let v7 = b.get(FLAGS);
            let v8 = b.konst(Width::new(64), 0x0);
            let v9 = b.cmp(CmpOp::Eq, v6, v8);
            let v10 = b.extract(v6, 0, Width::new(32));
            let v11 = b.sext(v10, Width::new(64));
            let v12 = b.cmp(CmpOp::Ne, v6, v11);
            let v13 = b.not(v12);
            let v14 = b.extract(v6, 31, Width::new(1));
            let v15 = b.extract(v6, 30, Width::new(1));
            let v16 = b.cmp(CmpOp::Ne, v14, v15);
            let v17 = b.and(v13, v16);
            let v18 = b.or(v9, v17);
            let v19 = b.extract(v7, 6, Width::new(10));
            let v21 = b.konst(Width::new(1), 0x1);
            let v22 = b.konst(Width::new(1), 0x0);
            let v23 = b.select(v12, v21, v22);
            let v24 = b.extract(v7, 3, Width::new(2));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.konst(Width::new(1), 0x0);
            let v28 = b.select(v18, v26, v27);
            let v29 = b.extract(v6, 39, Width::new(1));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.konst(Width::new(1), 0x0);
            let v33 = b.select(v9, v31, v32);
            let v34 = b.concat(v29, v33);
            let v35 = b.concat(v28, v34);
            let v36 = b.concat(v24, v35);
            let v37 = b.concat(v23, v36);
            let v38 = b.concat(v19, v37);
            b.set(FLAGS, v38);
            let s39: u128 = (w >> 12) & 0x3;
            b.set(alu::ACC[s39 as usize], v6);
        }
        166 => {
            write(b, IE, 0x0u128);
        }
        167 => {
            write(b, IE, 0x1u128);
        }
        168 => {
            let s1: u128 = w & 0x1;
            let s2: u128 = (0x11u128 << 1) | s1;
            alu::State::new(b).exp_reg(s2, 0x0u128);
        }
        169 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1;
            let s3: u128 = (0x11u128 << 1) | s2;
            let s4: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).exp_reg(s3, s4);
        }
        170 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).exp_step(s2, s1, 0x0u128);
        }
        171 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let s4: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).exp_step(s3, s2, s4);
        }
        172 => {
            let s2: u128 = w & 0x3f;
            alu::State::new(b).exp_reg(s2, 0x0u128);
        }
        173 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s3: u128 = w & 0x3f;
            let s4: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).exp_reg(s3, s4);
        }
        174 => {
            alu::State::new(b).exp_reg(0x20u128, 0x0u128);
        }
        175 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).exp_reg(0x20u128, s2);
        }
        176 => {
            let s2: u128 = w & 0x7;
            let s3: u128 = (w >> 3) & 0x7;
            alu::State::new(b).adjust(s2, s3, 0x0u128);
        }
        177 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            let s3: u128 = s1;
            alu::State::new(b).adjust(s2, s3, 0x1u128);
        }
        178 => {
            let s1: u128 = w & 0x7;
            alu::State::new(b).adjust(s1, 0x4u128, 0x0u128);
        }
        179 => {
            let s1: u128 = w & 0x7;
            alu::State::new(b).adjust(s1, 0x4u128, 0x1u128);
        }
        180 => {
            let s1: u128 = w & 0x7;
            alu::State::new(b).adjust(s1, 0x5u128, 0x0u128);
        }
        181 => {
            let s1: u128 = w & 0x7;
            alu::State::new(b).adjust(s1, 0x5u128, 0x1u128);
        }
        182 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 5) & 0x3;
            let s3: u128 = w & 0x3;
            alu::State::new(b).adjust_pair(s1, s3, s2, 0x0u128);
        }
        183 => {
            let s1: u128 = (w >> 5) & 0x3;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = (w >> 1) & 0x3;
            alu::State::new(b).adjust_pair(s1, s3, s2, 0x1u128);
        }
        184 => {
            let s1: u128 = (w >> 8) & 0x3;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x3;
            alu::State::new(b).adjust_pair(s1, s3, s2, 0x2u128);
        }
        185 => {
            let s1: u128 = (w >> 5) & 0x3;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = (w >> 1) & 0x3;
            alu::State::new(b).adjust_pair(s1, s3, s2, 0x3u128);
        }
        186 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 5) & 0x3;
            alu::State::new(b).mov_acc(s1, s2);
        }
        188 => {
            let s1: u128 = (w >> 10) & 0x3;
            alu::State::new(b).move_low(s1, 0x0u128);
        }
        189 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).move_low(s1, 0x1u128);
        }
        190 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).move_low(s1, 0x2u128);
        }
        191 => {
            let s1: u128 = (w >> 9) & 0x7;
            let s2: u128 = w & 0xff;
            alu::State::new(b).store_page(s1, s2, 0x0u128);
        }
        194 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            alu::State::new(b).store_low(s1, s3, 0x1u128);
        }
        196 => {
            let s1: u128 = (w >> 11) & 0x3;
            let s2: u128 = w & 0xff;
            let s3: u128 = s1;
            alu::State::new(b).load_page(s2, s3, 0x0u128);
        }
        197 => {
            let s1: u128 = (w >> 10) & 0x7;
            let s2: u128 = w & 0xff;
            alu::State::new(b).load_page(s2, s1, 0x1u128);
        }
        198 => {
            let s1: u128 = (w >> 12) & 0x1;
            let s2: u128 = w & 0xff;
            let s3: u128 = s1;
            alu::State::new(b).load_page(s2, s3, 0x2u128);
        }
        199 => {
            let s1: u128 = (w >> 10) & 0x7;
            let s2: u128 = w & 0xff;
            alu::State::new(b).load_page(s2, s1, 0x3u128);
        }
        200 => {
            let s1: u128 = w & 0xff;
            let v2 = b.get(PAGE);
            let v3 = paged(b, v2, s1);
            let v4 = data_read(b, v3);
            b.set(SV, v4);
        }
        202 => {
            let s1: u128 = (w >> 5) & 0x3;
            alu::State::new(b).move_special(s1, 0x0u128);
        }
        205 => {
            let s1: u128 = w & 0x1f;
            let s2: u128 = s1;
            alu::State::new(b).load_immediate(s2, 0x0u128, 0x2u128);
        }
        206 => {
            let s1: u128 = (w >> 12) & 0x1;
            let s2: u128 = w & 0xff;
            let s3: u128 = rt::sext(s2, 8, 16);
            let s4: u128 = s1;
            alu::State::new(b).load_immediate(s3, s4, 0x3u128);
        }
        207 => {
            let s1: u128 = w & 0xff;
            let s2: u128 = rt::sext(s1, 8, 16);
            write(b, EXT0, s2);
        }
        208 => {
            let s1: u128 = w & 0xff;
            let s2: u128 = rt::sext(s1, 8, 16);
            write(b, EXT1, s2);
        }
        209 => {
            let s1: u128 = w & 0xff;
            let s2: u128 = rt::sext(s1, 8, 16);
            write(b, EXT2, s2);
        }
        210 => {
            let s1: u128 = w & 0xff;
            let s2: u128 = rt::sext(s1, 8, 16);
            write(b, EXT3, s2);
        }
        211 => {
            let s1: u128 = (w >> 10) & 0x7;
            let s2: u128 = w & 0xff;
            let s3: u128 = rt::sext(s2, 8, 16);
            let s4: u128 = s1;
            alu::State::new(b).load_immediate(s3, s4, 0x4u128);
        }
        212 => {
            let s1: u128 = w & 0xff;
            let s2: u128 = rt::sext(s1, 8, 16);
            write(b, SV, s2);
        }
        213 => {
            let s1: u128 = (w >> 12) & 0x1;
            let s2: u128 = w & 0xff;
            let s3: u128 = s2;
            let s4: u128 = s1;
            alu::State::new(b).load_immediate(s3, s4, 0x5u128);
        }
        215 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            alu::State::new(b).load_ax(s3, s1, 0x1u128);
        }
        216 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let s4: u128 = s1;
            alu::State::new(b).step_move(s3, s2, s4, 0x0u128);
        }
        217 => {
            let s1: u128 = (w >> 5) & 0x1f;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            alu::State::new(b).step_move(s3, s2, s1, 0x1u128);
        }
        218 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).special_bus(s1, 0x0u128);
        }
        219 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).special_bus(s1, 0x1u128);
        }
        220 => {
            let s1: u128 = (w >> 9) & 0x7;
            let s2: u128 = w & 0xff;
            alu::State::new(b).store_page(s1, s2, 0x1u128);
        }
        221 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).special_bus(s1, 0x2u128);
        }
        222 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).special_bus(s1, 0x3u128);
        }
        223 if w & 0xffe0 == 0x1800 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x0u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1820 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x1u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1840 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x2u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1860 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x3u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1880 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x4u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x18a0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x5u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x18c0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x6u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x18e0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x7u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1900 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x8u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1920 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x9u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1940 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0xau128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1960 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0xbu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1980 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0xcu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x19a0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0xdu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x19c0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0xeu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x19e0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0xfu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1a00 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x10u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1a20 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x11u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1a40 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x12u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1a60 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x13u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1a80 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x14u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1aa0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x15u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1ac0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x16u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1ae0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x17u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1b40 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x1au128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1b60 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x1bu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1b80 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x1cu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1ba0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x1du128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1bc0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x1eu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1be0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x1fu128, 0x2u128);
        }
        224 => {
            let s1: u128 = (w >> 5) & 0x1;
            let s2: u128 = w & 0x1f;
            alu::State::new(b).reg_to_b(s2, s1);
        }
        225 if w & 0xfc1f == 0x5800 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x0u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5801 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x1u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5802 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x2u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5803 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x3u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5804 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x4u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5805 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x5u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5806 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x6u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5807 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x7u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5808 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x8u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5809 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x9u128, s1, next);
        }
        225 if w & 0xfc1f == 0x580a => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0xau128, s1, next);
        }
        225 if w & 0xfc1f == 0x580b => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0xbu128, s1, next);
        }
        225 if w & 0xfc1f == 0x580c => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0xcu128, s1, next);
        }
        225 if w & 0xfc1f == 0x580d => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0xdu128, s1, next);
        }
        225 if w & 0xfc1f == 0x580e => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0xeu128, s1, next);
        }
        225 if w & 0xfc1f == 0x580f => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0xfu128, s1, next);
        }
        225 if w & 0xfc1f == 0x5810 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x10u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5811 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x11u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5812 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x12u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5813 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x13u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5814 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x14u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5815 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x15u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5816 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x16u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5817 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x17u128, s1, next);
        }
        225 if w & 0xfc1f == 0x581a => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x1au128, s1, next);
        }
        225 if w & 0xfc1f == 0x581b => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x1bu128, s1, next);
        }
        225 if w & 0xfc1f == 0x581c => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x1cu128, s1, next);
        }
        225 if w & 0xfc1f == 0x581d => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x1du128, s1, next);
        }
        225 if w & 0xfc1f == 0x581e => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x1eu128, s1, next);
        }
        225 if w & 0xfc1f == 0x581f => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x1fu128, s1, next);
        }
        226 => {
            let s1: u128 = (w >> 5) & 0x3;
            alu::State::new(b).move_special(s1, 0x1u128);
        }
        227 => {
            let s1: u128 = w & 0xff;
            let v2 = b.get(PAGE);
            let v3 = paged(b, v2, s1);
            let v4 = b.get(SV);
            data_write(b, v3, v4);
        }
        228 => {
            let s1: u128 = (w >> 5) & 0x3;
            alu::State::new(b).move_special(s1, 0x2u128);
        }
        229 => {
            let s1: u128 = (w >> 4) & 0x3;
            alu::State::new(b).move_special(s1, 0x3u128);
        }
        230 => {
            let s1: u128 = (w >> 10) & 0x3;
            alu::State::new(b).move_special(s1, 0x4u128);
        }
        237 => {
            let s1: u128 = w & 0xf;
            write(b, PRPAGE, s1);
        }
        238 => {
            let s1: u128 = (w >> 5) & 0x3;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = w & 0x3;
            alu::State::new(b).program_store(s4, s2, s3, s1);
        }
        239 => {
            let s1: u128 = (w >> 5) & 0x1;
            let s2: u128 = w & 0x1f;
            alu::State::new(b).program_load(s1, s2, 0x0u128);
        }
        240 => {
            let s1: u128 = (w >> 5) & 0x1;
            let s2: u128 = w & 0x1f;
            alu::State::new(b).program_load(s1, s2, 0x1u128);
        }
        241 => {
            let s1: u128 = (w >> 7) & 0x3;
            let s2: u128 = (w >> 5) & 0x3;
            let s3: u128 = (w >> 3) & 0x3;
            let s4: u128 = w & 0x7;
            alu::State::new(b).program_copy(s4, s3, s2, s1);
        }
        242 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).program_jump(s2, 0x1u128, next);
        }
        243 => {
            alu::State::new(b).fixed_copy(0x0u128);
        }
        244 => {
            alu::State::new(b).fixed_copy(0x1u128);
        }
        245 => {
            alu::State::new(b).fixed_copy(0x2u128);
        }
        246 => {
            alu::State::new(b).fixed_copy(0x3u128);
        }
        247 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).move_low(s1, 0x3u128);
        }
        248 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).move_low(s1, 0x4u128);
        }
        249 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).low_status(s1, s2, 0x0u128);
        }
        250 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).low_status(s1, s2, 0x1u128);
        }
        251 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).move_special(s1, 0x5u128);
        }
        252 => {
            let s1: u128 = (w >> 10) & 0x3;
            alu::State::new(b).move_special(s1, 0x6u128);
        }
        253 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).low_status(s1, s2, 0x2u128);
        }
        254 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).low_status(s1, s2, 0x3u128);
        }
        255 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            alu::State::new(b).status_memory(s1, s2, 0x0u128, 0x0u128);
        }
        256 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = w & 0x7;
            alu::State::new(b).status_memory(s1, s2, s3, 0x1u128);
        }
        257 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = w & 0x7;
            alu::State::new(b).status_memory(s1, s2, s3, 0x2u128);
        }
        258 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            alu::State::new(b).status_memory(s1, s2, 0x0u128, 0x3u128);
        }
        259 => {
            let s1: u128 = (w >> 8) & 0x7;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            alu::State::new(b).status_memory(s2, s3, s1, 0x4u128);
        }
        260 => {
            let s1: u128 = (w >> 8) & 0x7;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            alu::State::new(b).status_memory(s2, s3, s1, 0x5u128);
        }
        265 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).program_jump(s2, 0x0u128, next);
        }
        266 => {
            let s2: u128 = (w >> 8) & 0x3;
            alu::State::new(b).program_jump(s2, 0x0u128, next);
        }
        267 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = s1;
            alu::State::new(b).move_special(s2, 0x7u128);
        }
        268 => {
            alu::State::new(b).fixed_copy(0x4u128);
        }
        269 => {
            let s1: u128 = w & 0x1;
            let s2: u128 = s1;
            alu::State::new(b).move_special(s2, 0x8u128);
        }
        270 => {
            alu::State::new(b).fixed_copy(0x5u128);
        }
        271 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).special_bus(s1, 0x4u128);
        }
        272 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).move_product(s1, 0x0u128);
        }
        273 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).move_product(s1, 0x1u128);
        }
        274 => {
            let s1: u128 = (w >> 8) & 0x3;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = s3;
            alu::State::new(b).wide_move(s4, s1, s2, 0x0u128);
        }
        275 => {
            let s1: u128 = (w >> 8) & 0x3;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = s3;
            alu::State::new(b).wide_move(s4, s1, s2, 0x1u128);
        }
        276 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 5) & 0x3;
            let s3: u128 = w & 0x1;
            let s4: u128 = s3;
            alu::State::new(b).wide_move(s4, s1, s2, 0x2u128);
        }
        277 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = w & 0x3;
            alu::State::new(b).wide_move(s1, s2, s3, 0x3u128);
        }
        278 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = w & 0x3;
            alu::State::new(b).wide_move(s1, s2, s3, 0x4u128);
        }
        279 => {
            let s2: u128 = (w >> 8) & 0x3;
            alu::State::new(b).move_special(s2, 0x9u128);
        }
        280 => {
            alu::State::new(b).fixed_copy(0x6u128);
        }
        281 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).special_bus(s1, 0x5u128);
        }
        282 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).special_bus(s1, 0x6u128);
        }
        283 => {
            let v4 = b.get(SP);
            let v5 = data_read(b, v4);
            b.set(R6, v5);
        }
        284 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x0u128, 0x3u128);
        }
        285 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x0u128, 0x4u128);
        }
        286 => {
            let s1: u128 = (w >> 11) & 0x3;
            let s2: u128 = w & 0xff;
            alu::State::new(b).move_shift(s2, s1, 0x0u128, 0x0u128);
        }
        287 => {
            let s1: u128 = (w >> 5) & 0x3;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let s4: u128 = (s3 << 2) | s2;
            let s5: u128 = s4;
            alu::State::new(b).move_shift(s5, s1, 0x0u128, 0x1u128);
        }
        288 => {
            let s1: u128 = (w >> 5) & 0x3;
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            alu::State::new(b).move_shift(s3, s1, 0x0u128, 0x2u128);
        }
        289 => {
            let s2: u128 = w & 0x3;
            alu::State::new(b).move_shift(0x0u128, s2, 0x0u128, 0x3u128);
        }
        290 => {
            let s1: u128 = (w >> 9) & 0x7;
            let s2: u128 = (w >> 5) & 0x3;
            let s3: u128 = w & 0x1f;
            let s4: u128 = s1;
            alu::State::new(b).move_shift(s4, s2, s3, 0x4u128);
        }
        291 => {
            let s1: u128 = (w >> 6) & 0x1;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = w & 0x3;
            alu::State::new(b).high_y(s1, s2, s3);
        }
        292 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_move(s1, s2, s4, s3, 0x0u128);
        }
        293 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_move(s1, s2, s4, s3, 0x1u128);
        }
        294 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 9) & 0x1;
            let s3: u128 = (w >> 8) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_move(s1, s2, s4, s3, 0x2u128);
        }
        295 => {
            let s1: u128 = (w >> 5) & 0x1;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_move(s2, s1, s4, s3, 0x3u128);
        }
        296 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).high_pair(s1, s2, s3, s4);
        }
        297 => {
            let s1: u128 = (w >> 8) & 0x3;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 2) & 0x3;
            let s4: u128 = w & 0x3;
            alu::State::new(b).exchange(s2, s1, s4, s3, 0x0u128);
        }
        298 => {
            let s1: u128 = (w >> 6) & 0x1;
            let s2: u128 = (w >> 4) & 0x3;
            let s3: u128 = (w >> 2) & 0x3;
            let s4: u128 = w & 0x3;
            alu::State::new(b).exchange(s1, s2, s4, s3, 0x1u128);
        }
        299 => {
            let s1: u128 = (w >> 6) & 0x1;
            let s2: u128 = (w >> 4) & 0x3;
            let s3: u128 = (w >> 2) & 0x3;
            let s4: u128 = w & 0x3;
            alu::State::new(b).exchange(s1, s2, s4, s3, 0x2u128);
        }
        300 => {
            let s1: u128 = (w >> 6) & 0x1;
            let s2: u128 = (w >> 4) & 0x3;
            let s3: u128 = (w >> 2) & 0x3;
            let s4: u128 = w & 0x3;
            alu::State::new(b).exchange(s1, s2, s4, s3, 0x3u128);
        }
        301 => {
            let s1: u128 = (w >> 8) & 0x3;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x3;
            let s4: u128 = (s2 << 2) | s3;
            let s5: u128 = s4;
            alu::State::new(b).rounded(s5, s1, 0x0u128);
        }
        302 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let s4: u128 = (s3 << 2) | s2;
            let s5: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).rounded(s4, s5, 0x1u128);
        }
        303 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1f;
            let s3: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).rounded(s2, s3, 0x2u128);
        }
        304 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            let s3: u128 = s1;
            let s4: u128 = (0x1u128 << 1) | s2;
            alu::State::new(b).rounded(s3, s4, 0x3u128);
        }
        305 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).rounded(0x0u128, s2, 0x4u128);
        }
        306 => {
            let s1: u128 = (w >> 5) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            alu::State::new(b).limit(s1, s2);
        }
        307 => {
            write(b, VTR0, 0x0u128);
        }
        308 => {
            write(b, VTR1, 0x0u128);
        }
        309 => {
            write(b, VTR0, 0x0u128);
            write(b, VTR1, 0x0u128);
        }
        310 => {
            let s1: u128 = w & 0x1;
            alu::State::new(b).vtr_move(s1, 0x0u128);
        }
        311 => {
            let s1: u128 = w & 0x1;
            alu::State::new(b).vtr_move(s1, 0x1u128);
        }
        312 => {
            let s1: u128 = (w >> 4) & 0x1;
            alu::State::new(b).vtr_move(s1, 0x2u128);
        }
        313 => {
            alu::State::new(b).vtr_move(0x0u128, 0x3u128);
        }
        314 => {
            write(b, P0, 0x0u128);
            write(b, PE0, 0x0u128);
        }
        315 => {
            write(b, P1, 0x0u128);
            write(b, PE1, 0x0u128);
        }
        316 => {
            write(b, P0, 0x0u128);
            write(b, PE0, 0x0u128);
            write(b, P1, 0x0u128);
            write(b, PE1, 0x0u128);
        }
        317 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x0u128);
        }
        318 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x1u128);
        }
        319 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x2u128);
        }
        320 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x3u128);
        }
        321 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x4u128);
        }
        322 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x5u128);
        }
        323 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = w & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x6u128);
        }
        324 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = w & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x7u128);
        }
        325 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            alu::State::new(b).div_step(s2, s1);
        }
        326 => {
            let s1: u128 = (w >> 2) & 0x3;
            let s2: u128 = w & 0x3;
            alu::State::new(b).square(s1, s2);
        }
        327 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = w & 0x3;
            alu::State::new(b).square_mem(s1, s2, s3);
        }
        328 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = w & 0x3;
            alu::State::new(b).square_mix(s1, s2);
        }
        329 => {
            let s2: u128 = w & 0x1;
            let s3: u128 = (w >> 1) & 0x3;
            let s4: u128 = s2;
            alu::State::new(b).compare(s3, s4);
        }
        330 => {
            alu::State::new(b).compare(0x0u128, 0x1u128);
        }
        331 => {
            alu::State::new(b).compare(0x1u128, 0x0u128);
        }
        332 => {
            let s1: u128 = (w >> 10) & 0x1;
            let s3: u128 = s1;
            let s4: u128 = w & 0x3;
            alu::State::new(b).compare(s3, s4);
        }
        333 => {
            let s1: u128 = (w >> 4) & 0x1;
            alu::State::new(b).compare_prod(s1);
        }
        334 => {
            let s1: u128 = (w >> 8) & 0x1;
            alu::State::new(b).vtr_counter(s1, 0x0u128);
        }
        335 => {
            let s1: u128 = w & 0x1;
            alu::State::new(b).vtr_counter(s1, 0x1u128);
        }
        336 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            alu::State::new(b).vtr_select(s1, s2, 0x0u128);
        }
        337 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1;
            alu::State::new(b).vtr_select(s1, s2, 0x1u128);
        }
        338 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s2, s1, s3, s4, 0x0u128);
        }
        339 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s2, s1, s3, s4, 0x1u128);
        }
        340 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s1, s2, s3, s4, 0x2u128);
        }
        341 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s1, s2, s3, s4, 0x3u128);
        }
        342 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s2, s1, s3, s4, 0x4u128);
        }
        343 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s2, s1, s3, s4, 0x5u128);
        }
        344 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s1, s2, s3, s4, 0x6u128);
        }
        345 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s1, s2, s3, s4, 0x7u128);
        }
        346 => {
            let s1: u128 = (w >> 6) & 0x1;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = w & 0x1;
            alu::State::new(b).vtr_pair(s1, s2, s3, s5, s4, 0x0u128);
        }
        347 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = w & 0x1;
            alu::State::new(b).vtr_pair(s1, s2, s3, s5, s4, 0x1u128);
        }
        348 => {
            let s1: u128 = (w >> 11) & 0x1;
            let s2: u128 = (w >> 10) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = w & 0x1;
            alu::State::new(b).vtr_pair(s1, s2, s3, s5, s4, 0x2u128);
        }
        349 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = w & 0x1;
            alu::State::new(b).vtr_pair(s1, s2, s3, s5, s4, 0x3u128);
        }
        350 => {
            let s2: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 3) & 0x3;
            let s5: u128 = s2;
            let s6: u128 = w & 0x3;
            alu::State::new(b).load_app(s4, s5, s6, 0x6u128);
        }
        351 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s1;
            let s5: u128 = (0x1u128 << 1) | s2;
            let s6: u128 = s3;
            alu::State::new(b).load_app(s4, s5, s6, 0x6u128);
        }
        352 => {
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = w & 0x1;
            let s4: u128 = (w >> 3) & 0x3;
            let s5: u128 = s2;
            let s6: u128 = s3;
            alu::State::new(b).load_app(s4, s5, s6, 0x7u128);
        }
        353 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s1;
            let s5: u128 = (0x1u128 << 1) | s2;
            let s6: u128 = s3;
            alu::State::new(b).load_app(s4, s5, s6, 0x7u128);
        }
        354 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            let s3: u128 = s1;
            let s4: u128 = s2;
            alu::State::new(b).load_app(s3, s4, 0x0u128, 0x16u128);
        }
        355 => {
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 8) & 0x3;
            let s4: u128 = s2;
            alu::State::new(b).load_app(s3, s4, 0x1u128, 0x16u128);
        }
        356 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s1;
            let s5: u128 = (0x1u128 << 1) | s2;
            let s6: u128 = s3;
            alu::State::new(b).load_app(s4, s5, s6, 0x16u128);
        }
        357 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            let s3: u128 = s1;
            let s4: u128 = s2;
            alu::State::new(b).load_app(s3, s4, 0x0u128, 0x17u128);
        }
        358 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            let s3: u128 = s1;
            let s4: u128 = s2;
            alu::State::new(b).load_app(s3, s4, 0x1u128, 0x17u128);
        }
        359 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s1;
            let s5: u128 = (0x1u128 << 1) | s2;
            let s6: u128 = s3;
            alu::State::new(b).load_app(s4, s5, s6, 0x17u128);
        }
        360 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1;
            alu::State::new(b).search_a(s2, s1);
        }
        361 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = w & 0x1;
            alu::State::new(b).search_ab(s1, s2, s3);
        }
        362 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).search_mem(s2, s4, s3, s1);
        }
        363 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma(s2, 0x3d0u128);
        }
        364 => {
            let s2: u128 = (w >> 5) & 0x3;
            alu::State::new(b).mma(s2, 0x3d0u128);
        }
        365 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).mma(s1, 0x3c0u128);
        }
        366 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x3c1u128);
        }
        367 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x3e1u128);
        }
        368 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x3d5u128);
        }
        369 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x3f5u128);
        }
        370 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).mma(s1, 0x3e9u128);
        }
        371 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).mma(s1, 0x3d1u128);
        }
        372 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma(s2, 0x1d0u128);
        }
        373 => {
            let s2: u128 = (w >> 5) & 0x3;
            alu::State::new(b).mma(s2, 0x1d0u128);
        }
        374 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).mma(s1, 0x1c0u128);
        }
        375 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x1c1u128);
        }
        376 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x1e1u128);
        }
        377 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x1d5u128);
        }
        378 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x1f5u128);
        }
        379 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).mma(s1, 0x1e9u128);
        }
        380 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).mma(s1, 0x1d1u128);
        }
        381 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2b5u128);
        }
        382 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1b5u128);
        }
        383 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2bdu128);
        }
        384 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1bdu128);
        }
        385 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2a1u128);
        }
        386 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1a1u128);
        }
        387 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2a9u128);
        }
        388 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1a9u128);
        }
        389 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2d5u128);
        }
        390 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1d5u128);
        }
        391 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2f5u128);
        }
        392 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1f5u128);
        }
        393 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2c1u128);
        }
        394 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1c1u128);
        }
        395 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2e1u128);
        }
        396 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1e1u128);
        }
        397 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s1;
            let s6: u128 = s3;
            let s7: u128 = s2;
            let s8: u128 = (0x1u128 << 1) | s4;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0x9e1u128);
        }
        398 => {
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = (w >> 3) & 0x3;
            let s6: u128 = s3;
            let s7: u128 = s2;
            let s8: u128 = (0x1u128 << 1) | s4;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0x5e1u128);
        }
        399 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s1;
            let s6: u128 = s3;
            let s7: u128 = s2;
            let s8: u128 = (0x1u128 << 1) | s4;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0xde1u128);
        }
        400 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = (w >> 2) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0xbc1u128);
        }
        401 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = (w >> 2) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0x7c1u128);
        }
        402 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = (w >> 2) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0xfc1u128);
        }
        403 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = (w >> 2) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0xbe1u128);
        }
        404 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = (w >> 2) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0x7e1u128);
        }
        405 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = (w >> 2) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0xfe1u128);
        }
        406 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3d1u128);
        }
        407 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3f1u128);
        }
        408 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3c0u128);
        }
        409 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3e0u128);
        }
        410 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 9) & 0x1;
            let s3: u128 = (w >> 8) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s4;
            let s6: u128 = s3;
            let s7: u128 = s2;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3e1u128);
        }
        411 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3f5u128);
        }
        412 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3d0u128);
        }
        413 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3f0u128);
        }
        414 => {
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (w >> 4) & 0x3;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0x3c2u128);
        }
        415 => {
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (w >> 4) & 0x3;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0x3c3u128);
        }
        416 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 4) & 0x3;
            let s3: u128 = (w >> 2) & 0x3;
            let s4: u128 = w & 0x3;
            alu::State::new(b).mma_pair(s2, s4, s3, s1, 0x3c1u128);
        }
        417 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 4) & 0x3;
            let s3: u128 = (w >> 2) & 0x3;
            let s4: u128 = w & 0x3;
            alu::State::new(b).mma_pair(s2, s4, s3, s1, 0x3d5u128);
        }
        418 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s3: u128 = w & 0x1;
            let s4: u128 = (w >> 1) & 0x3;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3d5u128, 0x0u128);
        }
        419 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = (w >> 1) & 0x1;
            let s3: u128 = w & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3c1u128, 0x0u128);
        }
        420 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3d5u128, 0x1u128);
        }
        421 => {
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3c1u128, 0x1u128);
        }
        422 => {
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (w >> 4) & 0x3;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x1d5u128, 0x2u128);
        }
        423 => {
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (w >> 4) & 0x3;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x1f5u128, 0x2u128);
        }
        424 => {
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (w >> 4) & 0x3;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x1c1u128, 0x2u128);
        }
        425 => {
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (w >> 4) & 0x3;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x1e1u128, 0x2u128);
        }
        426 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3d5u128, 0x2u128);
        }
        427 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x2d5u128, 0x2u128);
        }
        428 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3f5u128, 0x2u128);
        }
        429 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x2f5u128, 0x2u128);
        }
        430 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3c1u128, 0x2u128);
        }
        431 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x2c1u128, 0x2u128);
        }
        432 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3e1u128, 0x2u128);
        }
        433 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x2e1u128, 0x2u128);
        }
        434 => {
            let s1: u128 = (w >> 6) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = w & 0x1;
            let s6: u128 = s4;
            let s7: u128 = s5;
            alu::State::new(b).mma_store(s1, s3, s6, s7, s2, 0x3c1u128);
        }
        435 => {
            let s1: u128 = (w >> 6) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = w & 0x1;
            let s6: u128 = s4;
            let s7: u128 = s5;
            alu::State::new(b).mma_store(s1, s3, s6, s7, s2, 0x3d1u128);
        }
        436 => {
            let s1: u128 = (w >> 10) & 0x1;
            let s2: u128 = (w >> 9) & 0x1;
            let s3: u128 = (w >> 8) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = (w >> 2) & 0x1;
            let s6: u128 = s4;
            let s7: u128 = s5;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_store(s2, s3, s6, s7, s8, 0x3d2u128);
        }
        437 => {
            let s1: u128 = (w >> 10) & 0x1;
            let s2: u128 = (w >> 9) & 0x1;
            let s3: u128 = (w >> 8) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = (w >> 2) & 0x1;
            let s6: u128 = s4;
            let s7: u128 = s5;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_store(s2, s3, s6, s7, s8, 0x3d3u128);
        }
        438 => {
            let s1: u128 = (w >> 10) & 0x1;
            let s2: u128 = (w >> 9) & 0x1;
            let s3: u128 = (w >> 8) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = (w >> 2) & 0x1;
            let s6: u128 = s4;
            let s7: u128 = s5;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_store(s2, s3, s6, s7, s8, 0x3c2u128);
        }
        439 => {
            let s1: u128 = (w >> 10) & 0x1;
            let s2: u128 = (w >> 9) & 0x1;
            let s3: u128 = (w >> 8) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = (w >> 2) & 0x1;
            let s6: u128 = s4;
            let s7: u128 = s5;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_store(s2, s3, s6, s7, s8, 0x3c3u128);
        }
        440 => {
            let s1: u128 = (w >> 7) & 0x3;
            let s2: u128 = (w >> 6) & 0x1;
            let s3: u128 = w & 0x1;
            let s4: u128 = s2;
            let s5: u128 = (0x1u128 << 1) | s3;
            alu::State::new(b).mma_counter(s1, s4, s5, 0x3d2u128);
        }
        441 => {
            let s1: u128 = (w >> 7) & 0x3;
            let s2: u128 = (w >> 6) & 0x1;
            let s3: u128 = w & 0x1;
            let s4: u128 = s2;
            let s5: u128 = (0x1u128 << 1) | s3;
            alu::State::new(b).mma_counter(s1, s4, s5, 0x3d3u128);
        }
        442 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 2) & 0x3;
            let s4: u128 = w & 0x3;
            alu::State::new(b).add_high(s3, s4, s2, s1);
        }
        23 if w & 0xfeff0000 == 0xd4f80000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let v3 = b.konst(Width::new(16), s2);
            let v4 = data_read(b, v3);
            let v5 = b.zext(v4, Width::new(64));
            let s6: u128 = (0x1u128 << 1) | s1;
            let v7 = b.get(alu::ACC[s6 as usize]);
            let v8 = b.bin(BinOp::Or, v7, v5);
            let v9 = b.get(FLAGS);
            let v10 = b.konst(Width::new(64), 0x0);
            let v11 = b.cmp(CmpOp::Eq, v8, v10);
            let v12 = b.extract(v8, 0, Width::new(32));
            let v13 = b.sext(v12, Width::new(64));
            let v14 = b.cmp(CmpOp::Ne, v8, v13);
            let v15 = b.not(v14);
            let v16 = b.extract(v8, 31, Width::new(1));
            let v17 = b.extract(v8, 30, Width::new(1));
            let v18 = b.cmp(CmpOp::Ne, v16, v17);
            let v19 = b.and(v15, v18);
            let v20 = b.or(v11, v19);
            let v21 = b.extract(v9, 6, Width::new(10));
            let v23 = b.konst(Width::new(1), 0x1);
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.select(v14, v23, v24);
            let v26 = b.extract(v9, 3, Width::new(2));
            let v28 = b.konst(Width::new(1), 0x1);
            let v29 = b.konst(Width::new(1), 0x0);
            let v30 = b.select(v20, v28, v29);
            let v31 = b.extract(v8, 39, Width::new(1));
            let v33 = b.konst(Width::new(1), 0x1);
            let v34 = b.konst(Width::new(1), 0x0);
            let v35 = b.select(v11, v33, v34);
            let v36 = b.concat(v31, v35);
            let v37 = b.concat(v30, v36);
            let v38 = b.concat(v26, v37);
            let v39 = b.concat(v25, v38);
            let v40 = b.concat(v21, v39);
            b.set(FLAGS, v40);
            b.set(alu::ACC[s6 as usize], v8);
        }
        23 if w & 0xfeff0000 == 0xd4f90000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let v3 = b.konst(Width::new(16), s2);
            let v4 = data_read(b, v3);
            let v5 = b.zext(v4, Width::new(64));
            let s6: u128 = (0x1u128 << 1) | s1;
            let v7 = b.get(alu::ACC[s6 as usize]);
            let v8 = b.bin(BinOp::And, v7, v5);
            let v9 = b.get(FLAGS);
            let v10 = b.konst(Width::new(64), 0x0);
            let v11 = b.cmp(CmpOp::Eq, v8, v10);
            let v12 = b.extract(v8, 0, Width::new(32));
            let v13 = b.sext(v12, Width::new(64));
            let v14 = b.cmp(CmpOp::Ne, v8, v13);
            let v15 = b.not(v14);
            let v16 = b.extract(v8, 31, Width::new(1));
            let v17 = b.extract(v8, 30, Width::new(1));
            let v18 = b.cmp(CmpOp::Ne, v16, v17);
            let v19 = b.and(v15, v18);
            let v20 = b.or(v11, v19);
            let v21 = b.extract(v9, 6, Width::new(10));
            let v23 = b.konst(Width::new(1), 0x1);
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.select(v14, v23, v24);
            let v26 = b.extract(v9, 3, Width::new(2));
            let v28 = b.konst(Width::new(1), 0x1);
            let v29 = b.konst(Width::new(1), 0x0);
            let v30 = b.select(v20, v28, v29);
            let v31 = b.extract(v8, 39, Width::new(1));
            let v33 = b.konst(Width::new(1), 0x1);
            let v34 = b.konst(Width::new(1), 0x0);
            let v35 = b.select(v11, v33, v34);
            let v36 = b.concat(v31, v35);
            let v37 = b.concat(v30, v36);
            let v38 = b.concat(v26, v37);
            let v39 = b.concat(v25, v38);
            let v40 = b.concat(v21, v39);
            b.set(FLAGS, v40);
            b.set(alu::ACC[s6 as usize], v8);
        }
        23 if w & 0xfeff0000 == 0xd4fa0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let v3 = b.konst(Width::new(16), s2);
            let v4 = data_read(b, v3);
            let v5 = b.zext(v4, Width::new(64));
            let s6: u128 = (0x1u128 << 1) | s1;
            let v7 = b.get(alu::ACC[s6 as usize]);
            let v8 = b.bin(BinOp::Xor, v7, v5);
            let v9 = b.get(FLAGS);
            let v10 = b.konst(Width::new(64), 0x0);
            let v11 = b.cmp(CmpOp::Eq, v8, v10);
            let v12 = b.extract(v8, 0, Width::new(32));
            let v13 = b.sext(v12, Width::new(64));
            let v14 = b.cmp(CmpOp::Ne, v8, v13);
            let v15 = b.not(v14);
            let v16 = b.extract(v8, 31, Width::new(1));
            let v17 = b.extract(v8, 30, Width::new(1));
            let v18 = b.cmp(CmpOp::Ne, v16, v17);
            let v19 = b.and(v15, v18);
            let v20 = b.or(v11, v19);
            let v21 = b.extract(v9, 6, Width::new(10));
            let v23 = b.konst(Width::new(1), 0x1);
            let v24 = b.konst(Width::new(1), 0x0);
            let v25 = b.select(v14, v23, v24);
            let v26 = b.extract(v9, 3, Width::new(2));
            let v28 = b.konst(Width::new(1), 0x1);
            let v29 = b.konst(Width::new(1), 0x0);
            let v30 = b.select(v20, v28, v29);
            let v31 = b.extract(v8, 39, Width::new(1));
            let v33 = b.konst(Width::new(1), 0x1);
            let v34 = b.konst(Width::new(1), 0x0);
            let v35 = b.select(v11, v33, v34);
            let v36 = b.concat(v31, v35);
            let v37 = b.concat(v30, v36);
            let v38 = b.concat(v26, v37);
            let v39 = b.concat(v25, v38);
            let v40 = b.concat(v21, v39);
            b.set(FLAGS, v40);
            b.set(alu::ACC[s6 as usize], v8);
        }
        23 if w & 0xfeff0000 == 0xd4fb0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let v3 = b.konst(Width::new(16), s2);
            let v4 = data_read(b, v3);
            let v5 = b.sext(v4, Width::new(64));
            let s6: u128 = (0x1u128 << 1) | s1;
            let v7 = b.get(alu::ACC[s6 as usize]);
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v7, 0, Width::new(40));
            let v10 = b.konst(Width::new(1), 0x0);
            let v11 = b.concat(v10, v9);
            let v12 = b.extract(v5, 0, Width::new(40));
            let v13 = b.konst(Width::new(1), 0x0);
            let v14 = b.concat(v13, v12);
            let v15 = b.bin(BinOp::Add, v11, v14);
            let v16 = b.bin(BinOp::Xor, v11, v14);
            let v17 = b.not(v16);
            let v18 = b.bin(BinOp::Xor, v11, v15);
            let v19 = b.bin(BinOp::And, v17, v18);
            let v20 = b.extract(v8, 7, Width::new(1));
            let v21 = b.extract(v19, 39, Width::new(1));
            let v22 = b.bin(BinOp::Or, v20, v21);
            let v23 = b.extract(v15, 0, Width::new(40));
            let v24 = b.sext(v23, Width::new(64));
            let v25 = b.extract(v8, 8, Width::new(8));
            let v26 = b.extract(v8, 5, Width::new(2));
            let v27 = b.extract(v19, 39, Width::new(1));
            let v28 = b.extract(v15, 40, Width::new(1));
            let v29 = b.extract(v8, 0, Width::new(3));
            let v30 = b.concat(v28, v29);
            let v31 = b.concat(v27, v30);
            let v32 = b.concat(v26, v31);
            let v33 = b.concat(v22, v32);
            let v34 = b.concat(v25, v33);
            let v35 = b.get(M0);
            let v36 = b.konst(Width::new(64), 0x0);
            let v37 = b.cmp(CmpOp::Eq, v24, v36);
            let v38 = b.extract(v24, 0, Width::new(32));
            let v39 = b.sext(v38, Width::new(64));
            let v40 = b.cmp(CmpOp::Ne, v24, v39);
            let v41 = b.not(v40);
            let v42 = b.extract(v24, 31, Width::new(1));
            let v43 = b.extract(v24, 30, Width::new(1));
            let v44 = b.cmp(CmpOp::Ne, v42, v43);
            let v45 = b.and(v41, v44);
            let v46 = b.or(v37, v45);
            let v47 = b.extract(v34, 6, Width::new(10));
            let v49 = b.konst(Width::new(1), 0x1);
            let v50 = b.konst(Width::new(1), 0x0);
            let v51 = b.select(v40, v49, v50);
            let v52 = b.extract(v34, 3, Width::new(2));
            let v54 = b.konst(Width::new(1), 0x1);
            let v55 = b.konst(Width::new(1), 0x0);
            let v56 = b.select(v46, v54, v55);
            let v57 = b.extract(v24, 39, Width::new(1));
            let v59 = b.konst(Width::new(1), 0x1);
            let v60 = b.konst(Width::new(1), 0x0);
            let v61 = b.select(v37, v59, v60);
            let v62 = b.concat(v57, v61);
            let v63 = b.concat(v56, v62);
            let v64 = b.concat(v52, v63);
            let v65 = b.concat(v51, v64);
            let v66 = b.concat(v47, v65);
            let v67 = b.extract(v66, 5, Width::new(1));
            let v68 = b.konst(Width::new(1), 0x1);
            let v69 = b.cmp(CmpOp::Eq, v67, v68);
            let v70 = b.extract(v35, 1, Width::new(1));
            let v71 = b.konst(Width::new(1), 0x0);
            let v72 = b.cmp(CmpOp::Eq, v70, v71);
            let v73 = b.and(v69, v72);
            let v74 = b.extract(v24, 39, Width::new(1));
            let v75 = b.konst(Width::new(1), 0x1);
            let v76 = b.cmp(CmpOp::Eq, v74, v75);
            let v78 = b.konst(Width::new(64), 0xffffffff80000000);
            let v79 = b.konst(Width::new(64), 0x7fffffff);
            let v80 = b.select(v76, v78, v79);
            let v82 = b.select(v73, v80, v24);
            let v83 = b.extract(v66, 7, Width::new(9));
            let v84 = b.extract(v66, 6, Width::new(1));
            let v86 = b.konst(Width::new(1), 0x1);
            let v87 = b.konst(Width::new(1), 0x0);
            let v88 = b.select(v73, v86, v87);
            let v89 = b.bin(BinOp::Or, v84, v88);
            let v90 = b.extract(v66, 0, Width::new(6));
            let v91 = b.concat(v89, v90);
            let v92 = b.concat(v83, v91);
            b.set(FLAGS, v92);
            b.set(alu::ACC[s6 as usize], v82);
        }
        23 if w & 0xfeff0000 == 0xd4fe0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let v3 = b.konst(Width::new(16), s2);
            let v4 = data_read(b, v3);
            let v5 = b.sext(v4, Width::new(64));
            let s6: u128 = (0x1u128 << 1) | s1;
            let v7 = b.get(alu::ACC[s6 as usize]);
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v7, 0, Width::new(40));
            let v10 = b.konst(Width::new(1), 0x0);
            let v11 = b.concat(v10, v9);
            let v12 = b.extract(v5, 0, Width::new(40));
            let v13 = b.konst(Width::new(1), 0x0);
            let v14 = b.concat(v13, v12);
            let v15 = b.bin(BinOp::Sub, v11, v14);
            let v16 = b.bin(BinOp::Xor, v11, v14);
            let v17 = b.bin(BinOp::Xor, v11, v15);
            let v18 = b.bin(BinOp::And, v16, v17);
            let v19 = b.extract(v8, 7, Width::new(1));
            let v20 = b.extract(v18, 39, Width::new(1));
            let v21 = b.bin(BinOp::Or, v19, v20);
            let v22 = b.extract(v15, 0, Width::new(40));
            let v23 = b.sext(v22, Width::new(64));
            let v24 = b.extract(v8, 8, Width::new(8));
            let v25 = b.extract(v8, 5, Width::new(2));
            let v26 = b.extract(v18, 39, Width::new(1));
            let v27 = b.extract(v15, 40, Width::new(1));
            let v28 = b.extract(v8, 0, Width::new(3));
            let v29 = b.concat(v27, v28);
            let v30 = b.concat(v26, v29);
            let v31 = b.concat(v25, v30);
            let v32 = b.concat(v21, v31);
            let v33 = b.concat(v24, v32);
            let v34 = b.konst(Width::new(64), 0x0);
            let v35 = b.cmp(CmpOp::Eq, v23, v34);
            let v36 = b.extract(v23, 0, Width::new(32));
            let v37 = b.sext(v36, Width::new(64));
            let v38 = b.cmp(CmpOp::Ne, v23, v37);
            let v39 = b.not(v38);
            let v40 = b.extract(v23, 31, Width::new(1));
            let v41 = b.extract(v23, 30, Width::new(1));
            let v42 = b.cmp(CmpOp::Ne, v40, v41);
            let v43 = b.and(v39, v42);
            let v44 = b.or(v35, v43);
            let v45 = b.extract(v33, 6, Width::new(10));
            let v47 = b.konst(Width::new(1), 0x1);
            let v48 = b.konst(Width::new(1), 0x0);
            let v49 = b.select(v38, v47, v48);
            let v50 = b.extract(v33, 3, Width::new(2));
            let v52 = b.konst(Width::new(1), 0x1);
            let v53 = b.konst(Width::new(1), 0x0);
            let v54 = b.select(v44, v52, v53);
            let v55 = b.extract(v23, 39, Width::new(1));
            let v57 = b.konst(Width::new(1), 0x1);
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.select(v35, v57, v58);
            let v60 = b.concat(v55, v59);
            let v61 = b.concat(v54, v60);
            let v62 = b.concat(v50, v61);
            let v63 = b.concat(v49, v62);
            let v64 = b.concat(v45, v63);
            b.set(FLAGS, v64);
        }
        23 if w & 0xfeff0000 == 0xd4ff0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let v3 = b.konst(Width::new(16), s2);
            let v4 = data_read(b, v3);
            let v5 = b.sext(v4, Width::new(64));
            let s6: u128 = (0x1u128 << 1) | s1;
            let v7 = b.get(alu::ACC[s6 as usize]);
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v7, 0, Width::new(40));
            let v10 = b.konst(Width::new(1), 0x0);
            let v11 = b.concat(v10, v9);
            let v12 = b.extract(v5, 0, Width::new(40));
            let v13 = b.konst(Width::new(1), 0x0);
            let v14 = b.concat(v13, v12);
            let v15 = b.bin(BinOp::Sub, v11, v14);
            let v16 = b.bin(BinOp::Xor, v11, v14);
            let v17 = b.bin(BinOp::Xor, v11, v15);
            let v18 = b.bin(BinOp::And, v16, v17);
            let v19 = b.extract(v8, 7, Width::new(1));
            let v20 = b.extract(v18, 39, Width::new(1));
            let v21 = b.bin(BinOp::Or, v19, v20);
            let v22 = b.extract(v15, 0, Width::new(40));
            let v23 = b.sext(v22, Width::new(64));
            let v24 = b.extract(v8, 8, Width::new(8));
            let v25 = b.extract(v8, 5, Width::new(2));
            let v26 = b.extract(v18, 39, Width::new(1));
            let v27 = b.extract(v15, 40, Width::new(1));
            let v28 = b.extract(v8, 0, Width::new(3));
            let v29 = b.concat(v27, v28);
            let v30 = b.concat(v26, v29);
            let v31 = b.concat(v25, v30);
            let v32 = b.concat(v21, v31);
            let v33 = b.concat(v24, v32);
            let v34 = b.get(M0);
            let v35 = b.konst(Width::new(64), 0x0);
            let v36 = b.cmp(CmpOp::Eq, v23, v35);
            let v37 = b.extract(v23, 0, Width::new(32));
            let v38 = b.sext(v37, Width::new(64));
            let v39 = b.cmp(CmpOp::Ne, v23, v38);
            let v40 = b.not(v39);
            let v41 = b.extract(v23, 31, Width::new(1));
            let v42 = b.extract(v23, 30, Width::new(1));
            let v43 = b.cmp(CmpOp::Ne, v41, v42);
            let v44 = b.and(v40, v43);
            let v45 = b.or(v36, v44);
            let v46 = b.extract(v33, 6, Width::new(10));
            let v48 = b.konst(Width::new(1), 0x1);
            let v49 = b.konst(Width::new(1), 0x0);
            let v50 = b.select(v39, v48, v49);
            let v51 = b.extract(v33, 3, Width::new(2));
            let v53 = b.konst(Width::new(1), 0x1);
            let v54 = b.konst(Width::new(1), 0x0);
            let v55 = b.select(v45, v53, v54);
            let v56 = b.extract(v23, 39, Width::new(1));
            let v58 = b.konst(Width::new(1), 0x1);
            let v59 = b.konst(Width::new(1), 0x0);
            let v60 = b.select(v36, v58, v59);
            let v61 = b.concat(v56, v60);
            let v62 = b.concat(v55, v61);
            let v63 = b.concat(v51, v62);
            let v64 = b.concat(v50, v63);
            let v65 = b.concat(v46, v64);
            let v66 = b.extract(v65, 5, Width::new(1));
            let v67 = b.konst(Width::new(1), 0x1);
            let v68 = b.cmp(CmpOp::Eq, v66, v67);
            let v69 = b.extract(v34, 1, Width::new(1));
            let v70 = b.konst(Width::new(1), 0x0);
            let v71 = b.cmp(CmpOp::Eq, v69, v70);
            let v72 = b.and(v68, v71);
            let v73 = b.extract(v23, 39, Width::new(1));
            let v74 = b.konst(Width::new(1), 0x1);
            let v75 = b.cmp(CmpOp::Eq, v73, v74);
            let v77 = b.konst(Width::new(64), 0xffffffff80000000);
            let v78 = b.konst(Width::new(64), 0x7fffffff);
            let v79 = b.select(v75, v77, v78);
            let v81 = b.select(v72, v79, v23);
            let v82 = b.extract(v65, 7, Width::new(9));
            let v83 = b.extract(v65, 6, Width::new(1));
            let v85 = b.konst(Width::new(1), 0x1);
            let v86 = b.konst(Width::new(1), 0x0);
            let v87 = b.select(v72, v85, v86);
            let v88 = b.bin(BinOp::Or, v83, v87);
            let v89 = b.extract(v65, 0, Width::new(6));
            let v90 = b.concat(v88, v89);
            let v91 = b.concat(v82, v90);
            b.set(FLAGS, v91);
            b.set(alu::ACC[s6 as usize], v81);
        }
        24 if w & 0xfeff0000 == 0xd4d80000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let v3 = b.get(R7);
            let v4 = b.konst(Width::new(16), s2);
            let v5 = b.bin(BinOp::Add, v3, v4);
            let v6 = data_read(b, v5);
            let v7 = b.zext(v6, Width::new(64));
            let s8: u128 = (0x1u128 << 1) | s1;
            let v9 = b.get(alu::ACC[s8 as usize]);
            let v10 = b.bin(BinOp::Or, v9, v7);
            let v11 = b.get(FLAGS);
            let v12 = b.konst(Width::new(64), 0x0);
            let v13 = b.cmp(CmpOp::Eq, v10, v12);
            let v14 = b.extract(v10, 0, Width::new(32));
            let v15 = b.sext(v14, Width::new(64));
            let v16 = b.cmp(CmpOp::Ne, v10, v15);
            let v17 = b.not(v16);
            let v18 = b.extract(v10, 31, Width::new(1));
            let v19 = b.extract(v10, 30, Width::new(1));
            let v20 = b.cmp(CmpOp::Ne, v18, v19);
            let v21 = b.and(v17, v20);
            let v22 = b.or(v13, v21);
            let v23 = b.extract(v11, 6, Width::new(10));
            let v25 = b.konst(Width::new(1), 0x1);
            let v26 = b.konst(Width::new(1), 0x0);
            let v27 = b.select(v16, v25, v26);
            let v28 = b.extract(v11, 3, Width::new(2));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.konst(Width::new(1), 0x0);
            let v32 = b.select(v22, v30, v31);
            let v33 = b.extract(v10, 39, Width::new(1));
            let v35 = b.konst(Width::new(1), 0x1);
            let v36 = b.konst(Width::new(1), 0x0);
            let v37 = b.select(v13, v35, v36);
            let v38 = b.concat(v33, v37);
            let v39 = b.concat(v32, v38);
            let v40 = b.concat(v28, v39);
            let v41 = b.concat(v27, v40);
            let v42 = b.concat(v23, v41);
            b.set(FLAGS, v42);
            b.set(alu::ACC[s8 as usize], v10);
        }
        24 if w & 0xfeff0000 == 0xd4d90000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let v3 = b.get(R7);
            let v4 = b.konst(Width::new(16), s2);
            let v5 = b.bin(BinOp::Add, v3, v4);
            let v6 = data_read(b, v5);
            let v7 = b.zext(v6, Width::new(64));
            let s8: u128 = (0x1u128 << 1) | s1;
            let v9 = b.get(alu::ACC[s8 as usize]);
            let v10 = b.bin(BinOp::And, v9, v7);
            let v11 = b.get(FLAGS);
            let v12 = b.konst(Width::new(64), 0x0);
            let v13 = b.cmp(CmpOp::Eq, v10, v12);
            let v14 = b.extract(v10, 0, Width::new(32));
            let v15 = b.sext(v14, Width::new(64));
            let v16 = b.cmp(CmpOp::Ne, v10, v15);
            let v17 = b.not(v16);
            let v18 = b.extract(v10, 31, Width::new(1));
            let v19 = b.extract(v10, 30, Width::new(1));
            let v20 = b.cmp(CmpOp::Ne, v18, v19);
            let v21 = b.and(v17, v20);
            let v22 = b.or(v13, v21);
            let v23 = b.extract(v11, 6, Width::new(10));
            let v25 = b.konst(Width::new(1), 0x1);
            let v26 = b.konst(Width::new(1), 0x0);
            let v27 = b.select(v16, v25, v26);
            let v28 = b.extract(v11, 3, Width::new(2));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.konst(Width::new(1), 0x0);
            let v32 = b.select(v22, v30, v31);
            let v33 = b.extract(v10, 39, Width::new(1));
            let v35 = b.konst(Width::new(1), 0x1);
            let v36 = b.konst(Width::new(1), 0x0);
            let v37 = b.select(v13, v35, v36);
            let v38 = b.concat(v33, v37);
            let v39 = b.concat(v32, v38);
            let v40 = b.concat(v28, v39);
            let v41 = b.concat(v27, v40);
            let v42 = b.concat(v23, v41);
            b.set(FLAGS, v42);
            b.set(alu::ACC[s8 as usize], v10);
        }
        24 if w & 0xfeff0000 == 0xd4da0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let v3 = b.get(R7);
            let v4 = b.konst(Width::new(16), s2);
            let v5 = b.bin(BinOp::Add, v3, v4);
            let v6 = data_read(b, v5);
            let v7 = b.zext(v6, Width::new(64));
            let s8: u128 = (0x1u128 << 1) | s1;
            let v9 = b.get(alu::ACC[s8 as usize]);
            let v10 = b.bin(BinOp::Xor, v9, v7);
            let v11 = b.get(FLAGS);
            let v12 = b.konst(Width::new(64), 0x0);
            let v13 = b.cmp(CmpOp::Eq, v10, v12);
            let v14 = b.extract(v10, 0, Width::new(32));
            let v15 = b.sext(v14, Width::new(64));
            let v16 = b.cmp(CmpOp::Ne, v10, v15);
            let v17 = b.not(v16);
            let v18 = b.extract(v10, 31, Width::new(1));
            let v19 = b.extract(v10, 30, Width::new(1));
            let v20 = b.cmp(CmpOp::Ne, v18, v19);
            let v21 = b.and(v17, v20);
            let v22 = b.or(v13, v21);
            let v23 = b.extract(v11, 6, Width::new(10));
            let v25 = b.konst(Width::new(1), 0x1);
            let v26 = b.konst(Width::new(1), 0x0);
            let v27 = b.select(v16, v25, v26);
            let v28 = b.extract(v11, 3, Width::new(2));
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.konst(Width::new(1), 0x0);
            let v32 = b.select(v22, v30, v31);
            let v33 = b.extract(v10, 39, Width::new(1));
            let v35 = b.konst(Width::new(1), 0x1);
            let v36 = b.konst(Width::new(1), 0x0);
            let v37 = b.select(v13, v35, v36);
            let v38 = b.concat(v33, v37);
            let v39 = b.concat(v32, v38);
            let v40 = b.concat(v28, v39);
            let v41 = b.concat(v27, v40);
            let v42 = b.concat(v23, v41);
            b.set(FLAGS, v42);
            b.set(alu::ACC[s8 as usize], v10);
        }
        24 if w & 0xfeff0000 == 0xd4db0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let v3 = b.get(R7);
            let v4 = b.konst(Width::new(16), s2);
            let v5 = b.bin(BinOp::Add, v3, v4);
            let v6 = data_read(b, v5);
            let v7 = b.sext(v6, Width::new(64));
            let s8: u128 = (0x1u128 << 1) | s1;
            let v9 = b.get(alu::ACC[s8 as usize]);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v9, 0, Width::new(40));
            let v12 = b.konst(Width::new(1), 0x0);
            let v13 = b.concat(v12, v11);
            let v14 = b.extract(v7, 0, Width::new(40));
            let v15 = b.konst(Width::new(1), 0x0);
            let v16 = b.concat(v15, v14);
            let v17 = b.bin(BinOp::Add, v13, v16);
            let v18 = b.bin(BinOp::Xor, v13, v16);
            let v19 = b.not(v18);
            let v20 = b.bin(BinOp::Xor, v13, v17);
            let v21 = b.bin(BinOp::And, v19, v20);
            let v22 = b.extract(v10, 7, Width::new(1));
            let v23 = b.extract(v21, 39, Width::new(1));
            let v24 = b.bin(BinOp::Or, v22, v23);
            let v25 = b.extract(v17, 0, Width::new(40));
            let v26 = b.sext(v25, Width::new(64));
            let v27 = b.extract(v10, 8, Width::new(8));
            let v28 = b.extract(v10, 5, Width::new(2));
            let v29 = b.extract(v21, 39, Width::new(1));
            let v30 = b.extract(v17, 40, Width::new(1));
            let v31 = b.extract(v10, 0, Width::new(3));
            let v32 = b.concat(v30, v31);
            let v33 = b.concat(v29, v32);
            let v34 = b.concat(v28, v33);
            let v35 = b.concat(v24, v34);
            let v36 = b.concat(v27, v35);
            let v37 = b.get(M0);
            let v38 = b.konst(Width::new(64), 0x0);
            let v39 = b.cmp(CmpOp::Eq, v26, v38);
            let v40 = b.extract(v26, 0, Width::new(32));
            let v41 = b.sext(v40, Width::new(64));
            let v42 = b.cmp(CmpOp::Ne, v26, v41);
            let v43 = b.not(v42);
            let v44 = b.extract(v26, 31, Width::new(1));
            let v45 = b.extract(v26, 30, Width::new(1));
            let v46 = b.cmp(CmpOp::Ne, v44, v45);
            let v47 = b.and(v43, v46);
            let v48 = b.or(v39, v47);
            let v49 = b.extract(v36, 6, Width::new(10));
            let v51 = b.konst(Width::new(1), 0x1);
            let v52 = b.konst(Width::new(1), 0x0);
            let v53 = b.select(v42, v51, v52);
            let v54 = b.extract(v36, 3, Width::new(2));
            let v56 = b.konst(Width::new(1), 0x1);
            let v57 = b.konst(Width::new(1), 0x0);
            let v58 = b.select(v48, v56, v57);
            let v59 = b.extract(v26, 39, Width::new(1));
            let v61 = b.konst(Width::new(1), 0x1);
            let v62 = b.konst(Width::new(1), 0x0);
            let v63 = b.select(v39, v61, v62);
            let v64 = b.concat(v59, v63);
            let v65 = b.concat(v58, v64);
            let v66 = b.concat(v54, v65);
            let v67 = b.concat(v53, v66);
            let v68 = b.concat(v49, v67);
            let v69 = b.extract(v68, 5, Width::new(1));
            let v70 = b.konst(Width::new(1), 0x1);
            let v71 = b.cmp(CmpOp::Eq, v69, v70);
            let v72 = b.extract(v37, 1, Width::new(1));
            let v73 = b.konst(Width::new(1), 0x0);
            let v74 = b.cmp(CmpOp::Eq, v72, v73);
            let v75 = b.and(v71, v74);
            let v76 = b.extract(v26, 39, Width::new(1));
            let v77 = b.konst(Width::new(1), 0x1);
            let v78 = b.cmp(CmpOp::Eq, v76, v77);
            let v80 = b.konst(Width::new(64), 0xffffffff80000000);
            let v81 = b.konst(Width::new(64), 0x7fffffff);
            let v82 = b.select(v78, v80, v81);
            let v84 = b.select(v75, v82, v26);
            let v85 = b.extract(v68, 7, Width::new(9));
            let v86 = b.extract(v68, 6, Width::new(1));
            let v88 = b.konst(Width::new(1), 0x1);
            let v89 = b.konst(Width::new(1), 0x0);
            let v90 = b.select(v75, v88, v89);
            let v91 = b.bin(BinOp::Or, v86, v90);
            let v92 = b.extract(v68, 0, Width::new(6));
            let v93 = b.concat(v91, v92);
            let v94 = b.concat(v85, v93);
            b.set(FLAGS, v94);
            b.set(alu::ACC[s8 as usize], v84);
        }
        24 if w & 0xfeff0000 == 0xd4de0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let v3 = b.get(R7);
            let v4 = b.konst(Width::new(16), s2);
            let v5 = b.bin(BinOp::Add, v3, v4);
            let v6 = data_read(b, v5);
            let v7 = b.sext(v6, Width::new(64));
            let s8: u128 = (0x1u128 << 1) | s1;
            let v9 = b.get(alu::ACC[s8 as usize]);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v9, 0, Width::new(40));
            let v12 = b.konst(Width::new(1), 0x0);
            let v13 = b.concat(v12, v11);
            let v14 = b.extract(v7, 0, Width::new(40));
            let v15 = b.konst(Width::new(1), 0x0);
            let v16 = b.concat(v15, v14);
            let v17 = b.bin(BinOp::Sub, v13, v16);
            let v18 = b.bin(BinOp::Xor, v13, v16);
            let v19 = b.bin(BinOp::Xor, v13, v17);
            let v20 = b.bin(BinOp::And, v18, v19);
            let v21 = b.extract(v10, 7, Width::new(1));
            let v22 = b.extract(v20, 39, Width::new(1));
            let v23 = b.bin(BinOp::Or, v21, v22);
            let v24 = b.extract(v17, 0, Width::new(40));
            let v25 = b.sext(v24, Width::new(64));
            let v26 = b.extract(v10, 8, Width::new(8));
            let v27 = b.extract(v10, 5, Width::new(2));
            let v28 = b.extract(v20, 39, Width::new(1));
            let v29 = b.extract(v17, 40, Width::new(1));
            let v30 = b.extract(v10, 0, Width::new(3));
            let v31 = b.concat(v29, v30);
            let v32 = b.concat(v28, v31);
            let v33 = b.concat(v27, v32);
            let v34 = b.concat(v23, v33);
            let v35 = b.concat(v26, v34);
            let v36 = b.konst(Width::new(64), 0x0);
            let v37 = b.cmp(CmpOp::Eq, v25, v36);
            let v38 = b.extract(v25, 0, Width::new(32));
            let v39 = b.sext(v38, Width::new(64));
            let v40 = b.cmp(CmpOp::Ne, v25, v39);
            let v41 = b.not(v40);
            let v42 = b.extract(v25, 31, Width::new(1));
            let v43 = b.extract(v25, 30, Width::new(1));
            let v44 = b.cmp(CmpOp::Ne, v42, v43);
            let v45 = b.and(v41, v44);
            let v46 = b.or(v37, v45);
            let v47 = b.extract(v35, 6, Width::new(10));
            let v49 = b.konst(Width::new(1), 0x1);
            let v50 = b.konst(Width::new(1), 0x0);
            let v51 = b.select(v40, v49, v50);
            let v52 = b.extract(v35, 3, Width::new(2));
            let v54 = b.konst(Width::new(1), 0x1);
            let v55 = b.konst(Width::new(1), 0x0);
            let v56 = b.select(v46, v54, v55);
            let v57 = b.extract(v25, 39, Width::new(1));
            let v59 = b.konst(Width::new(1), 0x1);
            let v60 = b.konst(Width::new(1), 0x0);
            let v61 = b.select(v37, v59, v60);
            let v62 = b.concat(v57, v61);
            let v63 = b.concat(v56, v62);
            let v64 = b.concat(v52, v63);
            let v65 = b.concat(v51, v64);
            let v66 = b.concat(v47, v65);
            b.set(FLAGS, v66);
        }
        24 if w & 0xfeff0000 == 0xd4df0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let v3 = b.get(R7);
            let v4 = b.konst(Width::new(16), s2);
            let v5 = b.bin(BinOp::Add, v3, v4);
            let v6 = data_read(b, v5);
            let v7 = b.sext(v6, Width::new(64));
            let s8: u128 = (0x1u128 << 1) | s1;
            let v9 = b.get(alu::ACC[s8 as usize]);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v9, 0, Width::new(40));
            let v12 = b.konst(Width::new(1), 0x0);
            let v13 = b.concat(v12, v11);
            let v14 = b.extract(v7, 0, Width::new(40));
            let v15 = b.konst(Width::new(1), 0x0);
            let v16 = b.concat(v15, v14);
            let v17 = b.bin(BinOp::Sub, v13, v16);
            let v18 = b.bin(BinOp::Xor, v13, v16);
            let v19 = b.bin(BinOp::Xor, v13, v17);
            let v20 = b.bin(BinOp::And, v18, v19);
            let v21 = b.extract(v10, 7, Width::new(1));
            let v22 = b.extract(v20, 39, Width::new(1));
            let v23 = b.bin(BinOp::Or, v21, v22);
            let v24 = b.extract(v17, 0, Width::new(40));
            let v25 = b.sext(v24, Width::new(64));
            let v26 = b.extract(v10, 8, Width::new(8));
            let v27 = b.extract(v10, 5, Width::new(2));
            let v28 = b.extract(v20, 39, Width::new(1));
            let v29 = b.extract(v17, 40, Width::new(1));
            let v30 = b.extract(v10, 0, Width::new(3));
            let v31 = b.concat(v29, v30);
            let v32 = b.concat(v28, v31);
            let v33 = b.concat(v27, v32);
            let v34 = b.concat(v23, v33);
            let v35 = b.concat(v26, v34);
            let v36 = b.get(M0);
            let v37 = b.konst(Width::new(64), 0x0);
            let v38 = b.cmp(CmpOp::Eq, v25, v37);
            let v39 = b.extract(v25, 0, Width::new(32));
            let v40 = b.sext(v39, Width::new(64));
            let v41 = b.cmp(CmpOp::Ne, v25, v40);
            let v42 = b.not(v41);
            let v43 = b.extract(v25, 31, Width::new(1));
            let v44 = b.extract(v25, 30, Width::new(1));
            let v45 = b.cmp(CmpOp::Ne, v43, v44);
            let v46 = b.and(v42, v45);
            let v47 = b.or(v38, v46);
            let v48 = b.extract(v35, 6, Width::new(10));
            let v50 = b.konst(Width::new(1), 0x1);
            let v51 = b.konst(Width::new(1), 0x0);
            let v52 = b.select(v41, v50, v51);
            let v53 = b.extract(v35, 3, Width::new(2));
            let v55 = b.konst(Width::new(1), 0x1);
            let v56 = b.konst(Width::new(1), 0x0);
            let v57 = b.select(v47, v55, v56);
            let v58 = b.extract(v25, 39, Width::new(1));
            let v60 = b.konst(Width::new(1), 0x1);
            let v61 = b.konst(Width::new(1), 0x0);
            let v62 = b.select(v38, v60, v61);
            let v63 = b.concat(v58, v62);
            let v64 = b.concat(v57, v63);
            let v65 = b.concat(v53, v64);
            let v66 = b.concat(v52, v65);
            let v67 = b.concat(v48, v66);
            let v68 = b.extract(v67, 5, Width::new(1));
            let v69 = b.konst(Width::new(1), 0x1);
            let v70 = b.cmp(CmpOp::Eq, v68, v69);
            let v71 = b.extract(v36, 1, Width::new(1));
            let v72 = b.konst(Width::new(1), 0x0);
            let v73 = b.cmp(CmpOp::Eq, v71, v72);
            let v74 = b.and(v70, v73);
            let v75 = b.extract(v25, 39, Width::new(1));
            let v76 = b.konst(Width::new(1), 0x1);
            let v77 = b.cmp(CmpOp::Eq, v75, v76);
            let v79 = b.konst(Width::new(64), 0xffffffff80000000);
            let v80 = b.konst(Width::new(64), 0x7fffffff);
            let v81 = b.select(v77, v79, v80);
            let v83 = b.select(v74, v81, v25);
            let v84 = b.extract(v67, 7, Width::new(9));
            let v85 = b.extract(v67, 6, Width::new(1));
            let v87 = b.konst(Width::new(1), 0x1);
            let v88 = b.konst(Width::new(1), 0x0);
            let v89 = b.select(v74, v87, v88);
            let v90 = b.bin(BinOp::Or, v85, v89);
            let v91 = b.extract(v67, 0, Width::new(6));
            let v92 = b.concat(v90, v91);
            let v93 = b.concat(v84, v92);
            b.set(FLAGS, v93);
            b.set(alu::ACC[s8 as usize], v83);
        }
        25 if w & 0xfeff0000 == 0x80c00000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let s3: u128 = (0x1u128 << 1) | s1;
            let v4 = b.get(alu::ACC[s3 as usize]);
            let v5 = b.konst(Width::new(64), s2);
            let v6 = b.bin(BinOp::Or, v4, v5);
            let v7 = b.get(FLAGS);
            let v8 = b.konst(Width::new(64), 0x0);
            let v9 = b.cmp(CmpOp::Eq, v6, v8);
            let v10 = b.extract(v6, 0, Width::new(32));
            let v11 = b.sext(v10, Width::new(64));
            let v12 = b.cmp(CmpOp::Ne, v6, v11);
            let v13 = b.not(v12);
            let v14 = b.extract(v6, 31, Width::new(1));
            let v15 = b.extract(v6, 30, Width::new(1));
            let v16 = b.cmp(CmpOp::Ne, v14, v15);
            let v17 = b.and(v13, v16);
            let v18 = b.or(v9, v17);
            let v19 = b.extract(v7, 6, Width::new(10));
            let v21 = b.konst(Width::new(1), 0x1);
            let v22 = b.konst(Width::new(1), 0x0);
            let v23 = b.select(v12, v21, v22);
            let v24 = b.extract(v7, 3, Width::new(2));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.konst(Width::new(1), 0x0);
            let v28 = b.select(v18, v26, v27);
            let v29 = b.extract(v6, 39, Width::new(1));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.konst(Width::new(1), 0x0);
            let v33 = b.select(v9, v31, v32);
            let v34 = b.concat(v29, v33);
            let v35 = b.concat(v28, v34);
            let v36 = b.concat(v24, v35);
            let v37 = b.concat(v23, v36);
            let v38 = b.concat(v19, v37);
            b.set(FLAGS, v38);
            b.set(alu::ACC[s3 as usize], v6);
        }
        25 if w & 0xfeff0000 == 0x82c00000 => {
            let s2: u128 = w & 0xffff;
            let s3: u128 = (w >> 24) & 0x3;
            let v4 = b.get(alu::ACC[s3 as usize]);
            let v5 = b.konst(Width::new(64), s2);
            let v6 = b.bin(BinOp::And, v4, v5);
            let v7 = b.get(FLAGS);
            let v8 = b.konst(Width::new(64), 0x0);
            let v9 = b.cmp(CmpOp::Eq, v6, v8);
            let v10 = b.extract(v6, 0, Width::new(32));
            let v11 = b.sext(v10, Width::new(64));
            let v12 = b.cmp(CmpOp::Ne, v6, v11);
            let v13 = b.not(v12);
            let v14 = b.extract(v6, 31, Width::new(1));
            let v15 = b.extract(v6, 30, Width::new(1));
            let v16 = b.cmp(CmpOp::Ne, v14, v15);
            let v17 = b.and(v13, v16);
            let v18 = b.or(v9, v17);
            let v19 = b.extract(v7, 6, Width::new(10));
            let v21 = b.konst(Width::new(1), 0x1);
            let v22 = b.konst(Width::new(1), 0x0);
            let v23 = b.select(v12, v21, v22);
            let v24 = b.extract(v7, 3, Width::new(2));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.konst(Width::new(1), 0x0);
            let v28 = b.select(v18, v26, v27);
            let v29 = b.extract(v6, 39, Width::new(1));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.konst(Width::new(1), 0x0);
            let v33 = b.select(v9, v31, v32);
            let v34 = b.concat(v29, v33);
            let v35 = b.concat(v28, v34);
            let v36 = b.concat(v24, v35);
            let v37 = b.concat(v23, v36);
            let v38 = b.concat(v19, v37);
            b.set(FLAGS, v38);
            b.set(alu::ACC[s3 as usize], v6);
        }
        25 if w & 0xfeff0000 == 0x84c00000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let s3: u128 = (0x1u128 << 1) | s1;
            let v4 = b.get(alu::ACC[s3 as usize]);
            let v5 = b.konst(Width::new(64), s2);
            let v6 = b.bin(BinOp::Xor, v4, v5);
            let v7 = b.get(FLAGS);
            let v8 = b.konst(Width::new(64), 0x0);
            let v9 = b.cmp(CmpOp::Eq, v6, v8);
            let v10 = b.extract(v6, 0, Width::new(32));
            let v11 = b.sext(v10, Width::new(64));
            let v12 = b.cmp(CmpOp::Ne, v6, v11);
            let v13 = b.not(v12);
            let v14 = b.extract(v6, 31, Width::new(1));
            let v15 = b.extract(v6, 30, Width::new(1));
            let v16 = b.cmp(CmpOp::Ne, v14, v15);
            let v17 = b.and(v13, v16);
            let v18 = b.or(v9, v17);
            let v19 = b.extract(v7, 6, Width::new(10));
            let v21 = b.konst(Width::new(1), 0x1);
            let v22 = b.konst(Width::new(1), 0x0);
            let v23 = b.select(v12, v21, v22);
            let v24 = b.extract(v7, 3, Width::new(2));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.konst(Width::new(1), 0x0);
            let v28 = b.select(v18, v26, v27);
            let v29 = b.extract(v6, 39, Width::new(1));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.konst(Width::new(1), 0x0);
            let v33 = b.select(v9, v31, v32);
            let v34 = b.concat(v29, v33);
            let v35 = b.concat(v28, v34);
            let v36 = b.concat(v24, v35);
            let v37 = b.concat(v23, v36);
            let v38 = b.concat(v19, v37);
            b.set(FLAGS, v38);
            b.set(alu::ACC[s3 as usize], v6);
        }
        25 if w & 0xfeff0000 == 0x86c00000 => {
            let s2: u128 = w & 0xffff;
            let s3: u128 = rt::sext(s2, 16, 64);
            let s4: u128 = (w >> 24) & 0x3;
            let v5 = b.get(alu::ACC[s4 as usize]);
            let v6 = b.get(FLAGS);
            let v7 = b.extract(v5, 0, Width::new(40));
            let v8 = b.konst(Width::new(1), 0x0);
            let v9 = b.concat(v8, v7);
            let s10: u128 = s3 & 0xffffffffff;
            let s11: u128 = s10;
            let v12 = b.konst(Width::new(41), s11);
            let v13 = b.bin(BinOp::Add, v9, v12);
            let v14 = b.konst(Width::new(41), s11);
            let v15 = b.bin(BinOp::Xor, v9, v14);
            let v16 = b.not(v15);
            let v17 = b.bin(BinOp::Xor, v9, v13);
            let v18 = b.bin(BinOp::And, v16, v17);
            let v19 = b.extract(v6, 7, Width::new(1));
            let v20 = b.extract(v18, 39, Width::new(1));
            let v21 = b.bin(BinOp::Or, v19, v20);
            let v22 = b.extract(v13, 0, Width::new(40));
            let v23 = b.sext(v22, Width::new(64));
            let v24 = b.extract(v6, 8, Width::new(8));
            let v25 = b.extract(v6, 5, Width::new(2));
            let v26 = b.extract(v18, 39, Width::new(1));
            let v27 = b.extract(v13, 40, Width::new(1));
            let v28 = b.extract(v6, 0, Width::new(3));
            let v29 = b.concat(v27, v28);
            let v30 = b.concat(v26, v29);
            let v31 = b.concat(v25, v30);
            let v32 = b.concat(v21, v31);
            let v33 = b.concat(v24, v32);
            let v34 = b.get(M0);
            let v35 = b.konst(Width::new(64), 0x0);
            let v36 = b.cmp(CmpOp::Eq, v23, v35);
            let v37 = b.extract(v23, 0, Width::new(32));
            let v38 = b.sext(v37, Width::new(64));
            let v39 = b.cmp(CmpOp::Ne, v23, v38);
            let v40 = b.not(v39);
            let v41 = b.extract(v23, 31, Width::new(1));
            let v42 = b.extract(v23, 30, Width::new(1));
            let v43 = b.cmp(CmpOp::Ne, v41, v42);
            let v44 = b.and(v40, v43);
            let v45 = b.or(v36, v44);
            let v46 = b.extract(v33, 6, Width::new(10));
            let v48 = b.konst(Width::new(1), 0x1);
            let v49 = b.konst(Width::new(1), 0x0);
            let v50 = b.select(v39, v48, v49);
            let v51 = b.extract(v33, 3, Width::new(2));
            let v53 = b.konst(Width::new(1), 0x1);
            let v54 = b.konst(Width::new(1), 0x0);
            let v55 = b.select(v45, v53, v54);
            let v56 = b.extract(v23, 39, Width::new(1));
            let v58 = b.konst(Width::new(1), 0x1);
            let v59 = b.konst(Width::new(1), 0x0);
            let v60 = b.select(v36, v58, v59);
            let v61 = b.concat(v56, v60);
            let v62 = b.concat(v55, v61);
            let v63 = b.concat(v51, v62);
            let v64 = b.concat(v50, v63);
            let v65 = b.concat(v46, v64);
            let v66 = b.extract(v65, 5, Width::new(1));
            let v67 = b.konst(Width::new(1), 0x1);
            let v68 = b.cmp(CmpOp::Eq, v66, v67);
            let v69 = b.extract(v34, 1, Width::new(1));
            let v70 = b.konst(Width::new(1), 0x0);
            let v71 = b.cmp(CmpOp::Eq, v69, v70);
            let v72 = b.and(v68, v71);
            let v73 = b.extract(v23, 39, Width::new(1));
            let v74 = b.konst(Width::new(1), 0x1);
            let v75 = b.cmp(CmpOp::Eq, v73, v74);
            let v77 = b.konst(Width::new(64), 0xffffffff80000000);
            let v78 = b.konst(Width::new(64), 0x7fffffff);
            let v79 = b.select(v75, v77, v78);
            let v81 = b.select(v72, v79, v23);
            let v82 = b.extract(v65, 7, Width::new(9));
            let v83 = b.extract(v65, 6, Width::new(1));
            let v85 = b.konst(Width::new(1), 0x1);
            let v86 = b.konst(Width::new(1), 0x0);
            let v87 = b.select(v72, v85, v86);
            let v88 = b.bin(BinOp::Or, v83, v87);
            let v89 = b.extract(v65, 0, Width::new(6));
            let v90 = b.concat(v88, v89);
            let v91 = b.concat(v82, v90);
            b.set(FLAGS, v91);
            b.set(alu::ACC[s4 as usize], v81);
        }
        25 if w & 0xfeff0000 == 0x8cc00000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let s3: u128 = rt::sext(s2, 16, 64);
            let s4: u128 = (0x1u128 << 1) | s1;
            let v5 = b.get(alu::ACC[s4 as usize]);
            let v6 = b.get(FLAGS);
            let v7 = b.extract(v5, 0, Width::new(40));
            let v8 = b.konst(Width::new(1), 0x0);
            let v9 = b.concat(v8, v7);
            let s10: u128 = s3 & 0xffffffffff;
            let s11: u128 = s10;
            let v12 = b.konst(Width::new(41), s11);
            let v13 = b.bin(BinOp::Sub, v9, v12);
            let v14 = b.konst(Width::new(41), s11);
            let v15 = b.bin(BinOp::Xor, v9, v14);
            let v16 = b.bin(BinOp::Xor, v9, v13);
            let v17 = b.bin(BinOp::And, v15, v16);
            let v18 = b.extract(v6, 7, Width::new(1));
            let v19 = b.extract(v17, 39, Width::new(1));
            let v20 = b.bin(BinOp::Or, v18, v19);
            let v21 = b.extract(v13, 0, Width::new(40));
            let v22 = b.sext(v21, Width::new(64));
            let v23 = b.extract(v6, 8, Width::new(8));
            let v24 = b.extract(v6, 5, Width::new(2));
            let v25 = b.extract(v17, 39, Width::new(1));
            let v26 = b.extract(v13, 40, Width::new(1));
            let v27 = b.extract(v6, 0, Width::new(3));
            let v28 = b.concat(v26, v27);
            let v29 = b.concat(v25, v28);
            let v30 = b.concat(v24, v29);
            let v31 = b.concat(v20, v30);
            let v32 = b.concat(v23, v31);
            let v33 = b.konst(Width::new(64), 0x0);
            let v34 = b.cmp(CmpOp::Eq, v22, v33);
            let v35 = b.extract(v22, 0, Width::new(32));
            let v36 = b.sext(v35, Width::new(64));
            let v37 = b.cmp(CmpOp::Ne, v22, v36);
            let v38 = b.not(v37);
            let v39 = b.extract(v22, 31, Width::new(1));
            let v40 = b.extract(v22, 30, Width::new(1));
            let v41 = b.cmp(CmpOp::Ne, v39, v40);
            let v42 = b.and(v38, v41);
            let v43 = b.or(v34, v42);
            let v44 = b.extract(v32, 6, Width::new(10));
            let v46 = b.konst(Width::new(1), 0x1);
            let v47 = b.konst(Width::new(1), 0x0);
            let v48 = b.select(v37, v46, v47);
            let v49 = b.extract(v32, 3, Width::new(2));
            let v51 = b.konst(Width::new(1), 0x1);
            let v52 = b.konst(Width::new(1), 0x0);
            let v53 = b.select(v43, v51, v52);
            let v54 = b.extract(v22, 39, Width::new(1));
            let v56 = b.konst(Width::new(1), 0x1);
            let v57 = b.konst(Width::new(1), 0x0);
            let v58 = b.select(v34, v56, v57);
            let v59 = b.concat(v54, v58);
            let v60 = b.concat(v53, v59);
            let v61 = b.concat(v49, v60);
            let v62 = b.concat(v48, v61);
            let v63 = b.concat(v44, v62);
            b.set(FLAGS, v63);
        }
        25 if w & 0xfeff0000 == 0x8ec00000 => {
            let s2: u128 = w & 0xffff;
            let s3: u128 = rt::sext(s2, 16, 64);
            let s4: u128 = (w >> 24) & 0x3;
            let v5 = b.get(alu::ACC[s4 as usize]);
            let v6 = b.get(FLAGS);
            let v7 = b.extract(v5, 0, Width::new(40));
            let v8 = b.konst(Width::new(1), 0x0);
            let v9 = b.concat(v8, v7);
            let s10: u128 = s3 & 0xffffffffff;
            let s11: u128 = s10;
            let v12 = b.konst(Width::new(41), s11);
            let v13 = b.bin(BinOp::Sub, v9, v12);
            let v14 = b.konst(Width::new(41), s11);
            let v15 = b.bin(BinOp::Xor, v9, v14);
            let v16 = b.bin(BinOp::Xor, v9, v13);
            let v17 = b.bin(BinOp::And, v15, v16);
            let v18 = b.extract(v6, 7, Width::new(1));
            let v19 = b.extract(v17, 39, Width::new(1));
            let v20 = b.bin(BinOp::Or, v18, v19);
            let v21 = b.extract(v13, 0, Width::new(40));
            let v22 = b.sext(v21, Width::new(64));
            let v23 = b.extract(v6, 8, Width::new(8));
            let v24 = b.extract(v6, 5, Width::new(2));
            let v25 = b.extract(v17, 39, Width::new(1));
            let v26 = b.extract(v13, 40, Width::new(1));
            let v27 = b.extract(v6, 0, Width::new(3));
            let v28 = b.concat(v26, v27);
            let v29 = b.concat(v25, v28);
            let v30 = b.concat(v24, v29);
            let v31 = b.concat(v20, v30);
            let v32 = b.concat(v23, v31);
            let v33 = b.get(M0);
            let v34 = b.konst(Width::new(64), 0x0);
            let v35 = b.cmp(CmpOp::Eq, v22, v34);
            let v36 = b.extract(v22, 0, Width::new(32));
            let v37 = b.sext(v36, Width::new(64));
            let v38 = b.cmp(CmpOp::Ne, v22, v37);
            let v39 = b.not(v38);
            let v40 = b.extract(v22, 31, Width::new(1));
            let v41 = b.extract(v22, 30, Width::new(1));
            let v42 = b.cmp(CmpOp::Ne, v40, v41);
            let v43 = b.and(v39, v42);
            let v44 = b.or(v35, v43);
            let v45 = b.extract(v32, 6, Width::new(10));
            let v47 = b.konst(Width::new(1), 0x1);
            let v48 = b.konst(Width::new(1), 0x0);
            let v49 = b.select(v38, v47, v48);
            let v50 = b.extract(v32, 3, Width::new(2));
            let v52 = b.konst(Width::new(1), 0x1);
            let v53 = b.konst(Width::new(1), 0x0);
            let v54 = b.select(v44, v52, v53);
            let v55 = b.extract(v22, 39, Width::new(1));
            let v57 = b.konst(Width::new(1), 0x1);
            let v58 = b.konst(Width::new(1), 0x0);
            let v59 = b.select(v35, v57, v58);
            let v60 = b.concat(v55, v59);
            let v61 = b.concat(v54, v60);
            let v62 = b.concat(v50, v61);
            let v63 = b.concat(v49, v62);
            let v64 = b.concat(v45, v63);
            let v65 = b.extract(v64, 5, Width::new(1));
            let v66 = b.konst(Width::new(1), 0x1);
            let v67 = b.cmp(CmpOp::Eq, v65, v66);
            let v68 = b.extract(v33, 1, Width::new(1));
            let v69 = b.konst(Width::new(1), 0x0);
            let v70 = b.cmp(CmpOp::Eq, v68, v69);
            let v71 = b.and(v67, v70);
            let v72 = b.extract(v22, 39, Width::new(1));
            let v73 = b.konst(Width::new(1), 0x1);
            let v74 = b.cmp(CmpOp::Eq, v72, v73);
            let v76 = b.konst(Width::new(64), 0xffffffff80000000);
            let v77 = b.konst(Width::new(64), 0x7fffffff);
            let v78 = b.select(v74, v76, v77);
            let v80 = b.select(v71, v78, v22);
            let v81 = b.extract(v64, 7, Width::new(9));
            let v82 = b.extract(v64, 6, Width::new(1));
            let v84 = b.konst(Width::new(1), 0x1);
            let v85 = b.konst(Width::new(1), 0x0);
            let v86 = b.select(v71, v84, v85);
            let v87 = b.bin(BinOp::Or, v82, v86);
            let v88 = b.extract(v64, 0, Width::new(6));
            let v89 = b.concat(v87, v88);
            let v90 = b.concat(v81, v89);
            b.set(FLAGS, v90);
            b.set(alu::ACC[s4 as usize], v80);
        }
        31 if w & 0xff000000 == 0xe1000000 => {
            let s1: u128 = (w >> 16) & 0xff;
            let s2: u128 = w & 0xffff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s1);
            let v5 = data_read(b, v4);
            let v6 = b.konst(Width::new(16), s2);
            let v7 = b.bin(BinOp::Or, v6, v5);
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v8, 2, Width::new(14));
            let v10 = b.extract(v7, 15, Width::new(1));
            let v11 = b.extract(v8, 0, Width::new(1));
            let v12 = b.concat(v10, v11);
            let v13 = b.concat(v9, v12);
            let v14 = b.extract(v13, 1, Width::new(15));
            let v15 = b.konst(Width::new(16), 0x0);
            let v16 = b.cmp(CmpOp::Eq, v7, v15);
            let v18 = b.konst(Width::new(1), 0x1);
            let v19 = b.konst(Width::new(1), 0x0);
            let v20 = b.select(v16, v18, v19);
            let v21 = b.concat(v14, v20);
            b.set(FLAGS, v21);
            data_write(b, v4, v7);
        }
        31 if w & 0xff000000 == 0xe3000000 => {
            let s1: u128 = (w >> 16) & 0xff;
            let s2: u128 = w & 0xffff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s1);
            let v5 = data_read(b, v4);
            let s6: u128 = !s2 & 0xffff;
            let v7 = b.konst(Width::new(16), s6);
            let v8 = b.bin(BinOp::And, v7, v5);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v9, 2, Width::new(14));
            let v11 = b.extract(v8, 15, Width::new(1));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            let v14 = b.concat(v10, v13);
            let v15 = b.extract(v14, 1, Width::new(15));
            let v16 = b.konst(Width::new(16), 0x0);
            let v17 = b.cmp(CmpOp::Eq, v8, v16);
            let v19 = b.konst(Width::new(1), 0x1);
            let v20 = b.konst(Width::new(1), 0x0);
            let v21 = b.select(v17, v19, v20);
            let v22 = b.concat(v15, v21);
            b.set(FLAGS, v22);
            data_write(b, v4, v8);
        }
        31 if w & 0xff000000 == 0xe5000000 => {
            let s1: u128 = (w >> 16) & 0xff;
            let s2: u128 = w & 0xffff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s1);
            let v5 = data_read(b, v4);
            let v6 = b.konst(Width::new(16), s2);
            let v7 = b.bin(BinOp::Xor, v6, v5);
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v8, 2, Width::new(14));
            let v10 = b.extract(v7, 15, Width::new(1));
            let v11 = b.extract(v8, 0, Width::new(1));
            let v12 = b.concat(v10, v11);
            let v13 = b.concat(v9, v12);
            let v14 = b.extract(v13, 1, Width::new(15));
            let v15 = b.konst(Width::new(16), 0x0);
            let v16 = b.cmp(CmpOp::Eq, v7, v15);
            let v18 = b.konst(Width::new(1), 0x1);
            let v19 = b.konst(Width::new(1), 0x0);
            let v20 = b.select(v16, v18, v19);
            let v21 = b.concat(v14, v20);
            b.set(FLAGS, v21);
            data_write(b, v4, v7);
        }
        31 if w & 0xff000000 == 0xe7000000 => {
            let s1: u128 = (w >> 16) & 0xff;
            let s2: u128 = w & 0xffff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s1);
            let v5 = data_read(b, v4);
            let v6 = b.get(FLAGS);
            let v7 = b.sext(v5, Width::new(32));
            let s8: u128 = rt::sext(s2, 16, 32);
            let v9 = b.konst(Width::new(32), s8);
            let v10 = b.bin(BinOp::Add, v7, v9);
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v5);
            let s13: u128 = s2;
            let v14 = b.konst(Width::new(17), s13);
            let v15 = b.bin(BinOp::Add, v12, v14);
            let v16 = b.extract(v15, 0, Width::new(16));
            let v17 = b.extract(v6, 4, Width::new(12));
            let v18 = b.extract(v15, 16, Width::new(1));
            let v19 = b.extract(v6, 2, Width::new(1));
            let v20 = b.extract(v10, 31, Width::new(1));
            let v21 = b.extract(v6, 0, Width::new(1));
            let v22 = b.concat(v20, v21);
            let v23 = b.concat(v19, v22);
            let v24 = b.concat(v18, v23);
            let v25 = b.concat(v17, v24);
            let v26 = b.extract(v25, 1, Width::new(15));
            let v27 = b.konst(Width::new(16), 0x0);
            let v28 = b.cmp(CmpOp::Eq, v16, v27);
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.konst(Width::new(1), 0x0);
            let v32 = b.select(v28, v30, v31);
            let v33 = b.concat(v26, v32);
            b.set(FLAGS, v33);
            data_write(b, v4, v16);
        }
        31 if w & 0xff000000 == 0xe9000000 => {
            let s1: u128 = (w >> 16) & 0xff;
            let s2: u128 = w & 0xffff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s1);
            let v5 = data_read(b, v4);
            let v6 = b.konst(Width::new(16), s2);
            let v7 = b.bin(BinOp::And, v6, v5);
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v8, 1, Width::new(15));
            let v10 = b.konst(Width::new(16), 0x0);
            let v11 = b.cmp(CmpOp::Eq, v7, v10);
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.select(v11, v13, v14);
            let v16 = b.concat(v9, v15);
            b.set(FLAGS, v16);
        }
        31 if w & 0xff000000 == 0xeb000000 => {
            let s1: u128 = (w >> 16) & 0xff;
            let s2: u128 = w & 0xffff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s1);
            let v5 = data_read(b, v4);
            let v6 = b.not(v5);
            let v7 = b.konst(Width::new(16), s2);
            let v8 = b.bin(BinOp::And, v7, v6);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v9, 1, Width::new(15));
            let v11 = b.konst(Width::new(16), 0x0);
            let v12 = b.cmp(CmpOp::Eq, v8, v11);
            let v14 = b.konst(Width::new(1), 0x1);
            let v15 = b.konst(Width::new(1), 0x0);
            let v16 = b.select(v12, v14, v15);
            let v17 = b.concat(v10, v16);
            b.set(FLAGS, v17);
        }
        31 if w & 0xff000000 == 0xed000000 => {
            let s1: u128 = (w >> 16) & 0xff;
            let s2: u128 = w & 0xffff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s1);
            let v5 = data_read(b, v4);
            let v6 = b.get(FLAGS);
            let v7 = b.sext(v5, Width::new(32));
            let s8: u128 = rt::sext(s2, 16, 32);
            let v9 = b.konst(Width::new(32), s8);
            let v10 = b.bin(BinOp::Sub, v7, v9);
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v5);
            let s13: u128 = s2;
            let v14 = b.konst(Width::new(17), s13);
            let v15 = b.bin(BinOp::Sub, v12, v14);
            let v16 = b.extract(v15, 0, Width::new(16));
            let v17 = b.extract(v6, 4, Width::new(12));
            let v18 = b.extract(v15, 16, Width::new(1));
            let v19 = b.extract(v6, 2, Width::new(1));
            let v20 = b.extract(v10, 31, Width::new(1));
            let v21 = b.extract(v6, 0, Width::new(1));
            let v22 = b.concat(v20, v21);
            let v23 = b.concat(v19, v22);
            let v24 = b.concat(v18, v23);
            let v25 = b.concat(v17, v24);
            let v26 = b.extract(v25, 1, Width::new(15));
            let v27 = b.konst(Width::new(16), 0x0);
            let v28 = b.cmp(CmpOp::Eq, v16, v27);
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.konst(Width::new(1), 0x0);
            let v32 = b.select(v28, v30, v31);
            let v33 = b.concat(v26, v32);
            b.set(FLAGS, v33);
        }
        31 if w & 0xff000000 == 0xef000000 => {
            let s1: u128 = (w >> 16) & 0xff;
            let s2: u128 = w & 0xffff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s1);
            let v5 = data_read(b, v4);
            let v6 = b.get(FLAGS);
            let v7 = b.sext(v5, Width::new(32));
            let s8: u128 = rt::sext(s2, 16, 32);
            let v9 = b.konst(Width::new(32), s8);
            let v10 = b.bin(BinOp::Sub, v7, v9);
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v5);
            let s13: u128 = s2;
            let v14 = b.konst(Width::new(17), s13);
            let v15 = b.bin(BinOp::Sub, v12, v14);
            let v16 = b.extract(v15, 0, Width::new(16));
            let v17 = b.extract(v6, 4, Width::new(12));
            let v18 = b.extract(v15, 16, Width::new(1));
            let v19 = b.extract(v6, 2, Width::new(1));
            let v20 = b.extract(v10, 31, Width::new(1));
            let v21 = b.extract(v6, 0, Width::new(1));
            let v22 = b.concat(v20, v21);
            let v23 = b.concat(v19, v22);
            let v24 = b.concat(v18, v23);
            let v25 = b.concat(v17, v24);
            let v26 = b.extract(v25, 1, Width::new(15));
            let v27 = b.konst(Width::new(16), 0x0);
            let v28 = b.cmp(CmpOp::Eq, v16, v27);
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.konst(Width::new(1), 0x0);
            let v32 = b.select(v28, v30, v31);
            let v33 = b.concat(v26, v32);
            b.set(FLAGS, v33);
            data_write(b, v4, v16);
        }
        32 if w & 0xffe00000 == 0x80e00000 => {
            let s1: u128 = (w >> 19) & 0x3;
            let s2: u128 = (w >> 16) & 0x7;
            let s3: u128 = w & 0xffff;
            let v4 = alu::State::new(b).step(s2, s1);
            let v5 = data_read(b, v4);
            let v6 = b.konst(Width::new(16), s3);
            let v7 = b.bin(BinOp::Or, v6, v5);
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v8, 2, Width::new(14));
            let v10 = b.extract(v7, 15, Width::new(1));
            let v11 = b.extract(v8, 0, Width::new(1));
            let v12 = b.concat(v10, v11);
            let v13 = b.concat(v9, v12);
            let v14 = b.extract(v13, 1, Width::new(15));
            let v15 = b.konst(Width::new(16), 0x0);
            let v16 = b.cmp(CmpOp::Eq, v7, v15);
            let v18 = b.konst(Width::new(1), 0x1);
            let v19 = b.konst(Width::new(1), 0x0);
            let v20 = b.select(v16, v18, v19);
            let v21 = b.concat(v14, v20);
            b.set(FLAGS, v21);
            data_write(b, v4, v7);
        }
        32 if w & 0xffe00000 == 0x82e00000 => {
            let s1: u128 = (w >> 19) & 0x3;
            let s2: u128 = (w >> 16) & 0x7;
            let s3: u128 = w & 0xffff;
            let v4 = alu::State::new(b).step(s2, s1);
            let v5 = data_read(b, v4);
            let s6: u128 = !s3 & 0xffff;
            let v7 = b.konst(Width::new(16), s6);
            let v8 = b.bin(BinOp::And, v7, v5);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v9, 2, Width::new(14));
            let v11 = b.extract(v8, 15, Width::new(1));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            let v14 = b.concat(v10, v13);
            let v15 = b.extract(v14, 1, Width::new(15));
            let v16 = b.konst(Width::new(16), 0x0);
            let v17 = b.cmp(CmpOp::Eq, v8, v16);
            let v19 = b.konst(Width::new(1), 0x1);
            let v20 = b.konst(Width::new(1), 0x0);
            let v21 = b.select(v17, v19, v20);
            let v22 = b.concat(v15, v21);
            b.set(FLAGS, v22);
            data_write(b, v4, v8);
        }
        32 if w & 0xffe00000 == 0x84e00000 => {
            let s1: u128 = (w >> 19) & 0x3;
            let s2: u128 = (w >> 16) & 0x7;
            let s3: u128 = w & 0xffff;
            let v4 = alu::State::new(b).step(s2, s1);
            let v5 = data_read(b, v4);
            let v6 = b.konst(Width::new(16), s3);
            let v7 = b.bin(BinOp::Xor, v6, v5);
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v8, 2, Width::new(14));
            let v10 = b.extract(v7, 15, Width::new(1));
            let v11 = b.extract(v8, 0, Width::new(1));
            let v12 = b.concat(v10, v11);
            let v13 = b.concat(v9, v12);
            let v14 = b.extract(v13, 1, Width::new(15));
            let v15 = b.konst(Width::new(16), 0x0);
            let v16 = b.cmp(CmpOp::Eq, v7, v15);
            let v18 = b.konst(Width::new(1), 0x1);
            let v19 = b.konst(Width::new(1), 0x0);
            let v20 = b.select(v16, v18, v19);
            let v21 = b.concat(v14, v20);
            b.set(FLAGS, v21);
            data_write(b, v4, v7);
        }
        32 if w & 0xffe00000 == 0x86e00000 => {
            let s1: u128 = (w >> 19) & 0x3;
            let s2: u128 = (w >> 16) & 0x7;
            let s3: u128 = w & 0xffff;
            let v4 = alu::State::new(b).step(s2, s1);
            let v5 = data_read(b, v4);
            let v6 = b.get(FLAGS);
            let v7 = b.sext(v5, Width::new(32));
            let s8: u128 = rt::sext(s3, 16, 32);
            let v9 = b.konst(Width::new(32), s8);
            let v10 = b.bin(BinOp::Add, v7, v9);
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v5);
            let s13: u128 = s3;
            let v14 = b.konst(Width::new(17), s13);
            let v15 = b.bin(BinOp::Add, v12, v14);
            let v16 = b.extract(v15, 0, Width::new(16));
            let v17 = b.extract(v6, 4, Width::new(12));
            let v18 = b.extract(v15, 16, Width::new(1));
            let v19 = b.extract(v6, 2, Width::new(1));
            let v20 = b.extract(v10, 31, Width::new(1));
            let v21 = b.extract(v6, 0, Width::new(1));
            let v22 = b.concat(v20, v21);
            let v23 = b.concat(v19, v22);
            let v24 = b.concat(v18, v23);
            let v25 = b.concat(v17, v24);
            let v26 = b.extract(v25, 1, Width::new(15));
            let v27 = b.konst(Width::new(16), 0x0);
            let v28 = b.cmp(CmpOp::Eq, v16, v27);
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.konst(Width::new(1), 0x0);
            let v32 = b.select(v28, v30, v31);
            let v33 = b.concat(v26, v32);
            b.set(FLAGS, v33);
            data_write(b, v4, v16);
        }
        32 if w & 0xffe00000 == 0x88e00000 => {
            let s1: u128 = (w >> 19) & 0x3;
            let s2: u128 = (w >> 16) & 0x7;
            let s3: u128 = w & 0xffff;
            let v4 = alu::State::new(b).step(s2, s1);
            let v5 = data_read(b, v4);
            let v6 = b.konst(Width::new(16), s3);
            let v7 = b.bin(BinOp::And, v6, v5);
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v8, 1, Width::new(15));
            let v10 = b.konst(Width::new(16), 0x0);
            let v11 = b.cmp(CmpOp::Eq, v7, v10);
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.select(v11, v13, v14);
            let v16 = b.concat(v9, v15);
            b.set(FLAGS, v16);
        }
        32 if w & 0xffe00000 == 0x8ae00000 => {
            let s1: u128 = (w >> 19) & 0x3;
            let s2: u128 = (w >> 16) & 0x7;
            let s3: u128 = w & 0xffff;
            let v4 = alu::State::new(b).step(s2, s1);
            let v5 = data_read(b, v4);
            let v6 = b.not(v5);
            let v7 = b.konst(Width::new(16), s3);
            let v8 = b.bin(BinOp::And, v7, v6);
            let v9 = b.get(FLAGS);
            let v10 = b.extract(v9, 1, Width::new(15));
            let v11 = b.konst(Width::new(16), 0x0);
            let v12 = b.cmp(CmpOp::Eq, v8, v11);
            let v14 = b.konst(Width::new(1), 0x1);
            let v15 = b.konst(Width::new(1), 0x0);
            let v16 = b.select(v12, v14, v15);
            let v17 = b.concat(v10, v16);
            b.set(FLAGS, v17);
        }
        32 if w & 0xffe00000 == 0x8ce00000 => {
            let s1: u128 = (w >> 19) & 0x3;
            let s2: u128 = (w >> 16) & 0x7;
            let s3: u128 = w & 0xffff;
            let v4 = alu::State::new(b).step(s2, s1);
            let v5 = data_read(b, v4);
            let v6 = b.get(FLAGS);
            let v7 = b.sext(v5, Width::new(32));
            let s8: u128 = rt::sext(s3, 16, 32);
            let v9 = b.konst(Width::new(32), s8);
            let v10 = b.bin(BinOp::Sub, v7, v9);
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v5);
            let s13: u128 = s3;
            let v14 = b.konst(Width::new(17), s13);
            let v15 = b.bin(BinOp::Sub, v12, v14);
            let v16 = b.extract(v15, 0, Width::new(16));
            let v17 = b.extract(v6, 4, Width::new(12));
            let v18 = b.extract(v15, 16, Width::new(1));
            let v19 = b.extract(v6, 2, Width::new(1));
            let v20 = b.extract(v10, 31, Width::new(1));
            let v21 = b.extract(v6, 0, Width::new(1));
            let v22 = b.concat(v20, v21);
            let v23 = b.concat(v19, v22);
            let v24 = b.concat(v18, v23);
            let v25 = b.concat(v17, v24);
            let v26 = b.extract(v25, 1, Width::new(15));
            let v27 = b.konst(Width::new(16), 0x0);
            let v28 = b.cmp(CmpOp::Eq, v16, v27);
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.konst(Width::new(1), 0x0);
            let v32 = b.select(v28, v30, v31);
            let v33 = b.concat(v26, v32);
            b.set(FLAGS, v33);
        }
        32 if w & 0xffe00000 == 0x8ee00000 => {
            let s1: u128 = (w >> 19) & 0x3;
            let s2: u128 = (w >> 16) & 0x7;
            let s3: u128 = w & 0xffff;
            let v4 = alu::State::new(b).step(s2, s1);
            let v5 = data_read(b, v4);
            let v6 = b.get(FLAGS);
            let v7 = b.sext(v5, Width::new(32));
            let s8: u128 = rt::sext(s3, 16, 32);
            let v9 = b.konst(Width::new(32), s8);
            let v10 = b.bin(BinOp::Sub, v7, v9);
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.concat(v11, v5);
            let s13: u128 = s3;
            let v14 = b.konst(Width::new(17), s13);
            let v15 = b.bin(BinOp::Sub, v12, v14);
            let v16 = b.extract(v15, 0, Width::new(16));
            let v17 = b.extract(v6, 4, Width::new(12));
            let v18 = b.extract(v15, 16, Width::new(1));
            let v19 = b.extract(v6, 2, Width::new(1));
            let v20 = b.extract(v10, 31, Width::new(1));
            let v21 = b.extract(v6, 0, Width::new(1));
            let v22 = b.concat(v20, v21);
            let v23 = b.concat(v19, v22);
            let v24 = b.concat(v18, v23);
            let v25 = b.concat(v17, v24);
            let v26 = b.extract(v25, 1, Width::new(15));
            let v27 = b.konst(Width::new(16), 0x0);
            let v28 = b.cmp(CmpOp::Eq, v16, v27);
            let v30 = b.konst(Width::new(1), 0x1);
            let v31 = b.konst(Width::new(1), 0x0);
            let v32 = b.select(v28, v30, v31);
            let v33 = b.concat(v26, v32);
            b.set(FLAGS, v33);
            data_write(b, v4, v16);
        }
        33 if w & 0xffe00000 == 0x81e00000 => {
            let s1: u128 = (w >> 16) & 0x1f;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s1;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.konst(Width::new(16), s2);
            let v6 = b.bin(BinOp::Or, v5, v4);
            let v7 = b.get(FLAGS);
            let v8 = b.extract(v7, 2, Width::new(14));
            let v9 = b.extract(v6, 15, Width::new(1));
            let v10 = b.extract(v7, 0, Width::new(1));
            let v11 = b.concat(v9, v10);
            let v12 = b.concat(v8, v11);
            let v13 = b.extract(v12, 1, Width::new(15));
            let v14 = b.konst(Width::new(16), 0x0);
            let v15 = b.cmp(CmpOp::Eq, v6, v14);
            let v17 = b.konst(Width::new(1), 0x1);
            let v18 = b.konst(Width::new(1), 0x0);
            let v19 = b.select(v15, v17, v18);
            let v20 = b.concat(v13, v19);
            alu::State::new(b).write_bus_flags(s3, v6, v20);
        }
        33 if w & 0xffe00000 == 0x83e00000 => {
            let s1: u128 = (w >> 16) & 0x1f;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s1;
            let v4 = alu::State::new(b).bus(s3);
            let s5: u128 = !s2 & 0xffff;
            let v6 = b.konst(Width::new(16), s5);
            let v7 = b.bin(BinOp::And, v6, v4);
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v8, 2, Width::new(14));
            let v10 = b.extract(v7, 15, Width::new(1));
            let v11 = b.extract(v8, 0, Width::new(1));
            let v12 = b.concat(v10, v11);
            let v13 = b.concat(v9, v12);
            let v14 = b.extract(v13, 1, Width::new(15));
            let v15 = b.konst(Width::new(16), 0x0);
            let v16 = b.cmp(CmpOp::Eq, v7, v15);
            let v18 = b.konst(Width::new(1), 0x1);
            let v19 = b.konst(Width::new(1), 0x0);
            let v20 = b.select(v16, v18, v19);
            let v21 = b.concat(v14, v20);
            alu::State::new(b).write_bus_flags(s3, v7, v21);
        }
        33 if w & 0xffe00000 == 0x85e00000 => {
            let s1: u128 = (w >> 16) & 0x1f;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s1;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.konst(Width::new(16), s2);
            let v6 = b.bin(BinOp::Xor, v5, v4);
            let v7 = b.get(FLAGS);
            let v8 = b.extract(v7, 2, Width::new(14));
            let v9 = b.extract(v6, 15, Width::new(1));
            let v10 = b.extract(v7, 0, Width::new(1));
            let v11 = b.concat(v9, v10);
            let v12 = b.concat(v8, v11);
            let v13 = b.extract(v12, 1, Width::new(15));
            let v14 = b.konst(Width::new(16), 0x0);
            let v15 = b.cmp(CmpOp::Eq, v6, v14);
            let v17 = b.konst(Width::new(1), 0x1);
            let v18 = b.konst(Width::new(1), 0x0);
            let v19 = b.select(v15, v17, v18);
            let v20 = b.concat(v13, v19);
            alu::State::new(b).write_bus_flags(s3, v6, v20);
        }
        33 if w & 0xffe00000 == 0x87e00000 => {
            let s1: u128 = (w >> 16) & 0x1f;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s1;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.get(FLAGS);
            let v6 = b.sext(v4, Width::new(32));
            let s7: u128 = rt::sext(s2, 16, 32);
            let v8 = b.konst(Width::new(32), s7);
            let v9 = b.bin(BinOp::Add, v6, v8);
            let v10 = b.konst(Width::new(1), 0x0);
            let v11 = b.concat(v10, v4);
            let s12: u128 = s2;
            let v13 = b.konst(Width::new(17), s12);
            let v14 = b.bin(BinOp::Add, v11, v13);
            let v15 = b.extract(v14, 0, Width::new(16));
            let v16 = b.extract(v5, 4, Width::new(12));
            let v17 = b.extract(v14, 16, Width::new(1));
            let v18 = b.extract(v5, 2, Width::new(1));
            let v19 = b.extract(v9, 31, Width::new(1));
            let v20 = b.extract(v5, 0, Width::new(1));
            let v21 = b.concat(v19, v20);
            let v22 = b.concat(v18, v21);
            let v23 = b.concat(v17, v22);
            let v24 = b.concat(v16, v23);
            let v25 = b.extract(v24, 1, Width::new(15));
            let v26 = b.konst(Width::new(16), 0x0);
            let v27 = b.cmp(CmpOp::Eq, v15, v26);
            let v29 = b.konst(Width::new(1), 0x1);
            let v30 = b.konst(Width::new(1), 0x0);
            let v31 = b.select(v27, v29, v30);
            let v32 = b.concat(v25, v31);
            alu::State::new(b).write_bus_flags(s3, v15, v32);
        }
        33 if w & 0xffe00000 == 0x89e00000 => {
            let s1: u128 = (w >> 16) & 0x1f;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s1;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.konst(Width::new(16), s2);
            let v6 = b.bin(BinOp::And, v5, v4);
            let v7 = b.get(FLAGS);
            let v8 = b.extract(v7, 1, Width::new(15));
            let v9 = b.konst(Width::new(16), 0x0);
            let v10 = b.cmp(CmpOp::Eq, v6, v9);
            let v12 = b.konst(Width::new(1), 0x1);
            let v13 = b.konst(Width::new(1), 0x0);
            let v14 = b.select(v10, v12, v13);
            let v15 = b.concat(v8, v14);
            b.set(FLAGS, v15);
        }
        33 if w & 0xffe00000 == 0x8be00000 => {
            let s1: u128 = (w >> 16) & 0x1f;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s1;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.not(v4);
            let v6 = b.konst(Width::new(16), s2);
            let v7 = b.bin(BinOp::And, v6, v5);
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v8, 1, Width::new(15));
            let v10 = b.konst(Width::new(16), 0x0);
            let v11 = b.cmp(CmpOp::Eq, v7, v10);
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.select(v11, v13, v14);
            let v16 = b.concat(v9, v15);
            b.set(FLAGS, v16);
        }
        33 if w & 0xffe00000 == 0x8de00000 => {
            let s1: u128 = (w >> 16) & 0x1f;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s1;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.get(FLAGS);
            let v6 = b.sext(v4, Width::new(32));
            let s7: u128 = rt::sext(s2, 16, 32);
            let v8 = b.konst(Width::new(32), s7);
            let v9 = b.bin(BinOp::Sub, v6, v8);
            let v10 = b.konst(Width::new(1), 0x0);
            let v11 = b.concat(v10, v4);
            let s12: u128 = s2;
            let v13 = b.konst(Width::new(17), s12);
            let v14 = b.bin(BinOp::Sub, v11, v13);
            let v15 = b.extract(v14, 0, Width::new(16));
            let v16 = b.extract(v5, 4, Width::new(12));
            let v17 = b.extract(v14, 16, Width::new(1));
            let v18 = b.extract(v5, 2, Width::new(1));
            let v19 = b.extract(v9, 31, Width::new(1));
            let v20 = b.extract(v5, 0, Width::new(1));
            let v21 = b.concat(v19, v20);
            let v22 = b.concat(v18, v21);
            let v23 = b.concat(v17, v22);
            let v24 = b.concat(v16, v23);
            let v25 = b.extract(v24, 1, Width::new(15));
            let v26 = b.konst(Width::new(16), 0x0);
            let v27 = b.cmp(CmpOp::Eq, v15, v26);
            let v29 = b.konst(Width::new(1), 0x1);
            let v30 = b.konst(Width::new(1), 0x0);
            let v31 = b.select(v27, v29, v30);
            let v32 = b.concat(v25, v31);
            b.set(FLAGS, v32);
        }
        33 if w & 0xffe00000 == 0x8fe00000 => {
            let s1: u128 = (w >> 16) & 0x1f;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s1;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.get(FLAGS);
            let v6 = b.sext(v4, Width::new(32));
            let s7: u128 = rt::sext(s2, 16, 32);
            let v8 = b.konst(Width::new(32), s7);
            let v9 = b.bin(BinOp::Sub, v6, v8);
            let v10 = b.konst(Width::new(1), 0x0);
            let v11 = b.concat(v10, v4);
            let s12: u128 = s2;
            let v13 = b.konst(Width::new(17), s12);
            let v14 = b.bin(BinOp::Sub, v11, v13);
            let v15 = b.extract(v14, 0, Width::new(16));
            let v16 = b.extract(v5, 4, Width::new(12));
            let v17 = b.extract(v14, 16, Width::new(1));
            let v18 = b.extract(v5, 2, Width::new(1));
            let v19 = b.extract(v9, 31, Width::new(1));
            let v20 = b.extract(v5, 0, Width::new(1));
            let v21 = b.concat(v19, v20);
            let v22 = b.concat(v18, v21);
            let v23 = b.concat(v17, v22);
            let v24 = b.concat(v16, v23);
            let v25 = b.extract(v24, 1, Width::new(15));
            let v26 = b.konst(Width::new(16), 0x0);
            let v27 = b.cmp(CmpOp::Eq, v15, v26);
            let v29 = b.konst(Width::new(1), 0x1);
            let v30 = b.konst(Width::new(1), 0x0);
            let v31 = b.select(v27, v29, v30);
            let v32 = b.concat(v25, v31);
            alu::State::new(b).write_bus_flags(s3, v15, v32);
        }
        34 if w & 0xffff0000 == 0x47b80000 => {
            let s1: u128 = w & 0xffff;
            let v2 = alu::State::new(b).bus(0x28u128);
            let v3 = b.konst(Width::new(16), s1);
            let v4 = b.bin(BinOp::Or, v3, v2);
            let v5 = b.get(FLAGS);
            let v6 = b.extract(v5, 2, Width::new(14));
            let v7 = b.extract(v4, 15, Width::new(1));
            let v8 = b.extract(v5, 0, Width::new(1));
            let v9 = b.concat(v7, v8);
            let v10 = b.concat(v6, v9);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.konst(Width::new(16), 0x0);
            let v13 = b.cmp(CmpOp::Eq, v4, v12);
            let v15 = b.konst(Width::new(1), 0x1);
            let v16 = b.konst(Width::new(1), 0x0);
            let v17 = b.select(v13, v15, v16);
            let v18 = b.concat(v11, v17);
            alu::State::new(b).write_bus_flags(0x28u128, v4, v18);
        }
        34 if w & 0xffff0000 == 0x47b90000 => {
            let s1: u128 = w & 0xffff;
            let v2 = alu::State::new(b).bus(0x28u128);
            let s3: u128 = !s1 & 0xffff;
            let v4 = b.konst(Width::new(16), s3);
            let v5 = b.bin(BinOp::And, v4, v2);
            let v6 = b.get(FLAGS);
            let v7 = b.extract(v6, 2, Width::new(14));
            let v8 = b.extract(v5, 15, Width::new(1));
            let v9 = b.extract(v6, 0, Width::new(1));
            let v10 = b.concat(v8, v9);
            let v11 = b.concat(v7, v10);
            let v12 = b.extract(v11, 1, Width::new(15));
            let v13 = b.konst(Width::new(16), 0x0);
            let v14 = b.cmp(CmpOp::Eq, v5, v13);
            let v16 = b.konst(Width::new(1), 0x1);
            let v17 = b.konst(Width::new(1), 0x0);
            let v18 = b.select(v14, v16, v17);
            let v19 = b.concat(v12, v18);
            alu::State::new(b).write_bus_flags(0x28u128, v5, v19);
        }
        34 if w & 0xffff0000 == 0x47ba0000 => {
            let s1: u128 = w & 0xffff;
            let v2 = alu::State::new(b).bus(0x28u128);
            let v3 = b.konst(Width::new(16), s1);
            let v4 = b.bin(BinOp::Xor, v3, v2);
            let v5 = b.get(FLAGS);
            let v6 = b.extract(v5, 2, Width::new(14));
            let v7 = b.extract(v4, 15, Width::new(1));
            let v8 = b.extract(v5, 0, Width::new(1));
            let v9 = b.concat(v7, v8);
            let v10 = b.concat(v6, v9);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.konst(Width::new(16), 0x0);
            let v13 = b.cmp(CmpOp::Eq, v4, v12);
            let v15 = b.konst(Width::new(1), 0x1);
            let v16 = b.konst(Width::new(1), 0x0);
            let v17 = b.select(v13, v15, v16);
            let v18 = b.concat(v11, v17);
            alu::State::new(b).write_bus_flags(0x28u128, v4, v18);
        }
        34 if w & 0xffff0000 == 0x47bb0000 => {
            let s1: u128 = w & 0xffff;
            let v2 = alu::State::new(b).bus(0x28u128);
            let v3 = b.get(FLAGS);
            let v4 = b.sext(v2, Width::new(32));
            let s5: u128 = rt::sext(s1, 16, 32);
            let v6 = b.konst(Width::new(32), s5);
            let v7 = b.bin(BinOp::Add, v4, v6);
            let v8 = b.konst(Width::new(1), 0x0);
            let v9 = b.concat(v8, v2);
            let s10: u128 = s1;
            let v11 = b.konst(Width::new(17), s10);
            let v12 = b.bin(BinOp::Add, v9, v11);
            let v13 = b.extract(v12, 0, Width::new(16));
            let v14 = b.extract(v3, 4, Width::new(12));
            let v15 = b.extract(v12, 16, Width::new(1));
            let v16 = b.extract(v3, 2, Width::new(1));
            let v17 = b.extract(v7, 31, Width::new(1));
            let v18 = b.extract(v3, 0, Width::new(1));
            let v19 = b.concat(v17, v18);
            let v20 = b.concat(v16, v19);
            let v21 = b.concat(v15, v20);
            let v22 = b.concat(v14, v21);
            let v23 = b.extract(v22, 1, Width::new(15));
            let v24 = b.konst(Width::new(16), 0x0);
            let v25 = b.cmp(CmpOp::Eq, v13, v24);
            let v27 = b.konst(Width::new(1), 0x1);
            let v28 = b.konst(Width::new(1), 0x0);
            let v29 = b.select(v25, v27, v28);
            let v30 = b.concat(v23, v29);
            alu::State::new(b).write_bus_flags(0x28u128, v13, v30);
        }
        34 if w & 0xffff0000 == 0x47bc0000 => {
            let s1: u128 = w & 0xffff;
            let v2 = alu::State::new(b).bus(0x28u128);
            let v3 = b.konst(Width::new(16), s1);
            let v4 = b.bin(BinOp::And, v3, v2);
            let v5 = b.get(FLAGS);
            let v6 = b.extract(v5, 1, Width::new(15));
            let v7 = b.konst(Width::new(16), 0x0);
            let v8 = b.cmp(CmpOp::Eq, v4, v7);
            let v10 = b.konst(Width::new(1), 0x1);
            let v11 = b.konst(Width::new(1), 0x0);
            let v12 = b.select(v8, v10, v11);
            let v13 = b.concat(v6, v12);
            b.set(FLAGS, v13);
        }
        34 if w & 0xffff0000 == 0x47bd0000 => {
            let s1: u128 = w & 0xffff;
            let v2 = alu::State::new(b).bus(0x28u128);
            let v3 = b.not(v2);
            let v4 = b.konst(Width::new(16), s1);
            let v5 = b.bin(BinOp::And, v4, v3);
            let v6 = b.get(FLAGS);
            let v7 = b.extract(v6, 1, Width::new(15));
            let v8 = b.konst(Width::new(16), 0x0);
            let v9 = b.cmp(CmpOp::Eq, v5, v8);
            let v11 = b.konst(Width::new(1), 0x1);
            let v12 = b.konst(Width::new(1), 0x0);
            let v13 = b.select(v9, v11, v12);
            let v14 = b.concat(v7, v13);
            b.set(FLAGS, v14);
        }
        34 if w & 0xffff0000 == 0x47be0000 => {
            let s1: u128 = w & 0xffff;
            let v2 = alu::State::new(b).bus(0x28u128);
            let v3 = b.get(FLAGS);
            let v4 = b.sext(v2, Width::new(32));
            let s5: u128 = rt::sext(s1, 16, 32);
            let v6 = b.konst(Width::new(32), s5);
            let v7 = b.bin(BinOp::Sub, v4, v6);
            let v8 = b.konst(Width::new(1), 0x0);
            let v9 = b.concat(v8, v2);
            let s10: u128 = w & 0x1ffff;
            let v11 = b.konst(Width::new(17), s10);
            let v12 = b.bin(BinOp::Sub, v9, v11);
            let v13 = b.extract(v12, 0, Width::new(16));
            let v14 = b.extract(v3, 4, Width::new(12));
            let v15 = b.extract(v12, 16, Width::new(1));
            let v16 = b.extract(v3, 2, Width::new(1));
            let v17 = b.extract(v7, 31, Width::new(1));
            let v18 = b.extract(v3, 0, Width::new(1));
            let v19 = b.concat(v17, v18);
            let v20 = b.concat(v16, v19);
            let v21 = b.concat(v15, v20);
            let v22 = b.concat(v14, v21);
            let v23 = b.extract(v22, 1, Width::new(15));
            let v24 = b.konst(Width::new(16), 0x0);
            let v25 = b.cmp(CmpOp::Eq, v13, v24);
            let v27 = b.konst(Width::new(1), 0x1);
            let v28 = b.konst(Width::new(1), 0x0);
            let v29 = b.select(v25, v27, v28);
            let v30 = b.concat(v23, v29);
            b.set(FLAGS, v30);
        }
        34 if w & 0xffff0000 == 0x47bf0000 => {
            let s1: u128 = w & 0xffff;
            let v2 = alu::State::new(b).bus(0x28u128);
            let v3 = b.get(FLAGS);
            let v4 = b.sext(v2, Width::new(32));
            let s5: u128 = rt::sext(s1, 16, 32);
            let v6 = b.konst(Width::new(32), s5);
            let v7 = b.bin(BinOp::Sub, v4, v6);
            let v8 = b.konst(Width::new(1), 0x0);
            let v9 = b.concat(v8, v2);
            let s10: u128 = s1;
            let v11 = b.konst(Width::new(17), s10);
            let v12 = b.bin(BinOp::Sub, v9, v11);
            let v13 = b.extract(v12, 0, Width::new(16));
            let v14 = b.extract(v3, 4, Width::new(12));
            let v15 = b.extract(v12, 16, Width::new(1));
            let v16 = b.extract(v3, 2, Width::new(1));
            let v17 = b.extract(v7, 31, Width::new(1));
            let v18 = b.extract(v3, 0, Width::new(1));
            let v19 = b.concat(v17, v18);
            let v20 = b.concat(v16, v19);
            let v21 = b.concat(v15, v20);
            let v22 = b.concat(v14, v21);
            let v23 = b.extract(v22, 1, Width::new(15));
            let v24 = b.konst(Width::new(16), 0x0);
            let v25 = b.cmp(CmpOp::Eq, v13, v24);
            let v27 = b.konst(Width::new(1), 0x1);
            let v28 = b.konst(Width::new(1), 0x0);
            let v29 = b.select(v25, v27, v28);
            let v30 = b.concat(v23, v29);
            alu::State::new(b).write_bus_flags(0x28u128, v13, v30);
        }
        35 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            let s3: u128 = (0x4u128 << 3) | s1;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.konst(Width::new(16), s2);
            let v6 = b.bin(BinOp::Or, v5, v4);
            let v7 = b.get(FLAGS);
            let v8 = b.extract(v7, 2, Width::new(14));
            let v9 = b.extract(v6, 15, Width::new(1));
            let v10 = b.extract(v7, 0, Width::new(1));
            let v11 = b.concat(v9, v10);
            let v12 = b.concat(v8, v11);
            let v13 = b.extract(v12, 1, Width::new(15));
            let v14 = b.konst(Width::new(16), 0x0);
            let v15 = b.cmp(CmpOp::Eq, v6, v14);
            let v17 = b.konst(Width::new(1), 0x1);
            let v18 = b.konst(Width::new(1), 0x0);
            let v19 = b.select(v15, v17, v18);
            let v20 = b.concat(v13, v19);
            alu::State::new(b).write_bus_flags(s3, v6, v20);
        }
        36 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            let s3: u128 = (0x4u128 << 3) | s1;
            let v4 = alu::State::new(b).bus(s3);
            let s5: u128 = !s2 & 0xffff;
            let v6 = b.konst(Width::new(16), s5);
            let v7 = b.bin(BinOp::And, v6, v4);
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v8, 2, Width::new(14));
            let v10 = b.extract(v7, 15, Width::new(1));
            let v11 = b.extract(v8, 0, Width::new(1));
            let v12 = b.concat(v10, v11);
            let v13 = b.concat(v9, v12);
            let v14 = b.extract(v13, 1, Width::new(15));
            let v15 = b.konst(Width::new(16), 0x0);
            let v16 = b.cmp(CmpOp::Eq, v7, v15);
            let v18 = b.konst(Width::new(1), 0x1);
            let v19 = b.konst(Width::new(1), 0x0);
            let v20 = b.select(v16, v18, v19);
            let v21 = b.concat(v14, v20);
            alu::State::new(b).write_bus_flags(s3, v7, v21);
        }
        37 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            let s3: u128 = (0x4u128 << 3) | s1;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.konst(Width::new(16), s2);
            let v6 = b.bin(BinOp::Xor, v5, v4);
            let v7 = b.get(FLAGS);
            let v8 = b.extract(v7, 2, Width::new(14));
            let v9 = b.extract(v6, 15, Width::new(1));
            let v10 = b.extract(v7, 0, Width::new(1));
            let v11 = b.concat(v9, v10);
            let v12 = b.concat(v8, v11);
            let v13 = b.extract(v12, 1, Width::new(15));
            let v14 = b.konst(Width::new(16), 0x0);
            let v15 = b.cmp(CmpOp::Eq, v6, v14);
            let v17 = b.konst(Width::new(1), 0x1);
            let v18 = b.konst(Width::new(1), 0x0);
            let v19 = b.select(v15, v17, v18);
            let v20 = b.concat(v13, v19);
            alu::State::new(b).write_bus_flags(s3, v6, v20);
        }
        38 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            let s3: u128 = (0x4u128 << 3) | s1;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.konst(Width::new(16), s2);
            let v6 = b.bin(BinOp::And, v5, v4);
            let v7 = b.get(FLAGS);
            let v8 = b.extract(v7, 1, Width::new(15));
            let v9 = b.konst(Width::new(16), 0x0);
            let v10 = b.cmp(CmpOp::Eq, v6, v9);
            let v12 = b.konst(Width::new(1), 0x1);
            let v13 = b.konst(Width::new(1), 0x0);
            let v14 = b.select(v10, v12, v13);
            let v15 = b.concat(v8, v14);
            b.set(FLAGS, v15);
        }
        39 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            let s3: u128 = (0x4u128 << 3) | s1;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.not(v4);
            let v6 = b.konst(Width::new(16), s2);
            let v7 = b.bin(BinOp::And, v6, v5);
            let v8 = b.get(FLAGS);
            let v9 = b.extract(v8, 1, Width::new(15));
            let v10 = b.konst(Width::new(16), 0x0);
            let v11 = b.cmp(CmpOp::Eq, v7, v10);
            let v13 = b.konst(Width::new(1), 0x1);
            let v14 = b.konst(Width::new(1), 0x0);
            let v15 = b.select(v11, v13, v14);
            let v16 = b.concat(v9, v15);
            b.set(FLAGS, v16);
        }
        72 => {
            let s1: u128 = (w >> 27) & 0x1;
            let s2: u128 = (w >> 24) & 0x7;
            let s3: u128 = (w >> 19) & 0x3;
            let s4: u128 = (w >> 16) & 0x7;
            let s5: u128 = w & 0xffff;
            alu::State::new(b).mul_load(s2, s4, s3, s5, s1);
        }
        80 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = (w >> 19) & 0x3;
            let s3: u128 = (w >> 16) & 0x7;
            let s4: u128 = w & 0xffff;
            alu::State::new(b).msu_load(s3, s2, s4, s1);
        }
        89 => {
            let s1: u128 = (w >> 16) & 0xff;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s2;
            alu::State::new(b).block_repeat(0x0u128, s1, s3, next);
        }
        90 => {
            let s1: u128 = (w >> 21) & 0x3;
            let s2: u128 = (w >> 16) & 0x1f;
            let s3: u128 = w & 0xffff;
            let s4: u128 = s2;
            let s5: u128 = (s1 << 16) | s3;
            alu::State::new(b).block_repeat(0x1u128, s4, s5, next);
        }
        91 => {
            let s1: u128 = (w >> 16) & 0x3;
            let s2: u128 = w & 0xffff;
            let s3: u128 = (s1 << 16) | s2;
            alu::State::new(b).block_repeat(0x2u128, 0x0u128, s3, next);
        }
        104 => {
            let s1: u128 = (w >> 20) & 0x3;
            let s2: u128 = (w >> 16) & 0xf;
            let s3: u128 = w & 0xffff;
            let s4: u128 = (s1 << 16) | s3;
            let table = [0x4003002002003001001000u128, 0x4002002001000c0020010008u128];
            let mask = table[(s2 >> 3) as usize] >> (12 * (s2 & 7)) & 0xfff;
            let clear = 0x309du128 >> s2 & 1 != 0;
            *next = branch(b, *next, s4, 0x0u128, mask, clear);
        }
        107 => {
            let s1: u128 = (w >> 20) & 0x3;
            let s2: u128 = (w >> 16) & 0xf;
            let s3: u128 = w & 0xffff;
            let s4: u128 = (s1 << 16) | s3;
            alu::State::new(b).call_direct(s4, 0x0u128, s2, next);
        }
        128 => {
            let s1: u128 = w & 0xffff;
            alu::State::new(b).push_imm(s1);
        }
        164 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            let s3: u128 = (0x4u128 << 3) | s1;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.konst(Width::new(16), 0x0);
            let v6 = b.concat(v5, v4);
            let s7: i128 = s2 as i128;
            let v8 = b.konst(Width::new(128), (s7) as u128);
            let v9 = b.extract(v8, 0, Width::new(32));
            let v10 = b.bin(BinOp::LShr, v6, v9);
            let v11 = b.get(FLAGS);
            let v12 = b.extract(v11, 1, Width::new(15));
            let v13 = b.extract(v10, 0, Width::new(1));
            let v14 = b.concat(v12, v13);
            b.set(FLAGS, v14);
        }
        192 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).store_low(s1, s2, 0x0u128);
        }
        193 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).store_low(s1, s2, 0x1u128);
        }
        195 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).load_ax(s2, s1, 0x0u128);
        }
        203 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s1;
            alu::State::new(b).load_immediate(s2, s3, 0x0u128);
        }
        204 => {
            let s1: u128 = (w >> 16) & 0x1f;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).load_immediate(s2, s1, 0x1u128);
        }
        214 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).load_ax(s2, s1, 0x1u128);
        }
        231 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s1;
            alu::State::new(b).load_immediate(s2, s3, 0x6u128);
        }
        232 => {
            let s1: u128 = w & 0xffff;
            write(b, R6, s1);
        }
        233 => {
            let s1: u128 = w & 0xffff;
            write(b, REPC, s1);
        }
        234 => {
            let s1: u128 = w & 0xffff;
            write(b, STEPI0, s1);
        }
        235 => {
            let s1: u128 = w & 0xffff;
            write(b, STEPJ0, s1);
        }
        236 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s1;
            alu::State::new(b).load_immediate(s2, s3, 0x7u128);
        }
        261 => {
            let s4: u128 = w & 0xffff;
            let v5 = b.get(R7);
            let v6 = offset(b, v5, s4);
            let v7 = b.get(REPC);
            data_write(b, v6, v7);
        }
        262 => {
            let s1: u128 = (w >> 16) & 0xf;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).status_offset(s1, s2, 0x0u128);
        }
        263 => {
            let s4: u128 = w & 0xffff;
            let v5 = b.get(R7);
            let v6 = offset(b, v5, s4);
            let v7 = data_read(b, v6);
            b.set(REPC, v7);
        }
        264 => {
            let s1: u128 = (w >> 16) & 0xf;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).status_offset(s1, s2, 0x1u128);
        }
        _ => return false,
    }
    true
}
