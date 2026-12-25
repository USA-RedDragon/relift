//! The calculator models and families the crate names.

/// The CPU family of a model.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Family {
    /// Z80 models: TI-83 to TI-84 Plus Silver Edition.
    Z80,
    /// eZ80 model: TI-84 Plus CE.
    Ez80,
    /// 68000 models: TI-89, TI-92 Plus, Voyage 200, TI-89 Titanium.
    M68k,
}

impl Family {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Family::Z80 => "z80",
            Family::Ez80 => "ez80",
            Family::M68k => "m68k",
        }
    }
}

/// A calculator model.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Model {
    /// TI-83.
    Ti83,
    /// TI-83 Plus.
    Ti83p,
    /// TI-83 Plus Silver Edition.
    Ti83pse,
    /// TI-84 Plus.
    Ti84p,
    /// TI-84 Plus Silver Edition.
    Ti84pse,
    /// TI-84 Plus CE.
    Ti84pce,
    /// TI-89.
    Ti89,
    /// TI-89 Titanium.
    Ti89t,
    /// TI-92 Plus.
    Ti92p,
    /// Voyage 200.
    V200,
}

impl Model {
    /// Every model.
    pub const ALL: [Model; 10] = [
        Model::Ti83,
        Model::Ti83p,
        Model::Ti83pse,
        Model::Ti84p,
        Model::Ti84pse,
        Model::Ti84pce,
        Model::Ti89,
        Model::Ti89t,
        Model::Ti92p,
        Model::V200,
    ];

    /// The model's short name, as the `--model` override takes it.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Model::Ti83 => "ti83",
            Model::Ti83p => "ti83p",
            Model::Ti83pse => "ti83pse",
            Model::Ti84p => "ti84p",
            Model::Ti84pse => "ti84pse",
            Model::Ti84pce => "ti84pce",
            Model::Ti89 => "ti89",
            Model::Ti89t => "ti89t",
            Model::Ti92p => "ti92p",
            Model::V200 => "v200",
        }
    }

    /// The model with short name `name`.
    #[must_use]
    pub fn from_name(name: &str) -> Option<Model> {
        let n = name.to_ascii_lowercase();
        Model::ALL.into_iter().find(|m| m.name() == n)
    }

    /// The CPU family.
    #[must_use]
    pub fn family(self) -> Family {
        match self {
            Model::Ti83 | Model::Ti83p | Model::Ti83pse | Model::Ti84p | Model::Ti84pse => {
                Family::Z80
            }
            Model::Ti84pce => Family::Ez80,
            Model::Ti89 | Model::Ti89t | Model::Ti92p | Model::V200 => Family::M68k,
        }
    }
}
