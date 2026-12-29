use rustyboi_core_lib::cartridge::Cartridge;

pub(crate) fn preserve(
    cart: &mut Cartridge,
    export: impl FnOnce(&Cartridge, &mut [u8]) -> Result<(), String>,
    import: impl FnOnce(&mut Cartridge, &[u8]) -> Result<(), String>,
) -> i32 {
    let dirty = cart.take_save_flash_dirty();
    let size = cart.save_flash_size();
    if size == 0 {
        cart.reset();
        return i32::from(dirty);
    }
    let mut bytes = vec![0; size];
    let snapshot = export(cart, &mut bytes);
    cart.reset();
    if snapshot.is_err() {
        return -1;
    }
    if import(cart, &bytes).is_err() {
        return -2;
    }
    i32::from(dirty)
}
