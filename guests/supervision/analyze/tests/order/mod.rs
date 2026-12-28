use relift_supervision_analyze::{Config, Image, Report, analyze as discover};

pub fn analyze(img: &Image, extra: &[u16], config: Config) -> Report {
    relift_discover::engine::agenda::check_order(
        || discover(img, extra, config),
        |a, b| {
            assert_eq!(a.code, b.code);
            assert_eq!(a.unresolved, b.unresolved);
        },
    )
}
