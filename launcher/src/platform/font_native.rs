pub(crate) fn face(family: &str, style: &str) -> Option<Vec<u8>> {
    let pattern = format!("{family}:style={style}");
    let output = relift_proc::command("fc-match")
        .args(["-f", "%{style}\n%{file}", &pattern])
        .output()
        .ok()
        .filter(|o| o.status.success())?;
    let text = String::from_utf8(output.stdout).ok()?;
    let (found, path) = text.split_once('\n')?;
    if !found
        .split(',')
        .any(|candidate| candidate.eq_ignore_ascii_case(style))
    {
        return None;
    }
    std::fs::read(path).ok()
}
