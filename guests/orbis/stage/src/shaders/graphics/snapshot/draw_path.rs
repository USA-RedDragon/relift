use super::{Guard, Plan};
use std::fmt::{self, Write};

impl Plan {
    pub(super) fn path_id(&mut self, path: &[Guard]) -> usize {
        if path.is_empty() {
            return 0;
        }
        self.paths.push(path.to_vec());
        self.paths.len()
    }

    pub(super) fn emit_paths(&self, c: &mut String, row: usize) -> Result<String, fmt::Error> {
        if self.paths.is_empty() {
            return Ok(String::new());
        }
        writeln!(c, "static const rl_orbis_draw_test pixel_tests{row}[] = {{")?;
        for test in self.paths.iter().flatten() {
            writeln!(
                c,
                "    {{ {}u, {}u, {} }},",
                test.source,
                test.value,
                u32::from(test.equal)
            )?;
        }
        writeln!(c, "}};")?;
        writeln!(c, "static const rl_orbis_draw_path pixel_paths{row}[] = {{")?;
        let mut offset = 0;
        for path in &self.paths {
            writeln!(
                c,
                "    {{ .tests = pixel_tests{row} + {offset}, .path_count = {} }},",
                path.len()
            )?;
            offset += path.len();
        }
        writeln!(c, "}};")?;
        Ok(format!(
            ", .pixel_paths = pixel_paths{row}, .pixel_path_count = {}",
            self.paths.len()
        ))
    }
}
