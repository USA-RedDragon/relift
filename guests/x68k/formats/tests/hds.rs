use relift_x68k_formats::hdd::{HardDisk, RECORD};

fn hds(records: u32) -> Vec<u8> {
    let mut bytes = vec![0; RECORD * records as usize];
    bytes[..8].copy_from_slice(b"X68SCSI1");
    bytes[8..10].copy_from_slice(&512_u16.to_be_bytes());
    bytes[10..14].copy_from_slice(&(records - 1).to_be_bytes());
    bytes[0x2A..0x2E].copy_from_slice(b"SxSI");
    bytes[RECORD..RECORD + 2].copy_from_slice(&[0x60, 0x02]);
    bytes[2 * RECORD..2 * RECORD + 4].copy_from_slice(b"X68K");
    bytes
}

#[test]
fn sxsi_record_count_is_converted_to_device_sectors() {
    let bytes = hds(8);
    let image = HardDisk::parse(&bytes).unwrap();
    assert_eq!((image.sector_size, image.sectors), (512, 16));
}

#[test]
fn unmarked_scsi_count_is_already_in_device_sectors() {
    let mut bytes = hds(8);
    bytes[0x2A..0x2E].fill(0);
    bytes[10..14].copy_from_slice(&15_u32.to_be_bytes());
    let image = HardDisk::parse(&bytes).unwrap();
    assert_eq!((image.sector_size, image.sectors), (512, 16));
}

#[test]
fn hds_boot_record_skips_the_header() {
    let bytes = hds(8);
    let image = HardDisk::parse(&bytes).unwrap();
    assert!(image.boot_record() == Some(&bytes[RECORD..2 * RECORD]));
}

#[test]
fn hds_rejects_capacity_beyond_the_end_of_the_image() {
    let mut bytes = hds(8);
    bytes[10..14].copy_from_slice(&8_u32.to_be_bytes());
    let error = HardDisk::parse(&bytes).unwrap_err();
    assert!(error.to_string().contains("HDS capacity"));
}
