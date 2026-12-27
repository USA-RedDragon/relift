use std::io::{self, BufRead};

fn main() {
    let mut lines = io::stdin().lock().lines();
    for word in 0..=u16::MAX {
        let line = lines.next().unwrap().unwrap();
        let fields: Vec<_> = line.split_whitespace().collect();
        assert_eq!(fields[0], format!("{word:04x}"));
        let expected = (fields[2] != "*").then(|| {
            (
                fields[1].parse().unwrap(),
                fields[2],
                fields[3].parse().unwrap(),
            )
        });
        assert_eq!(relift_cpu_teak::decode(word), expected, "{word:04x}");
    }
    assert!(lines.next().is_none());
}
