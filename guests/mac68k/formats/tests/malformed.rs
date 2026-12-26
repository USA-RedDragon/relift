use relift_mac68k_formats::synth::{self, Res};
use relift_mac68k_formats::{Fork, Kind, Volume, apm, container};

#[test]
fn rejects_unrepresentable_volume_offset() {
    assert!(Volume::open(&[], usize::MAX).is_err());
}

#[test]
fn rejects_mfs_allocation_geometry_outside_the_volume() {
    let mut disk = synth::mfs_400k("Test", &[]);
    disk[1044..1048].copy_from_slice(&u32::MAX.to_be_bytes());
    assert!(Volume::open_disk(&disk).is_err());
}

#[test]
fn rejects_hfs_catalog_size_larger_than_the_volume() {
    let mut disk = synth::hfs_800k("Test", &[]);
    disk[1170..1174].copy_from_slice(&(1_048_576u32).to_be_bytes());
    assert!(Volume::open_disk(&disk).is_err());
}

#[test]
fn rejects_partition_extending_past_image() {
    let mut disk = synth::apm_disk(&synth::mfs_400k("Test", &[]));
    disk[1024 + 12..1024 + 16].copy_from_slice(&u32::MAX.to_be_bytes());
    assert!(Volume::open_disk(&disk).is_err());
}

#[test]
fn rejects_overlapping_resource_reference_lists() {
    let mut bytes = synth::resource_fork(&[Res::new(b"ONE ", 1, b"a"), Res::new(b"TWO ", 2, b"b")]);
    let map = u32::from_be_bytes(bytes[4..8].try_into().expect("map offset")) as usize;
    let types = map
        + u16::from_be_bytes(bytes[map + 24..map + 26].try_into().expect("type offset")) as usize;
    let first = [bytes[types + 8], bytes[types + 9]];
    bytes[types + 16..types + 18].copy_from_slice(&first);
    assert!(Fork::parse(&bytes).is_err());
}

#[test]
fn reads_more_than_128_partition_entries_at_descriptor_stride() {
    let (count, stride) = (129u32, 1024u16);
    let mut disk = vec![0; (count as usize + 2) * usize::from(stride)];
    disk[..2].copy_from_slice(b"ER");
    disk[2..4].copy_from_slice(&stride.to_be_bytes());
    disk[4..8].copy_from_slice(&(count + 2).to_be_bytes());
    for block in disk
        .chunks_exact_mut(usize::from(stride))
        .skip(1)
        .take(count as usize)
    {
        block[..2].copy_from_slice(b"PM");
        block[4..8].copy_from_slice(&count.to_be_bytes());
        block[8..12].copy_from_slice(&(count + 1).to_be_bytes());
        block[12..16].copy_from_slice(&1u32.to_be_bytes());
    }
    let map = apm::read(&disk).expect("image-backed partition table");
    assert_eq!(map.partitions.len(), count as usize);
    assert_eq!(map.partitions[128].size, u64::from(stride));
}

#[test]
fn reads_dart_block_data_without_the_interleaved_tags() {
    let disk = synth::mfs_400k("Test", &[]);
    let (data_len, tag_len) = (40 * 512, 40 * 12);
    let mut dart = vec![0; 84];
    dart[..4].copy_from_slice(&[2, 1, 1, 144]);
    for (i, chunk) in disk.chunks_exact(data_len).enumerate() {
        let at = 4 + 2 * i;
        dart[at..at + 2].copy_from_slice(&u16::MAX.to_be_bytes());
        dart.extend_from_slice(chunk);
        dart.resize(dart.len() + tag_len, 255);
    }
    let image = container::open(&dart).expect("a DART image");
    assert_eq!(image.kind, Kind::Dart { size_kib: 400 });
    assert_eq!(image.blocks(), Some(disk.as_slice()));
    dart.pop();
    assert!(container::open(&dart).is_err());
}
