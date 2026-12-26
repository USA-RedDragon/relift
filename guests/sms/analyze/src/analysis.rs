use relift_cpu_z80_analyze::{Config as DriverConfig, analyze_machine as analyze_z80};
use relift_sms_formats::MapperKind;

use crate::{Machine, Report, image::Image};

/// What sits at 0x0000 to 0x7FFF besides the cartridge.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Console {
    /// The Master System, Game Gear or SG-1000: cartridge ROM in slots 0 to
    /// 2 and work RAM at 0xC000.
    Sega,
    /// The ColecoVision: the BIOS at 0x0000, 1 KiB of RAM at 0x6000, the
    /// cartridge at 0x8000 and 0xC000, and the frame interrupt on NMI only.
    Cv,
    /// The MSX1: the C-BIOS or another 32 KiB BIOS in slot 0, the cartridge
    /// in slot 1, RAM in slot 3, the frame interrupt on INT (IM 1).
    Msx1,
}

#[derive(Clone, Copy, Debug)]
pub struct Config {
    pub mapper: MapperKind,
    pub nmi: bool,
    pub budget: u64,
    pub console: Console,
}

impl Config {
    fn driver_config(self, join_reset: bool) -> DriverConfig {
        DriverConfig {
            nmi: self.nmi,
            irq: self.console != Console::Cv,
            budget: Some(self.budget),
            join_reset,
        }
    }

    #[must_use]
    pub fn new(mapper: MapperKind, nmi: bool) -> Config {
        Config {
            mapper,
            nmi,
            budget: 200_000_000,
            console: Console::Sega,
        }
    }

    /// An MSX1 cartridge in slot 1 with `mapper`.
    #[must_use]
    pub fn msx1(mapper: MapperKind) -> Config {
        Config {
            nmi: false,
            console: Console::Msx1,
            ..Config::new(mapper, false)
        }
    }

    /// A ColecoVision cartridge with `mapper` (`None` or `MegaCart`).
    #[must_use]
    pub fn colecovision(mapper: MapperKind) -> Config {
        Config {
            nmi: true,
            console: Console::Cv,
            ..Config::new(mapper, true)
        }
    }
}

#[must_use]
pub fn analyze(rom: &[u8], config: Config) -> Report {
    analyze_with_bios(rom, &[], config)
}

/// [`analyze`] with the BIOS image a ColecoVision maps at 0x0000; the
/// discovery starts at its reset vector.
#[must_use]
pub fn analyze_with_bios(rom: &[u8], bios: &[u8], config: Config) -> Report {
    let img: Box<dyn Machine + '_> = match config.console {
        Console::Cv => Box::new(Image::colecovision(rom, config.mapper, bios)),
        Console::Msx1 => Box::new(Image::msx1(rom, config.mapper, bios)),
        Console::Sega => Box::new(Image::new(rom, config.mapper)),
    };
    analyze_z80(
        img,
        config.driver_config(!matches!(config.console, Console::Sega)),
    )
}

/// Discovery of the code of `machine` from reset, with the interrupt entries
/// of `config` (its `mapper` is not used).
#[must_use]
pub fn analyze_machine<'a>(machine: Box<dyn Machine + 'a>, config: Config) -> Report {
    analyze_z80(machine, config.driver_config(false))
}
