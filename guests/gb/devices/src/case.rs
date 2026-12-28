//! The in-process test-case harness: grades a run by the protocols of
//! rustyboi-test-runner, observed at instruction boundaries.
//!
//! The lifted CPU owns stepping, so a case is a state machine that the
//! runtime polls at every instruction boundary ([`Case::poll`]). Each poll
//! first accounts for the instruction that ran since the previous one (its
//! cycles, the frame it may have completed), which is what the runner does
//! after `step_instruction`, and then does what the runner does before the
//! next step (scripted input, the done marker, the serial capture).
//!
//! A case is described by newline-separated `key=value` lines:
//!
//! - `protocol`: `run`, `mem`, `mooneye`, `mooneye_ed`, `serial`,
//!   `serial_text`, `blargg_mem`, `png`, `png_fixed`, `png_layout`,
//!   `png_shootout`, `sram`, `region_dump`, `gambatte_hex`, `gambatte_audio`
//!   or `gambatte_png`; `audio_period` uses `periods`, a comma-separated
//!   list of expected periods in hundredths of a host audio sample, and an
//!   optional corresponding list of expected window sizes in `audio_samples`.
//!   `audio_envelope` and `audio_envelope_cgb` use a reference `clock_hz`
//!   for 64 Hz envelope transition timing, with the latter testing both speeds.
//! - `frames`: the budget in frames (default 15); `cycles`: the budget in
//!   cycles (the cap of the mooneye protocols, default 250000000; the budget
//!   of `run` when `frames` is absent).
//! - `done_pc`: with `sram`, compare only when the guest reaches this address;
//!   reaching the frame budget first reports an unfinished capture.
//! - `marker` (0x40 or 0xED), `addr`, `expect`, `capture` (`sc_edge` or
//!   `sb_change`), `pass_text`, `fail_text` (repeatable), `expect_hex`,
//!   `audible`, `ref` (repeatable, absolute paths), `skip` (repeatable,
//!   `start-end` as a half-open byte range), `region` (`oam` or `vram`),
//!   `input` (`frame[@ly]:buttons,...`, buttons joined by `+`, `-` releases
//!   all), `cart` (`lazy_sram_cs`) and `mode` (read and ignored: the
//!   hardware is the machine's, and the colours of a PNG reference decide the colour conversion).
//! - `device=printer`: attach a Game Boy Printer for this scripted case.
//!   `protocol=printer` requires a memory verdict (`addr`/`expect`) and one
//!   `ref`: sheets, margins, palette and exposure bytes, then 160-wide shades.
//! - `device=ir-rp` or `device=ir-cart`: light the scripted peer for the selected
//!   infrared port. A passing mooneye case must also light its own emitter.
//!
//! `protocol=run` grades nothing: it runs `frames` LCD frames (or `cycles`)
//! and passes, reporting `frame <16 hex digits> serial <escaped text>`.

use crate::imaging::{self, FrameMismatch};
use crate::{Rlgbd, RlgbdRegs};
use rustyboi_core_lib::ir::{IrPort, ScriptedIrPeer};
use rustyboi_core_lib::ppu::{ColorCorrection, LY};
use std::ops::Range;
use std::path::PathBuf;

const CYCLES_PER_FRAME: u64 = 70224;
const MAX_CYCLES_UNTIL_LCD_FRAME: u32 = 70224 * 64;
const DUMP_MIN_FRAMES: u64 = 64;
const DEFAULT_FRAMES: u64 = 15;
const MOONEYE_CAP: u64 = 250_000_000;
const STOPPED_CYCLES: u32 = 4;

/// The answer of a poll.
#[repr(i32)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Verdict {
    /// The case runs on.
    Continue = 0,
    /// The case passed.
    Pass = 1,
    /// The case failed.
    Fail = 2,
    /// The case cannot run in this mode.
    Unsupported = 3,
    /// The verdict needs the CPU registers; supply them and poll again.
    NeedRegs = 4,
}

enum Kind {
    Run,
    Mem {
        addr: u16,
        expect: u8,
        paper: Option<PathBuf>,
    },
    Mooneye {
        marker: u8,
    },
    Serial {
        pass: String,
        fails: Vec<String>,
        sc_edge: bool,
    },
    BlarggMem,
    Csp {
        path: PathBuf,
        fixed: bool,
        recolor: bool,
    },
    Shootout {
        refs: Vec<PathBuf>,
    },
    Sram {
        path: PathBuf,
        skip: Vec<Range<usize>>,
        done_pc: Option<u16>,
    },
    Region {
        path: PathBuf,
        base: u16,
        name: &'static str,
    },
    Hex {
        expected: String,
    },
    GambattePng {
        path: PathBuf,
    },
    Audio {
        audible: bool,
    },
    Stereo {
        gains: Vec<[u8; 2]>,
    },
    AudioEdges {
        signs: Vec<[i8; 2]>,
    },
    AudioPeriod {
        periods: Vec<u64>,
        audio_samples: Option<Vec<u64>>,
    },
    Envelope {
        trials: usize,
        clock_hz: u32,
    },
}

#[derive(Clone, Copy)]
struct InputEvent {
    frame: u32,
    ly: Option<u8>,
    buttons: u8,
}

/// An open case.
pub(crate) struct Case {
    kind: Kind,
    frames: u64,
    frames_given: bool,
    cycle_key: Option<u64>,
    input: Vec<InputEvent>,
    input_next: usize,
    ir: Option<ScriptedIrPeer>,
    cycles: u64,
    last_now: Option<u64>,
    verdict: Option<(Verdict, String)>,
    pub(crate) regs: Option<RlgbdRegs>,
    frame_cycles: u32,
    frame_index: u64,
    budget: i64,
    total_budget: i64,
    last_norm: Option<Vec<u32>>,
    last_audio: Vec<(f32, f32)>,
    out: Vec<u8>,
    prev_start: bool,
    prev_sb: u8,
    saw_running: bool,
    worst: Option<FrameMismatch>,
    refs: Vec<Vec<u32>>,
    began: bool,
    awaiting_regs: bool,
    frames_at_open: u32,
}

fn num(text: &str) -> Result<u64, String> {
    let t = text.trim();
    match t.strip_prefix("0x").or_else(|| t.strip_prefix("0X")) {
        Some(h) => u64::from_str_radix(h, 16),
        None => t.parse(),
    }
    .map_err(|_| format!("bad number {text:?}"))
}

fn parse_input(script: &str) -> Result<Vec<InputEvent>, String> {
    let mut events = Vec::new();
    let mut last_frame = 0u32;
    for tok in script.split(',') {
        let tok = tok.trim();
        if tok.is_empty() {
            continue;
        }
        let (when, buttons_str) = tok
            .split_once(':')
            .ok_or_else(|| format!("bad input event {tok}: missing ':'"))?;
        let (frame_str, ly) = match when.split_once('@') {
            Some((f, ly)) => (
                f,
                Some(
                    ly.parse::<u8>()
                        .ok()
                        .filter(|ly| *ly <= 153)
                        .ok_or_else(|| format!("bad input event {tok}: LY must be 0-153"))?,
                ),
            ),
            None => (when, None),
        };
        let frame = frame_str
            .parse::<u32>()
            .map_err(|_| format!("bad input event {tok}: bad frame number"))?;
        if frame < last_frame {
            return Err(format!(
                "input events must be in non-decreasing frame order (event {tok})"
            ));
        }
        last_frame = frame;
        let mut buttons = 0u8;
        if buttons_str != "-" {
            for name in buttons_str.split('+') {
                buttons |= match name.trim().to_ascii_lowercase().as_str() {
                    "a" => crate::BTN_A,
                    "b" => crate::BTN_B,
                    "select" => crate::BTN_SELECT,
                    "start" => crate::BTN_START,
                    "right" => crate::BTN_RIGHT,
                    "left" => crate::BTN_LEFT,
                    "up" => crate::BTN_UP,
                    "down" => crate::BTN_DOWN,
                    other => return Err(format!("unknown button {other}")),
                };
            }
        }
        events.push(InputEvent { frame, ly, buttons });
    }
    Ok(events)
}

fn escape(bytes: &[u8]) -> String {
    let mut s = String::new();
    for &b in bytes {
        match b {
            b'\\' => s.push_str("\\\\"),
            b'\n' => s.push_str("\\n"),
            b'\r' => s.push_str("\\r"),
            b'\t' => s.push_str("\\t"),
            0x20..=0x7E => s.push(char::from(b)),
            _ => s.push_str(&format!("\\x{b:02x}")),
        }
    }
    s
}

fn verdict_tail(s: &str) -> String {
    let tail: String = s
        .chars()
        .rev()
        .take(60)
        .collect::<String>()
        .chars()
        .rev()
        .collect();
    tail.replace('\n', " ").trim().to_string()
}

fn parse_stereo_gains(v: &str) -> Result<Vec<[u8; 2]>, String> {
    v.split(',')
        .map(|pair| {
            let invalid = || format!("bad stereo gains {pair:?}");
            let (l, r) = pair.split_once(':').ok_or_else(invalid)?;
            let l: u8 = l.parse().map_err(|_| invalid())?;
            let r: u8 = r.parse().map_err(|_| invalid())?;
            if l > 8 || r > 8 || l.max(r) == 0 {
                return Err(invalid());
            }
            Ok([l, r])
        })
        .collect()
}

fn parse_edge_signs(v: &str) -> Result<Vec<[i8; 2]>, String> {
    fn sign(s: &str) -> Result<i8, String> {
        match s {
            "+" => Ok(1),
            "-" => Ok(-1),
            "0" => Ok(0),
            _ => Err(format!("bad audio edge sign {s:?}")),
        }
    }
    v.split(',')
        .map(|pair| {
            let (l, r) = pair.split_once(':').unwrap_or((pair, pair));
            Ok([sign(l)?, sign(r)?])
        })
        .collect()
}

fn compare_dump(
    label: &str,
    expected: &[u8],
    actual: &[u8],
    skip: &[Range<usize>],
) -> Result<(), String> {
    if actual.len() < expected.len() {
        return Err(format!(
            "{label}: captured region too small ({} bytes available, {} expected)",
            actual.len(),
            expected.len()
        ));
    }
    for (offset, (&want, &got)) in expected.iter().zip(actual.iter()).enumerate() {
        if skip.iter().any(|range| range.contains(&offset)) {
            continue;
        }
        if want != got {
            return Err(format!(
                "{label}: first mismatch at offset {offset:#06X}: expected {want:#04X}, got {got:#04X}",
            ));
        }
    }
    Ok(())
}

fn compare_printer_paper(m: &mut Rlgbd, path: &std::path::Path) -> Result<(), String> {
    const WIDTH: usize = 160;
    let bytes = std::fs::read(path).map_err(|e| format!("could not read printer paper: {e}"))?;
    let (metadata, shades) = bytes
        .split_at_checked(4)
        .ok_or("short printer paper reference")?;
    if shades.is_empty() || !shades.len().is_multiple_of(WIDTH) {
        return Err("invalid printer paper reference dimensions".into());
    }
    let sheets = m.gb.take_printer_sheets();
    let [sheet] = sheets.as_slice() else {
        return Err(format!(
            "expected one completed printer job, got {}",
            sheets.len()
        ));
    };
    if [sheet.sheets, sheet.margins, sheet.palette, sheet.exposure] != metadata {
        return Err("printer paper metadata mismatch".into());
    }
    let height = shades.len() / WIDTH;
    if sheet.width as usize != WIDTH
        || sheet.height as usize != height
        || sheet.shades.len() != shades.len()
    {
        return Err(format!(
            "printer paper dimensions: expected {WIDTH}x{height}, got {}x{} with {} shades",
            sheet.width,
            sheet.height,
            sheet.shades.len()
        ));
    }
    for (index, (&want, &got)) in shades.iter().zip(&sheet.shades).enumerate() {
        if got != want {
            return Err(format!(
                "printer paper pixel {index}: expected {want}, got {got}"
            ));
        }
    }
    Ok(())
}

impl Case {
    /// Parses `spec` and applies the per-case machine setup.
    pub(crate) fn open(m: &mut Rlgbd, spec: &str) -> Result<Self, String> {
        let mut protocol = String::new();
        let mut frames = None;
        let mut cycle_key = None;
        let mut marker = None;
        let mut done_pc = None;
        let mut addr = None;
        let mut expect = None;
        let mut capture = None;
        let mut pass_text = None;
        let mut fails = Vec::new();
        let mut refs: Vec<PathBuf> = Vec::new();
        let mut skip = Vec::new();
        let mut region = None;
        let mut input = String::new();
        let mut expect_hex = None;
        let mut lazy = false;
        let mut audible = false;
        let mut gains = None;
        let mut signs = None;
        let mut periods = None;
        let mut audio_samples = None;
        let mut clock_hz = None;
        let mut printer = false;
        let mut ir = None;
        for line in spec.lines() {
            let line = line.trim();
            if line.is_empty() {
                continue;
            }
            let (k, v) = line
                .split_once('=')
                .ok_or_else(|| format!("bad spec line {line:?}"))?;
            let v = v.trim();
            match k.trim() {
                "protocol" => protocol = v.to_string(),
                "frames" => frames = Some(num(v)?),
                "cycles" => cycle_key = Some(num(v)?),
                "marker" => marker = Some(num(v)? as u8),
                "done_pc" => done_pc = Some(u16::try_from(num(v)?).map_err(|_| "invalid done_pc")?),
                "addr" => addr = Some(num(v)? as u16),
                "expect" => expect = Some(num(v)? as u8),
                "capture" => capture = Some(v.to_string()),
                "pass_text" => pass_text = Some(v.to_string()),
                "fail_text" => fails.push(v.to_string()),
                "ref" => refs.push(PathBuf::from(v)),
                "skip" => {
                    let (a, b) = v
                        .split_once('-')
                        .ok_or_else(|| format!("bad skip range {v:?}"))?;
                    skip.push(num(a)? as usize..num(b)? as usize);
                }
                "region" => region = Some(v.to_string()),
                "input" => input = v.to_string(),
                "expect_hex" => expect_hex = Some(v.to_string()),
                "audible" => audible = v == "true",
                "gains" => gains = Some(parse_stereo_gains(v)?),
                "edge_signs" => signs = Some(parse_edge_signs(v)?),
                "audio_samples" => {
                    audio_samples = Some(v.split(',').map(num).collect::<Result<Vec<_>, _>>()?);
                }
                "periods" => {
                    let values = v.split(',').map(num).collect::<Result<Vec<_>, _>>()?;
                    if values.iter().any(|p| !(100..=1_000_000).contains(p)) {
                        return Err("audio periods must be 1 to 10000 samples".into());
                    }
                    periods = Some(values);
                }
                "cart" => lazy = v == "lazy_sram_cs",
                "mode" => {}
                "clock_hz" => {
                    let hz = num(v)?;
                    if !matches!(hz, 4194304 | 4295454) {
                        return Err(format!("invalid GB clock_hz: {hz}"));
                    }
                    clock_hz = Some(hz as u32);
                }
                "device" if v == "printer" => printer = true,
                "device" if v == "ir-rp" => ir = Some(IrPort::Handheld),
                "device" if v == "ir-cart" => ir = Some(IrPort::Cartridge),
                "device" => return Err(format!("unknown case device {v:?}")),
                other => return Err(format!("unknown spec key {other:?}")),
            }
        }
        let first_ref = |refs: &[PathBuf]| {
            refs.first()
                .cloned()
                .ok_or_else(|| format!("protocol {protocol} needs a ref"))
        };
        if done_pc.is_some() && protocol != "sram" {
            return Err("done_pc requires sram protocol".into());
        }
        let kind = match protocol.as_str() {
            "run" => Kind::Run,
            "mem" | "printer" => {
                let paper = if protocol == "printer" {
                    if !printer || refs.len() != 1 {
                        return Err("printer needs device=printer and exactly one ref".into());
                    }
                    Some(first_ref(&refs)?)
                } else {
                    None
                };
                Kind::Mem {
                    addr: addr.ok_or("mem needs addr")?,
                    expect: expect.ok_or("mem needs expect")?,
                    paper,
                }
            }
            "mooneye" => Kind::Mooneye {
                marker: marker.unwrap_or(0x40),
            },
            "mooneye_ed" => Kind::Mooneye {
                marker: marker.unwrap_or(0xED),
            },
            "serial" => Kind::Serial {
                pass: pass_text.unwrap_or_else(|| "Passed".to_string()),
                fails: if fails.is_empty() {
                    vec!["Failed".to_string(), "Error".to_string()]
                } else {
                    fails
                },
                sc_edge: capture.as_deref() != Some("sb_change"),
            },
            "serial_text" => Kind::Serial {
                pass: pass_text.ok_or("serial_text needs pass_text")?,
                fails,
                sc_edge: capture.as_deref() == Some("sc_edge"),
            },
            "blargg_mem" => Kind::BlarggMem,
            "png" | "png_fixed" | "png_layout" => Kind::Csp {
                path: first_ref(&refs)?,
                fixed: protocol == "png_fixed",
                recolor: protocol == "png_layout",
            },
            "png_shootout" => {
                first_ref(&refs)?;
                Kind::Shootout { refs }
            }
            "sram" => Kind::Sram {
                path: first_ref(&refs)?,
                skip,
                done_pc,
            },
            "region_dump" => {
                let (base, name) = match region.as_deref() {
                    Some("oam") => (0xFE00, "Oam"),
                    Some("vram") => (0x8000, "Vram"),
                    other => return Err(format!("bad region {other:?}")),
                };
                Kind::Region {
                    path: first_ref(&refs)?,
                    base,
                    name,
                }
            }
            "gambatte_hex" => Kind::Hex {
                expected: expect_hex.ok_or("gambatte_hex needs expect_hex")?,
            },
            "gambatte_png" => Kind::GambattePng {
                path: first_ref(&refs)?,
            },
            "gambatte_audio" => Kind::Audio { audible },
            "audio_edges" => Kind::AudioEdges {
                signs: signs.ok_or("audio_edges needs edge_signs")?,
            },
            "audio_stereo" => Kind::Stereo {
                gains: gains.ok_or("audio_stereo needs gains")?,
            },
            "audio_period" => {
                let periods = periods.ok_or("audio_period needs periods in centisamples")?;
                if let Some(samples) = audio_samples.as_ref()
                    && (samples.len() != periods.len() || samples.contains(&0))
                {
                    return Err("audio_samples needs one positive count per period".into());
                }
                Kind::AudioPeriod {
                    periods,
                    audio_samples,
                }
            }
            "audio_envelope" | "audio_envelope_cgb" => Kind::Envelope {
                trials: if protocol == "audio_envelope" { 20 } else { 40 },
                clock_hz: clock_hz.ok_or("audio_envelope needs clock_hz")?,
            },
            other => return Err(format!("unknown protocol {other:?}")),
        };
        match kind {
            Kind::Run => {}
            Kind::Csp { .. } => m.gb.set_cgb_color_conversion(ColorCorrection::Linear),
            _ => m.gb.set_cgb_color_conversion(ColorCorrection::Lcd),
        }
        if matches!(
            kind,
            Kind::Audio { .. }
                | Kind::Stereo { .. }
                | Kind::AudioEdges { .. }
                | Kind::AudioPeriod { .. }
                | Kind::Envelope { .. }
        ) {
            m.gb.ext_set_audio(true);
        }
        if matches!(kind, Kind::Envelope { .. }) {
            m.gb.set_channel_tap(true);
        }
        if lazy && m.flags & crate::NEW_LAZY_SRAM_CS == 0 {
            m.gb.set_cart_sram_cs_lazy(true);
        }
        if matches!(kind, Kind::Sram { .. }) && m.flags & crate::NEW_BOOT_RESIDUE == 0 {
            m.gb.skip_bios_with_boot_residue();
        }
        let uses_input = matches!(
            kind,
            Kind::Run
                | Kind::Csp { .. }
                | Kind::Shootout { .. }
                | Kind::Sram { .. }
                | Kind::Region { .. }
        );
        let frames_given = frames.is_some();
        let frames = frames.unwrap_or(DEFAULT_FRAMES);
        let input = if uses_input {
            parse_input(&input)?
        } else {
            Vec::new()
        };
        let ir = if let Some(port) = ir {
            if !matches!(kind, Kind::Mooneye { .. }) {
                return Err("scripted infrared requires a mooneye case".into());
            }
            let peer =
                m.gb.attach_scripted_ir(port)
                    .ok_or_else(|| "case infrared port is not available".to_string())?;
            peer.set_emitter(true);
            Some(peer)
        } else {
            None
        };
        if printer {
            m.gb.attach_printer();
        }
        Ok(Self {
            prev_sb: m.gb.read_memory(0xFF01),
            frames_at_open: m.frames,
            kind,
            frames,
            frames_given,
            cycle_key,
            input,
            input_next: 0,
            ir,
            cycles: 0,
            last_now: None,
            verdict: None,
            regs: None,
            frame_cycles: 0,
            frame_index: 0,
            budget: 0,
            total_budget: 0,
            last_norm: None,
            last_audio: Vec::new(),
            out: Vec::new(),
            prev_start: false,
            saw_running: false,
            worst: None,
            refs: Vec::new(),
            began: false,
            awaiting_regs: false,
        })
    }

    /// The detail of the verdict.
    pub(crate) fn detail(&self) -> &str {
        self.verdict.as_ref().map_or("", |v| v.1.as_str())
    }

    fn done(&mut self, v: Verdict, detail: impl Into<String>) -> Verdict {
        self.verdict = Some((v, detail.into()));
        v
    }

    fn pass(&mut self) -> Verdict {
        self.done(Verdict::Pass, "ok")
    }

    fn fail(&mut self, detail: impl Into<String>) -> Verdict {
        self.done(Verdict::Fail, detail)
    }

    fn poll_input(&mut self, m: &mut Rlgbd) {
        while let Some(event) = self.input.get(self.input_next).copied() {
            let due = u64::from(event.frame) * CYCLES_PER_FRAME;
            if self.cycles < due {
                break;
            }
            if let Some(ly) = event.ly
                && m.gb.read_memory(LY) != ly
                && self.cycles < due + 2 * CYCLES_PER_FRAME
            {
                break;
            }
            m.set_buttons(event.buttons);
            self.input_next += 1;
        }
    }

    fn poll_input_frame(&mut self, m: &mut Rlgbd, frame_index: u64) {
        while let Some(event) = self.input.get(self.input_next).copied() {
            if u64::from(event.frame) > frame_index {
                break;
            }
            m.set_buttons(event.buttons);
            self.input_next += 1;
        }
    }

    fn frame_ready(m: &Rlgbd) -> bool {
        m.gb.get_ppu_debug_info().0.frame_ready()
    }

    fn take(&mut self, m: &mut Rlgbd) {
        m.take_frame();
        if matches!(self.kind, Kind::Audio { .. }) {
            self.last_audio = m.gb.ext_take_samples();
            self.last_norm = Some(Vec::new());
            return;
        }
        self.last_norm = Some(if m.gb.frame_renders_color() {
            imaging::normalize_color(&m.frame)
        } else {
            imaging::normalize_mono(&m.gb.presented_shade_frame()[..])
        });
    }

    fn read_ram(m: &Rlgbd, off: usize) -> u8 {
        m.gb.cartridge()
            .map_or(0xFF, |c| c.save_ram().get(off).copied().unwrap_or(0xFF))
    }

    fn csp_verdict(&mut self, path: &std::path::Path, recolor: bool) -> Verdict {
        let Some(actual) = self.last_norm.take() else {
            return self.fail("no frame produced");
        };
        let expected = match imaging::read_png_rgb(path) {
            Ok(e) => e,
            Err(e) => return self.fail(format!("reference PNG {}: {e}", path.display())),
        };
        let mismatch = if recolor {
            imaging::frame_buffer_mismatch_recolor(&actual, &expected)
        } else {
            imaging::frame_buffer_mismatch(&actual, &expected)
        };
        match mismatch {
            None => self.pass(),
            Some(mm) => {
                let kind = if recolor {
                    "layout (recolor-invariant)"
                } else {
                    "PNG"
                };
                self.fail(format!(
                    "screen did not match {kind} {}: {}",
                    path.display(),
                    mm.describe()
                ))
            }
        }
    }

    fn dump_verdict(&mut self, m: &Rlgbd) -> Verdict {
        let result = match &self.kind {
            Kind::Sram { path, skip, .. } => std::fs::read(path)
                .map_err(|e| format!("failed to read SRAM dump {}: {e}", path.display()))
                .and_then(|expected| {
                    let cart = m
                        .gb
                        .cartridge()
                        .ok_or_else(|| "no cartridge present when reading SRAM dump".to_string())?;
                    compare_dump(
                        &format!("SRAM dump {}", path.display()),
                        &expected,
                        cart.save_ram(),
                        skip,
                    )
                }),
            Kind::Region { path, base, name } => std::fs::read(path)
                .map_err(|e| format!("failed to read region dump {}: {e}", path.display()))
                .and_then(|expected| {
                    let actual: Vec<u8> = (0..expected.len())
                        .map(|offset| m.gb.read_memory(base.wrapping_add(offset as u16)))
                        .collect();
                    compare_dump(
                        &format!("region dump {} ({name} @ {base:#06X})", path.display()),
                        &expected,
                        &actual,
                        &[],
                    )
                }),
            _ => Err("not a dump case".to_string()),
        };
        match result {
            Ok(()) => self.pass(),
            Err(e) => self.fail(e),
        }
    }

    /// Polls at an instruction boundary; `pc` is the address of the next instruction.
    pub(crate) fn poll(&mut self, m: &mut Rlgbd, pc: u16) -> Verdict {
        if let Some((v, _)) = &self.verdict {
            return *v;
        }
        let now = m.gb.ext_now();
        let regs_poll = std::mem::take(&mut self.awaiting_regs);
        let post = if regs_poll {
            None
        } else {
            self.last_now.map(|last| match now.saturating_sub(last) {
                0 => STOPPED_CYCLES,
                dots => dots as u32,
            })
        };
        self.last_now = Some(now);
        if let Some(c) = post {
            self.cycles += u64::from(c);
        }
        match &self.kind {
            Kind::Run => self.poll_run(m),
            Kind::Mem { addr, expect, .. } => {
                let (addr, expect) = (*addr, *expect);
                self.poll_mem(m, addr, expect)
            }
            Kind::Mooneye { marker } => {
                let marker = *marker;
                self.poll_mooneye(m, pc, marker)
            }
            Kind::Serial { .. } => self.poll_serial(m),
            Kind::BlarggMem => self.poll_blargg(m),
            Kind::Csp { .. } => self.poll_csp(m, pc, post),
            Kind::Shootout { .. } => self.poll_shootout(m, post),
            Kind::Stereo { .. } => self.poll_stereo(m, pc),
            Kind::AudioEdges { .. } => self.poll_audio_edges(m, pc),
            Kind::AudioPeriod { .. } => self.poll_audio_period(m, pc),
            Kind::Envelope { trials, clock_hz } => self.poll_envelope(m, pc, *trials, *clock_hz),
            Kind::Sram {
                done_pc: Some(done),
                ..
            } => {
                if pc == *done {
                    self.dump_verdict(m)
                } else if self.cycles >= self.frames.saturating_mul(CYCLES_PER_FRAME) {
                    self.fail(format!(
                        "unfinished SRAM capture: PC {done:#06X} not reached in {} frames",
                        self.frames
                    ))
                } else {
                    self.poll_input(m);
                    Verdict::Continue
                }
            }
            Kind::Sram { .. } | Kind::Region { .. } => {
                let budget = self.frames.max(DUMP_MIN_FRAMES) * CYCLES_PER_FRAME;
                if self.cycles >= budget {
                    self.dump_verdict(m)
                } else {
                    self.poll_input(m);
                    Verdict::Continue
                }
            }
            Kind::Hex { .. } | Kind::GambattePng { .. } | Kind::Audio { .. } => {
                self.poll_gambatte(m, post)
            }
        }
    }

    fn poll_envelope(&mut self, m: &mut Rlgbd, pc: u16, trials: usize, clock_hz: u32) -> Verdict {
        if self.cycles >= self.frames * CYCLES_PER_FRAME {
            return self.fail(format!(
                "envelope checkpoint {} timed out",
                self.frame_index
            ));
        }
        if m.gb.read_memory(pc) != 0x40 {
            return Verdict::Continue;
        }
        m.gb.ext_take_samples();
        let records = m.gb.drain_channel_tap();
        let marker = self.frame_index as usize;
        self.frame_index += 1;
        if marker.is_multiple_of(2) {
            return Verdict::Continue;
        }
        let trial = marker / 2;
        let arm = trial % 20;
        if arm >= 16 {
            let want = [0, 15, 7, 3][arm - 16];
            let Some(samples) = records.get(120..640) else {
                return self.fail(format!(
                    "wave volume {arm} capture too short: {} samples",
                    records.len()
                ));
            };
            let (min, max) = samples
                .iter()
                .map(|record| record.levels[2])
                .fold((f32::INFINITY, f32::NEG_INFINITY), |(low, high), sample| {
                    (low.min(sample), high.max(sample))
                });
            let actual = (max - min) * 7.5;
            if !actual.is_finite() || (actual - want as f32).abs() >= 0.5 {
                return self.fail(format!(
                    "wave volume {} captured span {actual:.2}, expected {want}",
                    arm - 16
                ));
            }
            return if trial + 1 == trials {
                self.pass()
            } else {
                Verdict::Continue
            };
        }
        let pace = arm % 8;
        let up = arm / 8 == 1;
        let want: &[u8] = match (pace == 0, up) {
            (true, false) => &[2],
            (true, true) => &[13],
            (false, false) => &[2, 1],
            (false, true) => &[13, 14, 15],
        };
        let per_step = 44100.0 * 65536.0 / f64::from(clock_hz);
        let edge_slop = 2.0 + 44100.0 * (8192.0 + 16.0 * 256.0) / f64::from(clock_hz);
        if records.len() < ((3 * pace + 3) as f64 * per_step) as usize {
            return self.fail(format!(
                "envelope trial {trial} capture too short: {} samples",
                records.len()
            ));
        }
        for channel in [0, 1, 3] {
            let mut runs: Vec<(u8, usize, usize)> = Vec::new();
            for (i, sample) in records.iter().enumerate().skip(120) {
                let code = ((1.0 - sample.levels[channel]) * 7.5).round();
                if !(0.0..=15.0).contains(&code) {
                    return self.fail(format!(
                        "envelope trial {trial} CH{} invalid DAC level",
                        channel + 1
                    ));
                }
                if code == 0.0 {
                    continue;
                }
                let code = code as u8;
                if let Some(run) = runs.last_mut().filter(|run| run.0 == code) {
                    run.2 = i;
                } else {
                    runs.push((code, i, i));
                }
            }
            if !runs.iter().map(|run| run.0).eq(want.iter().copied()) {
                return self.fail(format!(
                    "envelope trial {trial} CH{} observed {runs:?}, expected {want:?}",
                    channel + 1
                ));
            }
            if pace == 0 {
                continue;
            }
            let expect = pace as f64 * per_step;
            let first = runs[1].1 as f64;
            let next = if up { runs[2].1 } else { runs[1].2 } as f64;
            if (first - expect).abs() > edge_slop || ((next - first) - expect).abs() > edge_slop {
                return self.fail(format!("envelope trial {trial} CH{} transitions {first:.0}/{next:.0}, expected steps of {expect:.0} samples", channel + 1));
            }
        }
        Verdict::Continue
    }

    fn poll_audio_period(&mut self, m: &mut Rlgbd, pc: u16) -> Verdict {
        let Kind::AudioPeriod {
            periods,
            audio_samples,
        } = &self.kind
        else {
            return Verdict::Fail;
        };
        if self.cycles >= self.frames * CYCLES_PER_FRAME {
            return self.fail(format!(
                "audio period checkpoint {} timed out",
                self.frame_index
            ));
        }
        if m.gb.read_memory(pc) != 0x40 {
            return Verdict::Continue;
        }
        let samples = m.gb.ext_take_samples();
        let marker = self.frame_index as usize;
        self.frame_index += 1;
        if marker.is_multiple_of(2) {
            return Verdict::Continue;
        }
        let periods_seen = marker / 2;
        let expected = periods[periods_seen];
        let wave = samples
            .windows(5)
            .skip(128)
            .map(|w| w.iter().map(|&(l, _)| f64::from(l)).sum::<f64>() / 5.0)
            .collect::<Vec<_>>();
        let center = wave.iter().sum::<f64>() / wave.len() as f64;
        let energy = wave.iter().map(|s| (s - center).powi(2)).sum::<f64>();
        if wave.len() < 1024 || !energy.is_finite() || energy < 0.001 {
            return self.fail(format!(
                "audio period phase {periods_seen} has no sustained left-channel signal"
            ));
        }
        let wanted = expected.div_ceil(100) as usize;
        let lo = (wanted / 2).max(2);
        let hi = (wanted + wanted / 2).min(wave.len() / 4).max(lo);
        if hi >= wave.len() {
            return self.fail(format!(
                "audio period phase {periods_seen} exceeds the capture window"
            ));
        }
        let mismatch = |lag| {
            wave.iter()
                .zip(&wave[lag..])
                .take(wave.len() - hi)
                .map(|(a, b)| (a - b).powi(2))
                .sum::<f64>()
                / energy
        };
        let (lag, loss) = (lo..=hi)
            .map(|lag| (lag, mismatch(lag)))
            .min_by(|a, b| a.1.total_cmp(&b.1))
            .unwrap_or((0, f64::INFINITY));
        if loss >= 0.2 || (100 * lag as u64).abs_diff(expected) > 50 {
            return self.fail(format!("audio period phase {periods_seen}: {lag} samples, mismatch {loss:.4}, expected {expected} centisamples"));
        }
        if let Some(expected_samples) = audio_samples.as_ref().map(|counts| counts[periods_seen])
            && (samples.len() as u64).abs_diff(expected_samples) > 1
        {
            return self.fail(format!(
                "audio VBlank span phase {periods_seen}: {} samples, expected {expected_samples} after period passed",
                samples.len()
            ));
        }
        if periods_seen + 1 == periods.len() {
            return self.pass();
        }
        Verdict::Continue
    }

    fn poll_stereo(&mut self, m: &mut Rlgbd, pc: u16) -> Verdict {
        let Kind::Stereo { gains } = &self.kind else {
            return Verdict::Fail;
        };
        if self.cycles >= self.frames * CYCLES_PER_FRAME {
            return self.fail(format!("stereo checkpoint {} timed out", self.frame_index));
        }
        if m.gb.read_memory(pc) != 0x40 {
            return Verdict::Continue;
        }
        let samples = m.gb.ext_take_samples();
        let marker = self.frame_index as usize;
        self.frame_index += 1;
        if marker.is_multiple_of(2) {
            return Verdict::Continue;
        }
        let (low, high) = samples.iter().fold(
            ([f32::INFINITY; 2], [f32::NEG_INFINITY; 2]),
            |(lo, hi), &(l, r)| ([lo[0].min(l), lo[1].min(r)], [hi[0].max(l), hi[1].max(r)]),
        );
        let (l, r) = (high[0] - low[0], high[1] - low[1]);
        let [gl, gr] = gains[marker / 2];
        let gain_matches = match (gl, gr) {
            (0, _) => l <= 0.03 * r,
            (_, 0) => r <= 0.03 * l,
            _ => {
                let (a, b) = (l * f32::from(gr), r * f32::from(gl));
                (a - b).abs() <= 0.04 * a.max(b)
            }
        };
        if samples.len() < 64
            || !l.is_finite()
            || !r.is_finite()
            || l.max(r) < 0.001
            || !gain_matches
        {
            return self.fail(format!(
                "stereo phase {} peaks {l:.6}:{r:.6} want {gl}:{gr}",
                marker / 2
            ));
        }
        if marker / 2 + 1 == gains.len() {
            return self.pass();
        }
        Verdict::Continue
    }

    fn poll_audio_edges(&mut self, m: &mut Rlgbd, pc: u16) -> Verdict {
        let Kind::AudioEdges { signs } = &self.kind else {
            return Verdict::Fail;
        };
        if self.cycles >= self.frames * CYCLES_PER_FRAME {
            return self.fail(format!(
                "audio edge checkpoint {} timed out",
                self.frame_index
            ));
        }
        if m.gb.read_memory(pc) != 0x40 {
            return Verdict::Continue;
        }
        let samples = m.gb.ext_take_samples();
        let marker = self.frame_index as usize;
        self.frame_index += 1;
        if marker.is_multiple_of(2) {
            return Verdict::Continue;
        }
        let Some(window) = samples.get(..24) else {
            return self.fail(format!(
                "audio edge {} received only {} samples",
                marker / 2,
                samples.len()
            ));
        };
        let [l, r] = signs[marker / 2];
        for (side, left, sign) in [("left", true, l), ("right", false, r)] {
            let (sum, peak) = window
                .iter()
                .fold((0.0_f32, 0.0_f32), |(sum, peak), &(l, r)| {
                    let sample = if left { l } else { r };
                    (sum + sample, peak.max(sample.abs()))
                });
            let mean = sum / 24.0;
            let matches = if sign == 0 {
                peak < 0.005
            } else {
                mean * f32::from(sign) > 0.005
            };
            if !matches || !mean.is_finite() {
                return self.fail(format!(
                    "audio edge {} {side} mean {mean:.6}, peak {peak:.6}, expected sign {sign}",
                    marker / 2
                ));
            }
        }
        if marker / 2 + 1 == signs.len() {
            return self.pass();
        }
        Verdict::Continue
    }

    fn capture_serial(&mut self, m: &Rlgbd, sc_edge: bool) -> Option<u8> {
        if sc_edge {
            let sc = m.gb.read_memory(0xFF02);
            let start = (sc & 0x80) != 0 && (sc & 0x01) != 0;
            let edge = start && !self.prev_start;
            self.prev_start = start;
            edge.then(|| m.gb.read_memory(0xFF01))
        } else {
            let sb = m.gb.read_memory(0xFF01);
            let changed = sb != self.prev_sb;
            self.prev_sb = sb;
            changed.then_some(sb)
        }
    }

    fn poll_run(&mut self, m: &mut Rlgbd) -> Verdict {
        self.poll_input(m);
        m.frame_poll();
        if let Some(b) = self.capture_serial(m, true) {
            self.out.push(b);
        }
        let taken = u64::from(m.frames.wrapping_sub(self.frames_at_open));
        let by_cycles = self.cycle_key.filter(|_| !self.frames_given);
        let finished = match by_cycles {
            Some(c) => self.cycles >= c,
            None => taken >= self.frames,
        };
        let cap = self.frames.max(1) * u64::from(MAX_CYCLES_UNTIL_LCD_FRAME);
        if finished || self.cycles >= cap {
            let detail = format!("frame {:016x} serial {}", m.frame_hash(), escape(&self.out));
            return self.done(Verdict::Pass, detail);
        }
        Verdict::Continue
    }

    fn poll_mem(&mut self, m: &mut Rlgbd, addr: u16, expected: u8) -> Verdict {
        if self.cycles < self.frames * CYCLES_PER_FRAME {
            return Verdict::Continue;
        }
        m.gb.sync_lazy_peripherals();
        let got = m.gb.read_memory(addr);
        if got == expected {
            if let Kind::Mem {
                paper: Some(path), ..
            } = &self.kind
                && let Err(e) = compare_printer_paper(m, path)
            {
                return self.fail(e);
            }
            self.pass()
        } else if addr == 0xFF82 {
            let actual = m.gb.read_memory(0xFF80);
            let want = m.gb.read_memory(0xFF81);
            self.fail(format!(
                "FF82={got:02X} (want {expected:02X}); FF80(actual)={actual:02X} FF81(expected)={want:02X}"
            ))
        } else {
            self.fail(format!("[{addr:04X}]={got:02X} want {expected:02X}"))
        }
    }

    fn poll_mooneye(&mut self, m: &mut Rlgbd, pc: u16, marker: u8) -> Verdict {
        let cap = self.cycle_key.unwrap_or(MOONEYE_CAP);
        if self.cycles >= cap {
            return self.fail("no done-marker (timeout)");
        }
        if m.gb.read_memory(pc) != marker {
            return Verdict::Continue;
        }
        let Some(r) = self.regs else {
            self.awaiting_regs = true;
            return Verdict::NeedRegs;
        };
        if (r.b, r.c, r.d, r.e, r.h, r.l) == (3, 5, 8, 13, 21, 34) {
            if self.ir.as_ref().is_some_and(|peer| !peer.emitter()) {
                return self.fail("case infrared peer did not see the emitter");
            }
            self.pass()
        } else {
            self.fail(format!(
                "regs B={:02X} C={:02X} D={:02X} E={:02X} H={:02X} L={:02X} (want 03 05 08 0D 15 22)",
                r.b, r.c, r.d, r.e, r.h, r.l
            ))
        }
    }

    fn poll_serial(&mut self, m: &mut Rlgbd) -> Verdict {
        let Kind::Serial {
            pass,
            fails,
            sc_edge,
        } = &self.kind
        else {
            return Verdict::Fail;
        };
        let (pass, fails, sc_edge) = (pass.clone(), fails.clone(), *sc_edge);
        let budget = self.frames * CYCLES_PER_FRAME;
        if self.cycles >= budget {
            let s = String::from_utf8_lossy(&self.out).into_owned();
            return if s.contains(&pass) {
                self.pass()
            } else if s.is_empty() {
                self.fail("no serial output (timeout)")
            } else {
                self.fail(format!("no {pass:?}; tail: {}", verdict_tail(&s)))
            };
        }
        let min_len = fails
            .iter()
            .map(String::len)
            .chain(std::iter::once(pass.len()))
            .min()
            .unwrap_or(1);
        if let Some(byte) = self.capture_serial(m, sc_edge) {
            self.out.push(byte);
            if self.out.len() >= min_len {
                let s = String::from_utf8_lossy(&self.out).into_owned();
                if s.contains(&pass) {
                    return self.pass();
                }
                if fails.iter().any(|f| s.contains(f.as_str())) {
                    return self.fail(format!("serial verdict: {}", verdict_tail(&s)));
                }
            }
        }
        Verdict::Continue
    }

    fn poll_blargg(&mut self, m: &mut Rlgbd) -> Verdict {
        let sig = [
            Self::read_ram(m, 1),
            Self::read_ram(m, 2),
            Self::read_ram(m, 3),
        ];
        let status = Self::read_ram(m, 0);
        if sig == [0xDE, 0xB0, 0x61] && status == 0x80 {
            self.saw_running = true;
        }
        if self.saw_running && sig == [0xDE, 0xB0, 0x61] && status != 0x80 {
            let mut txt = Vec::new();
            for off in 4usize..0x200 {
                let b = Self::read_ram(m, off);
                if b == 0 {
                    break;
                }
                txt.push(b);
            }
            let s = String::from_utf8_lossy(&txt).replace('\n', " ");
            if status == 0x00 {
                return self.pass();
            }
            return self.fail(format!("code={status:02X}: {}", s.trim()));
        }
        if self.cycles >= self.frames * CYCLES_PER_FRAME {
            return self.fail("no result signature (timeout)");
        }
        Verdict::Continue
    }

    fn poll_csp(&mut self, m: &mut Rlgbd, pc: u16, post: Option<u32>) -> Verdict {
        let Kind::Csp {
            path,
            fixed,
            recolor,
        } = &self.kind
        else {
            return Verdict::Fail;
        };
        let (path, fixed, recolor) = (path.clone(), *fixed, *recolor);
        if fixed {
            if self.cycles >= self.frames * CYCLES_PER_FRAME {
                self.take(m);
                return self.csp_verdict(&path, recolor);
            }
            self.poll_input(m);
            return Verdict::Continue;
        }
        if self.frames == 0 {
            return self.fail("no frame produced");
        }
        if let Some(c) = post {
            self.frame_cycles = self.frame_cycles.wrapping_add(c);
            if Self::frame_ready(m) {
                self.take(m);
                self.frame_index += 1;
                self.frame_cycles = 0;
                if self.frame_index >= self.frames {
                    return self.csp_verdict(&path, recolor);
                }
            } else if self.frame_cycles >= MAX_CYCLES_UNTIL_LCD_FRAME {
                return self.fail(format!("frame {} timeout", self.frame_index));
            }
        }
        self.poll_input(m);
        if m.gb.read_memory(pc) == 0x40 {
            self.take(m);
            return self.csp_verdict(&path, recolor);
        }
        Verdict::Continue
    }

    fn shootout_end(&mut self, refs0: &std::path::Path) -> Verdict {
        match self.worst.take() {
            None => self.fail("no LCD frame within the case budget"),
            Some(mm) => self.fail(format!(
                "screen did not match shootout PNG {}: {}",
                refs0.display(),
                mm.describe()
            )),
        }
    }

    fn poll_shootout(&mut self, m: &mut Rlgbd, post: Option<u32>) -> Verdict {
        let Kind::Shootout { refs } = &self.kind else {
            return Verdict::Fail;
        };
        let paths = refs.clone();
        if !self.began {
            self.began = true;
            for r in &paths {
                match imaging::read_png_rgb(r) {
                    Ok(p) => self.refs.push(p),
                    Err(e) => return self.fail(format!("reference PNG {}: {e}", r.display())),
                }
            }
            self.total_budget = self.frames.max(1) as i64;
            self.budget = self.total_budget;
            self.poll_input_frame(m, 0);
            return Verdict::Continue;
        }
        let Some(c) = post else {
            return Verdict::Continue;
        };
        self.frame_cycles = self.frame_cycles.saturating_add(c);
        let mut advanced = false;
        if Self::frame_ready(m) {
            self.take(m);
            self.budget -= 1;
            advanced = true;
            let actual = self.last_norm.take().unwrap_or_default();
            let mut matched = false;
            for expected in &self.refs {
                match imaging::shootout_mismatch(&actual, expected) {
                    None => {
                        matched = true;
                        break;
                    }
                    Some(mm) => self.worst = Some(mm),
                }
            }
            if matched {
                return self.pass();
            }
        } else if self.frame_cycles >= MAX_CYCLES_UNTIL_LCD_FRAME {
            self.budget -= i64::from(MAX_CYCLES_UNTIL_LCD_FRAME / CYCLES_PER_FRAME as u32);
            advanced = true;
        }
        if advanced {
            self.frame_cycles = 0;
            if self.budget <= 0 {
                return self.shootout_end(&paths[0]);
            }
            let index = (self.total_budget - self.budget) as u64;
            self.poll_input_frame(m, index);
        }
        Verdict::Continue
    }

    fn poll_gambatte(&mut self, m: &mut Rlgbd, post: Option<u32>) -> Verdict {
        if self.frames == 0 {
            return self.fail("frame count must be greater than zero");
        }
        let Some(c) = post else {
            return Verdict::Continue;
        };
        self.frame_cycles = self.frame_cycles.saturating_add(c);
        if Self::frame_ready(m) {
            self.take(m);
            self.frame_index += 1;
            self.frame_cycles = 0;
            if self.frame_index >= self.frames {
                return self.gambatte_verdict();
            }
        } else if self.frame_cycles >= MAX_CYCLES_UNTIL_LCD_FRAME {
            return self.fail(format!(
                "timed out waiting for LCD frame while running frame {}",
                self.frame_index
            ));
        }
        Verdict::Continue
    }

    fn gambatte_verdict(&mut self) -> Verdict {
        let Some(frame) = self.last_norm.take() else {
            return self.fail("no frame was produced");
        };
        match &self.kind {
            Kind::Hex { expected } => {
                let expected = expected.clone();
                match imaging::hex_output_mismatch(&frame, &expected) {
                    None => self.pass(),
                    Some(mm) => {
                        self.fail(format!("screen did not match hex output {expected}: {mm}"))
                    }
                }
            }
            Kind::GambattePng { path } => {
                let path = path.clone();
                match imaging::read_png_rgb(&path) {
                    Err(e) => self.fail(e),
                    Ok(expected) => match imaging::frame_buffer_mismatch(&frame, &expected) {
                        None => self.pass(),
                        Some(mm) => self.fail(format!(
                            "screen did not match PNG {}: {}",
                            path.display(),
                            mm.describe()
                        )),
                    },
                }
            }
            Kind::Audio { audible } => {
                let audible = *audible;
                let same = self
                    .last_audio
                    .first()
                    .is_none_or(|first| self.last_audio.iter().all(|s| s == first));
                if same != audible {
                    self.pass()
                } else if audible {
                    self.fail("audio output was expected but final samples were identical")
                } else {
                    self.fail("silence was expected but final samples changed")
                }
            }
            _ => self.fail("not a gambatte case"),
        }
    }
}
