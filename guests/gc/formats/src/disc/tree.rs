//! A read-only view of an extracted game partition, preserving the offsets
//! the apploader and FST use. Unextracted padding reads as zeroes.
use super::{MAX, bad, is_wii, name, read, word};
use std::fs::File;
use std::io::{Read, Result, Seek, SeekFrom};
use std::path::{Path, PathBuf};

struct Extent {
    start: u64,
    end: u64,
    path: PathBuf,
}

pub(super) struct Tree {
    extents: Vec<Extent>,
    position: u64,
    current: Option<(usize, File)>,
}

pub(super) fn root(path: &Path) -> Option<PathBuf> {
    ["", "DATA", "data"]
        .into_iter()
        .map(|dir| path.join(dir))
        .find(|p| p.join("sys/boot.bin").is_file())
}

impl Tree {
    fn add(&mut self, path: PathBuf, start: u64, expected: Option<u64>) -> Result<()> {
        let meta = path.symlink_metadata()?;
        if !meta.is_file() || expected.is_some_and(|len| len != meta.len()) {
            return Err(std::io::Error::new(
                std::io::ErrorKind::InvalidData,
                format!("invalid partition file {}", path.display()),
            ));
        }
        if meta.len() != 0 {
            let end = start
                .checked_add(meta.len())
                .filter(|&n| n <= 9_400_000_000)
                .ok_or_else(bad)?;
            self.extents.push(Extent { start, end, path });
        }
        Ok(())
    }

    pub(super) fn open(root: &Path) -> Result<Self> {
        let sys = root.join("sys");
        let files = root.join("files");
        for dir in [root, &sys, &files] {
            if !dir.symlink_metadata()?.is_dir() {
                return Err(bad());
            }
        }
        let mut tree = Self {
            extents: Vec::new(),
            position: 0,
            current: None,
        };
        tree.add(sys.join("boot.bin"), 0, Some(0x440))?;
        let h = read(&mut File::open(sys.join("boot.bin"))?, 0, 0x440)?;
        if !is_wii(&h) {
            return Err(bad());
        }
        tree.add(sys.join("bi2.bin"), 0x440, Some(0x2000))?;
        tree.add(sys.join("apploader.img"), 0x2440, None)?;
        tree.add(sys.join("main.dol"), word(&h, 0x420)? as u64 * 4, None)?;
        let size = word(&h, 0x428)?
            .checked_mul(4)
            .filter(|&v| v <= MAX)
            .ok_or_else(bad)?;
        tree.add(
            sys.join("fst.bin"),
            word(&h, 0x424)? as u64 * 4,
            Some(size as u64),
        )?;
        let fst = read(&mut File::open(sys.join("fst.bin"))?, 0, size)?;
        tree.files(files, &fst)?;
        tree.extents.sort_by_key(|e| e.start);
        if tree.extents.windows(2).any(|w| w[0].end > w[1].start) {
            return Err(bad());
        }
        Ok(tree)
    }

    fn files(&mut self, mut dir: PathBuf, fst: &[u8]) -> Result<()> {
        let count = word(fst, 8)?;
        if fst[0] != 1 || count == 0 || count > fst.len() / 12 {
            return Err(bad());
        }
        let (entries, names) = fst.split_at(count * 12);
        let mut ends = vec![count];
        for (i, e) in entries.as_chunks::<12>().0.iter().enumerate().skip(1) {
            while ends.last() == Some(&i) {
                ends.pop();
                dir.pop();
            }
            let part =
                std::str::from_utf8(name(names, word(e, 0)? & 0xffffff)?).map_err(|_| bad())?;
            if matches!(part, "" | "." | "..") || part.contains(['/', '\\', ':']) {
                return Err(bad());
            }
            let path = dir.join(part);
            let n = word(e, 8)?;
            match e[0] {
                0 => self.add(path, word(e, 4)? as u64 * 4, Some(n as u64))?,
                1 if n > i
                    && n <= *ends.last().ok_or_else(bad)?
                    && path.symlink_metadata()?.is_dir() =>
                {
                    dir = path;
                    ends.push(n);
                }
                _ => return Err(bad()),
            }
        }
        Ok(())
    }
}

impl Seek for Tree {
    fn seek(&mut self, to: SeekFrom) -> Result<u64> {
        self.position = match to {
            SeekFrom::Start(p) => Some(p),
            SeekFrom::Current(d) => self.position.checked_add_signed(d),
            SeekFrom::End(d) => self
                .extents
                .last()
                .ok_or_else(bad)?
                .end
                .checked_add_signed(d),
        }
        .ok_or_else(bad)?;
        self.current = None;
        Ok(self.position)
    }
}

impl Read for Tree {
    fn read(&mut self, buf: &mut [u8]) -> Result<usize> {
        let i = self.extents.partition_point(|e| e.end <= self.position);
        let Some(e) = self.extents.get(i) else {
            return Ok(0);
        };
        let n = if self.position < e.start {
            let n = (e.start - self.position).min(buf.len() as u64) as usize;
            buf[..n].fill(0);
            n
        } else {
            if self.current.as_ref().is_none_or(|(j, _)| *j != i) {
                let mut file = File::open(&e.path)?;
                file.seek(SeekFrom::Start(self.position - e.start))?;
                self.current = Some((i, file));
            }
            let n = (e.end - self.position).min(buf.len() as u64) as usize;
            self.current
                .as_mut()
                .ok_or_else(bad)?
                .1
                .read_exact(&mut buf[..n])?;
            n
        };
        self.position += n as u64;
        Ok(n)
    }
}
