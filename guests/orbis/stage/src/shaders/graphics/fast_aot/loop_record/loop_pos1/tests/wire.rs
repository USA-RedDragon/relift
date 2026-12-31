use super::*;

#[test]
fn clip_wire_round_trip() {
    for (params, mask) in [(9, 1), (10, 15)] {
        let (h, code) = input(params, mask);
        let pin = compile(&h, &code, params).unwrap();
        let bytes = pin.encode_wire().unwrap();
        let independent = compile(&h, &code, params).unwrap();
        assert!(independent.decode_wire(&bytes).unwrap() == pin.record());
        authored::wire::exercise(&bytes, |b| independent.decode_wire(b).is_ok());
        let row = independent.record();
        authored::wire::oracle::save(
            &format!("clip{params}"),
            &bytes,
            &row.body,
            Some(&row),
            |b| independent.decode_wire(b).err(),
        );
    }
}
