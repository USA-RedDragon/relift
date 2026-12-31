//! Emit only the fixed authored UnitGroupDraw build and independent offer.

#[cfg(feature = "fast-aot-catalog")]
#[path = "../fast_geometry/candidate.rs"]
mod candidate;
#[cfg(feature = "fast-aot-catalog")]
mod fixture;

#[cfg(not(feature = "fast-aot-catalog"))]
fn main() {
    panic!("fast-aot-catalog required");
}

#[cfg(feature = "fast-aot-catalog")]
fn main() -> Result<(), String> {
    print!(
        "{}",
        fixture::generate(std::env::args().nth(1).as_deref() == Some("store"))?
    );
    Ok(())
}
