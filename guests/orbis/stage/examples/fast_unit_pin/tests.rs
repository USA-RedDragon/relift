use super::*;
use relift_gpu_amdgpu::lower::fast_aot::Obligation;
use relift_orbis_stage::fast_aot::geometry::{GeometryPin, unit::UnitRecord};

#[test]
fn one_store_has_its_own_contract() {
    let (h, code) = store_input();
    assert!(UnitPin::compile(&h, &code, &USERS, SLOTS).is_err());
    let row = UnitPin::store_fixture(&h, &code, &USERS, SLOTS).unwrap();
    let r = &row.geometry;
    assert_eq!(r.publication_words, 901 + 12);
    assert_eq!(r.scratch_words, 7696 + 64 * 9);
    assert_eq!(
        r.rows.iter().map(|p| p.0).collect::<Vec<_>>(),
        [0, 1, 2, 3, 5, 7]
    );
    assert_eq!(
        &r.required[18..],
        &[
            Obligation::StoreReadDisjointness,
            Obligation::StoreOrderAndCommit
        ]
    );
    let (h, code) = input();
    assert!(UnitPin::store_fixture(&h, &code, &USERS, SLOTS).is_err());
}

const POINT: &[Obligation] = {
    use Obligation::*;
    &[
        DirectPointDraw,
        MatchingProgramAndControls,
        NoSystemDebugger,
        WaveMembership,
        EntryValues,
        UserPlacement,
        LaneReadiness,
        CounterRetirement,
        FloatSemantics,
        ImmutableReadAuthority,
        DescriptorPolicy,
        LdsOwnershipAndVisibility,
        OneReachedAllocation,
        AllocationVisibility,
        PhysicalSlots,
        LinkedOutputs,
        CapacityAndDisjointBindings,
        FaultFreeCommit,
    ]
};

#[test]
fn unit_pin_round_trip() {
    let (h, code) = input();
    let pin = UnitPin::compile(&h, &code, &USERS, SLOTS).unwrap();
    let fresh = UnitPin::compile(&h, &code, &USERS, SLOTS).unwrap();
    assert_eq!(pin.verify(std::slice::from_ref(fresh.record())), Ok(()));
    let row = pin.record();
    let r = &row.geometry;
    assert_eq!(row.contract, 2);
    assert_eq!(r.required[0], Obligation::UnitGroupDraw);
    assert!(!r.required.contains(&Obligation::DirectPointDraw));
    assert_eq!(&r.required[1..], &POINT[1..]);
    assert_eq!((r.groups, r.start_valid, r.wave_size), (1, 127, 64));
    assert_eq!(row.slots, [SLOTS; 2]);
    assert_eq!(r.variants.each_ref().map(|v| v.waves), [1, 2]);
    assert!(r.variants[0].compute != r.variants[1].compute);
    assert_eq!(&*r.users, &USERS);
    assert_eq!(&*r.entry_users, &USERS);
    assert!(r.omitted_users.is_empty());
    assert_eq!(
        r.rows.iter().map(|p| p.0).collect::<Vec<_>>(),
        [0, 1, 2, 3, 7]
    );
    assert!(r.rows.iter().all(|p| p.1 != 0));
    let bytes = |s: &[u32]| s.iter().flat_map(|w| w.to_le_bytes()).collect::<Vec<_>>();
    assert_eq!(bytes(&r.header), h);
    assert_eq!(bytes(&r.payload), code);
    assert_eq!(bytes(&r.reachable), code[..code.len() - 4]);
    assert_eq!(
        GeometryPin::compile(&h, &code, &USERS, false, None, None)
            .err()
            .as_deref(),
        Some("FAST LDS_SIZE")
    );
    assert_eq!(pin.verify(&[]), Err("FAST missing unit record"));
    assert_eq!(
        pin.verify(&[row.clone(), row.clone()]),
        Err("FAST ambiguous unit records")
    );
}

#[test]
fn unit_pin_rejects_extended_header() {
    let (mut h, code) = input();
    let pin = UnitPin::compile(&h, &code, &USERS, SLOTS).unwrap();
    let required = &pin.record().geometry.required;
    assert_eq!(required[0], Obligation::UnitGroupDraw);
    assert!(!required.contains(&Obligation::UnknownContextEffect));

    let cx = h[96..144].to_vec();
    h[96..144].fill(0);
    h.extend([0x80, 17, 0x80, 23].into_iter().flat_map(u32::to_le_bytes));
    h[236..].rotate_left(16);
    let delta = (h.len() - 24) as u64;
    h[24..32].copy_from_slice(&delta.to_le_bytes());
    h.extend(cx);
    for word in [0x291u32, 0x400801, 0x1ff, 128, 0x2ab, 17, 0x2ce, 128] {
        h.extend(word.to_le_bytes());
    }
    let len = h.len() as u32;
    h[64..68].copy_from_slice(&len.to_le_bytes());
    h[91..93].copy_from_slice(&[10, 6]);
    assert_eq!(
        UnitPin::compile(&h, &code, &USERS, SLOTS).err().as_deref(),
        Some("FAST unit register profile")
    );
}

#[test]
fn unit_pin_limits() {
    let (h, code) = input();
    let pin = UnitPin::compile(&h, &code, &USERS, SLOTS).unwrap();
    for (declared, reserved, stop) in [
        ([3, 1], [3, 2], "FAST unit reserved primitives"),
        ([3, 1], [4, 1], "FAST unit reserved vertices"),
        ([3, 2], [3, 1], "FAST unit declared primitives"),
        ([4, 1], [3, 1], "FAST unit declared vertices"),
        ([1, 3], [3, 1], "FAST unit declared vertices"),
        ([3, 1], [1, 3], "FAST unit reserved vertices"),
    ] {
        let key = SlotKey { declared, reserved };
        let result = UnitPin::compile(&h, &code, &USERS, key);
        assert_eq!(
            result.err().as_deref(),
            Some(stop),
            "unit budget admission: {stop}"
        );
        for index in 0..2 {
            let mut row = pin.record().clone();
            row.slots[index] = key;
            assert_eq!(pin.verify(&[row]), Err(stop));
        }
    }
}

#[test]
fn unit_pin_identity() {
    let (mut h, mut code) = input();
    let pin = UnitPin::compile(&h, &code, &USERS, SLOTS).unwrap();
    let reject = |edit: &dyn Fn(&mut UnitRecord), stop| {
        let mut row = pin.record().clone();
        edit(&mut row);
        assert_eq!(pin.verify(&[row]), Err(stop));
    };
    reject(&|x| x.contract = 1, "FAST unit contract");
    reject(
        &|x| x.geometry.required = POINT.to_vec(),
        "FAST unit obligations",
    );
    reject(&|x| x.geometry.users.swap(0, 1), "FAST unit users");
    reject(
        &|x| x.geometry.entry_users.swap(0, 1),
        "FAST unit entry users",
    );
    reject(
        &|x| std::mem::swap(&mut x.geometry.entry_users, &mut x.geometry.omitted_users),
        "FAST unit entry users",
    );
    reject(
        &|x| x.geometry.omitted_users = Box::new([10]),
        "FAST unit omitted users",
    );
    reject(&|x| x.geometry.rows.swap(0, 1), "FAST unit rows");
    reject(&|x| x.geometry.rows[0].1 ^= 1, "FAST unit rows");
    reject(&|x| x.geometry.start_valid ^= 1, "FAST unit start");
    reject(&|x| x.geometry.variants.swap(0, 1), "FAST unit variant");
    reject(
        &|x| x.geometry.variants[1].entry.words += 1,
        "FAST unit variant",
    );
    reject(&|x| x.geometry.reader[0] ^= 1, "FAST unit reader");
    reject(&|x| x.geometry.header[0] ^= 1, "FAST unit original");
    reject(&|x| x.geometry.reachable[0] ^= 1, "FAST unit original");
    reject(&|x| x.geometry.publication_words += 1, "FAST unit metadata");
    *code.last_mut().unwrap() ^= 1;
    let suffix = UnitPin::compile(&h, &code, &USERS, SLOTS).unwrap();
    assert!(pin.record().geometry.variants == suffix.record().geometry.variants);
    assert_eq!(
        pin.verify(std::slice::from_ref(suffix.record())),
        Err("FAST unit original")
    );
    code.swap(36, 37);
    let other = UnitPin::compile(&h, &code, &USERS, SLOTS).unwrap();
    for i in 0..2 {
        reject(
            &|x| x.geometry.variants[i] = other.record().geometry.variants[i].clone(),
            "FAST unit variant",
        );
    }
    h[132] = 128;
    assert_eq!(
        UnitPin::compile(&h, &code, &USERS, SLOTS).err().as_deref(),
        Some("FAST amplification")
    );
    h[132] = 1;
    h.truncate(h.len() - 4);
    let len = h.len() as u32;
    h[64..68].copy_from_slice(&len.to_le_bytes());
    assert_eq!(
        UnitPin::compile(&h, &code, &USERS, SLOTS).err().as_deref(),
        Some("sh_table")
    );
}
