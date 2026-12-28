use relift_n64_analyze::{AnalyzeError, Report};

pub fn check(run: impl Fn() -> Result<Report, AnalyzeError>) -> Result<Report, AnalyzeError> {
    relift_discover::engine::agenda::check_order(run, |a, b| {
        let (Ok(a), Ok(b)) = (a, b) else {
            assert_eq!(a.is_ok(), b.is_ok());
            return;
        };
        let starts = |r: &Report| {
            r.functions
                .iter()
                .map(|f| (f.segment, f.addr))
                .collect::<std::collections::BTreeSet<_>>()
        };
        let open = |r: &Report| {
            r.unresolved
                .iter()
                .map(|s| (s.segment, s.site))
                .collect::<std::collections::BTreeSet<_>>()
        };
        assert_eq!(starts(a), starts(b));
        assert_eq!(open(a), open(b));
        assert_eq!(a.rsp_layouts, b.rsp_layouts);
    })
}
