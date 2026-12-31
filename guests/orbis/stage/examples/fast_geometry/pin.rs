//! C11 initializer for a single authored GeometryPin, never a private input or catalog.

use relift_gpu_amdgpu::lower::fast_aot::Obligation;
use relift_orbis_stage::fast_aot::geometry::GeometryPin;
use std::fmt::Write;

/// Adapter v1 names this ordered list as contract 1. A changed set requires
/// another contract, not a silently weakened projection.
const POINT: &[Obligation] = {
    use Obligation::*;
    &[
        DirectPointDraw,
        MatchingProgramAndControls,
        NoSystemDebugger,
        WaveMembership,
        EntryValues,
        UserPlacement,
        LaneReadiness,
        CounterRetirement,
        FloatSemantics,
        ImmutableReadAuthority,
        DescriptorPolicy,
        LdsOwnershipAndVisibility,
        OneReachedAllocation,
        AllocationVisibility,
        PhysicalSlots,
        LinkedOutputs,
        CapacityAndDisjointBindings,
        FaultFreeCommit,
    ]
};

#[path = "candidate.rs"]
mod candidate;

pub(super) fn initializer(out: &mut String, pin: &GeometryPin) -> Result<(), &'static str> {
    let r = pin.record();
    if r.required != POINT {
        return Err("FAST geometry obligations");
    }
    writeln!(
        out,
        "{{ .adapter = 1, .contract = 1, .groups = {}, .start_valid = {},",
        r.groups, r.start_valid
    )
    .unwrap();
    candidate::payload(out, r)
}
