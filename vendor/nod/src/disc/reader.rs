use std::{
    io,
    io::{BufRead, Seek, SeekFrom},
    sync::Arc,
};

use bytes::Bytes;
use zerocopy::FromBytes;

use crate::{
    Error, Result, ResultContext,
    common::{PartitionInfo, PartitionKind},
    disc::{
        BB2_OFFSET, BOOT_SIZE, BootHeader, DiscHeader, MINI_DVD_SIZE, SECTOR_GROUP_SIZE, SECTOR_SIZE,
        direct::DirectDiscReader, fst::Fst, gcn::PartitionReaderGC,
        preloader::{
            Preloader, SectorGroup, SectorGroupLoader, SectorGroupRequest, fetch_sector_group,
        },
        wii::REGION_SIZE,
    },
    io::block::BlockReader,
    read::{DiscMeta, DiscOptions, PartitionEncryption, PartitionOptions, PartitionReader},
    util::{
        array_ref, impl_read_for_bufread,
        read::read_arc,
    },
};

pub struct DiscReader {
    io: Box<dyn BlockReader>,
    preloader: Arc<Preloader>,
    pos: u64,
    size: u64,
    mode: PartitionEncryption,
    raw_boot: Arc<[u8; BOOT_SIZE]>,
    sector_group: Option<SectorGroup>,
}

impl Clone for DiscReader {
    fn clone(&self) -> Self {
        Self {
            io: self.io.clone(),
            preloader: self.preloader.clone(),
            pos: 0,
            size: self.size,
            mode: self.mode,
            raw_boot: self.raw_boot.clone(),
            sector_group: None,
        }
    }
}

impl DiscReader {
    pub fn new(inner: Box<dyn BlockReader>, options: &DiscOptions) -> Result<Self> {
        let mut reader = DirectDiscReader::new(inner)?;

        let raw_boot: Arc<[u8; BOOT_SIZE]> =
            read_arc(reader.as_mut()).context("Reading disc headers")?;
        let disc_header = DiscHeader::ref_from_bytes(&raw_boot[..size_of::<DiscHeader>()])
            .expect("Invalid disc header alignment");
        let disc_header_arc = Arc::from(disc_header.clone());

        if disc_header.is_wii() {
            return Err(Error::DiscFormat("Wii support is disabled for raw or encrypted images; extract with your own tool first".into()));
        }
        if !disc_header.is_gamecube() {
            return Err(Error::DiscFormat("Invalid disc header".into()));
        }

        // Calculate disc size
        let io = reader.into_inner();
        let size = io.meta().disc_size.unwrap_or(MINI_DVD_SIZE);
        let preloader = Preloader::new(
            SectorGroupLoader::new(io.clone(), disc_header_arc, Arc::default()),
            #[cfg(feature = "threading")]
            options.preloader_threads,
        );
        Ok(Self {
            io,
            preloader,
            pos: 0,
            size,
            mode: options.partition_encryption,
            raw_boot,
            sector_group: None,
        })
    }

    #[inline]
    pub fn reset(&mut self) { self.pos = 0; }

    #[inline]
    pub fn position(&self) -> u64 { self.pos }

    #[inline]
    pub fn disc_size(&self) -> u64 { self.size }

    #[inline]
    pub fn header(&self) -> &DiscHeader {
        DiscHeader::ref_from_bytes(&self.raw_boot[..size_of::<DiscHeader>()])
            .expect("Invalid disc header alignment")
    }

    #[inline]
    pub fn region(&self) -> Option<&[u8; REGION_SIZE]> {
        None
    }

    #[inline]
    pub fn partitions(&self) -> &[PartitionInfo] {
        &[]
    }

    /// A reference to the disc's boot header (BB2) for GameCube discs.
    /// For Wii discs, use the boot header from the appropriate [PartitionInfo].
    #[inline]
    pub fn boot_header(&self) -> Option<&BootHeader> {
        Some(BootHeader::ref_from_bytes(array_ref![self.raw_boot, BB2_OFFSET, size_of::<BootHeader>()])
            .expect("Invalid boot header alignment"))
    }

    /// A reference to the raw FST for GameCube discs.
    /// For Wii discs, use the FST from the appropriate [PartitionInfo].
    #[inline]
    pub fn fst(&self) -> Option<Fst<'_>> {
        None
    }

    #[inline]
    pub fn meta(&self) -> DiscMeta { self.io.meta() }

    /// Opens a new, decrypted partition read stream for the specified partition index.
    pub fn open_partition(
        &self,
        index: usize,
        _options: &PartitionOptions,
    ) -> Result<Box<dyn PartitionReader>> {
        if index == 0 {
            Ok(PartitionReaderGC::new(self.preloader.clone(), self.disc_size())?)
        } else {
            Err(Error::DiscFormat("GameCube discs only have one partition".to_string()))
        }
    }

    /// Opens a new, decrypted partition read stream for the first partition matching
    /// the specified kind.
    pub fn open_partition_kind(
        &self,
        kind: PartitionKind,
        _options: &PartitionOptions,
    ) -> Result<Box<dyn PartitionReader>> {
        if kind == PartitionKind::Data {
            Ok(PartitionReaderGC::new(self.preloader.clone(), self.disc_size())?)
        } else {
            Err(Error::DiscFormat("GameCube discs only have a data partition".to_string()))
        }
    }

    pub fn load_sector_group(
        &mut self,
        abs_sector: u32,
        force_rehash: bool,
    ) -> io::Result<(&SectorGroup, bool)> {
        let (request, max_groups) = {
            let group_idx = abs_sector / 64;
            let max_groups = self.size.div_ceil(SECTOR_GROUP_SIZE as u64) as u32;
            let request = SectorGroupRequest {
                group_idx,
                partition_idx: None,
                mode: self.mode,
                force_rehash,
            };
            (request, max_groups)
        };

        // Load sector group
        let (sector_group, updated) =
            fetch_sector_group(request, max_groups, &mut self.sector_group, &self.preloader)?;

        Ok((sector_group, updated))
    }

    pub fn fill_buf_internal(&mut self) -> io::Result<Bytes> {
        let pos = self.pos;
        let size = self.size;
        if pos >= size {
            return Ok(Bytes::new());
        }

        // Load sector group
        let abs_sector = (pos / SECTOR_SIZE as u64) as u32;
        let (sector_group, _updated) = self.load_sector_group(abs_sector, false)?;

        // Calculate the number of consecutive sectors in the group
        let group_sector = abs_sector - sector_group.start_sector;
        let consecutive_sectors = sector_group.consecutive_sectors(group_sector);
        if consecutive_sectors == 0 {
            return Ok(Bytes::new());
        }
        let num_sectors = group_sector + consecutive_sectors;

        // Read from sector group buffer
        let group_start = sector_group.start_sector as u64 * SECTOR_SIZE as u64;
        let offset = (pos - group_start) as usize;
        let end = (num_sectors as u64 * SECTOR_SIZE as u64).min(size - group_start) as usize;
        Ok(sector_group.data.slice(offset..end))
    }
}

impl BufRead for DiscReader {
    fn fill_buf(&mut self) -> io::Result<&[u8]> {
        let pos = self.pos;
        let size = self.size;
        if pos >= size {
            return Ok(&[]);
        }


        // Load sector group
        let abs_sector = (pos / SECTOR_SIZE as u64) as u32;
        let (sector_group, _updated) = self.load_sector_group(abs_sector, false)?;

        // Calculate the number of consecutive sectors in the group
        let group_sector = abs_sector - sector_group.start_sector;
        let consecutive_sectors = sector_group.consecutive_sectors(group_sector);
        if consecutive_sectors == 0 {
            return Ok(&[]);
        }
        let num_sectors = group_sector + consecutive_sectors;

        // Read from sector group buffer
        let group_start = sector_group.start_sector as u64 * SECTOR_SIZE as u64;
        let offset = (pos - group_start) as usize;
        let end = (num_sectors as u64 * SECTOR_SIZE as u64).min(size - group_start) as usize;
        Ok(&sector_group.data[offset..end])
    }

    #[inline]
    fn consume(&mut self, amt: usize) { self.pos += amt as u64; }
}

impl_read_for_bufread!(DiscReader);

impl Seek for DiscReader {
    fn seek(&mut self, pos: SeekFrom) -> io::Result<u64> {
        self.pos = match pos {
            SeekFrom::Start(v) => v,
            SeekFrom::End(_) => {
                return Err(io::Error::new(
                    io::ErrorKind::Unsupported,
                    "BlockIOReader: SeekFrom::End is not supported".to_string(),
                ));
            }
            SeekFrom::Current(v) => self.pos.saturating_add_signed(v),
        };
        Ok(self.pos)
    }
}
