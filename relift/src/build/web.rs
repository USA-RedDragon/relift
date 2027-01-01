//! Build the standalone browser viewer from the project title.

use std::io;
use std::path::Path;

/// Write the standalone viewer beside the streaming Wasm module and its notices.
pub(super) fn stage_viewer(dir: &Path) -> io::Result<()> {
    let viewer = dir.join("index.html");
    crate::runtime_notices::require_kind(&viewer, false)?;
    let project = std::fs::read_to_string(dir.join(crate::projectfile::FILE))?
        .parse::<toml::Table>()
        .map_err(|err| io::Error::new(io::ErrorKind::InvalidData, err))?;
    let title = project
        .get("game")
        .and_then(|game| {
            ["title", "name"].into_iter().find_map(|key| {
                game.get(key)?
                    .as_str()
                    .map(str::trim)
                    .filter(|title| !title.is_empty())
            })
        })
        .unwrap_or("relift");
    let html = render_viewer(title);
    relift_cache::write_if_changed(&viewer, html.as_bytes())?;
    Ok(())
}

fn inline_script(source: &str) -> String {
    source
        .lines()
        .map(|line| line.strip_prefix("export ").unwrap_or(line))
        .collect::<Vec<_>>()
        .join("\n")
}

fn viewer_template() -> String {
    let input = inline_script(include_str!("../../../runtime/host/wasm/input.js"));
    include_str!("../../../runtime/host/wasm/index.html")
        .replace("'RELIFT_BROWSER_INPUT';", &input)
        .replace(
            "RELIFT_MENU_FONT",
            &crate::identity::base64(include_bytes!("../../../assets/fonts/NotoSans-Bold.ttf")),
        )
        .replace(
            "RELIFT_FONT_LICENSE",
            &crate::identity::base64(include_bytes!("../../../assets/fonts/LICENSE-NotoSans.txt")),
        )
}

fn render_viewer(title: &str) -> String {
    viewer_template().replacen(
        r#"<p id="game-title">relift</p>"#,
        &format!(r#"<p id="game-title">{}</p>"#, html_text(title)),
        1,
    )
}

fn html_text(text: &str) -> String {
    text.replace('&', "&amp;")
        .replace('<', "&lt;")
        .replace('>', "&gt;")
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;
    use std::path::PathBuf;

    struct Scratch(PathBuf);

    impl Drop for Scratch {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    #[test]
    fn staged_wasm_viewer_treats_project_title_as_text() {
        let root = Scratch(
            std::env::temp_dir().join(format!("relift-wasm-viewer-{}", std::process::id())),
        );
        fs::create_dir(&root.0).unwrap();
        let template = viewer_template();
        assert!(template.contains("function keyMessage("));
        assert!(!template.contains("RELIFT_BROWSER_INPUT"));
        let (before, after) = template
            .split_once(r#"<p id="game-title">relift</p>"#)
            .unwrap();
        for (project, title) in [
            (
                "[game]\ntitle = '  </p><script>test</script> & café  '\nname = 'fallback'\n",
                "&lt;/p&gt;&lt;script&gt;test&lt;/script&gt; &amp; café",
            ),
            ("[game]\ntitle = '  '\nname = '  A & B  '\n", "A &amp; B"),
            ("[game]\ntitle = 42\nname = ' '\n", "relift"),
            ("", "relift"),
        ] {
            relift_cache::write_if_changed(
                &root.0.join(crate::projectfile::FILE),
                project.as_bytes(),
            )
            .unwrap();
            stage_viewer(&root.0).unwrap();
            let actual = fs::read(root.0.join("index.html")).unwrap();
            let expected = format!("{before}<p id=\"game-title\">{title}</p>{after}");
            assert!(
                actual == expected.as_bytes(),
                "viewer changed for {project:?}"
            );
        }
    }
}
