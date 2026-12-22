//! Scans release files and archive members without printing matching bytes.

mod archives;
mod fingerprints;

use std::fs::{self, File};
use std::io::{self, Read, Seek};
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::thread;
use std::time::Instant;

use archives::Format;
use fingerprints::{Fingerprint, WII_FINGERPRINTS};

const CHUNK: usize = 64 * 1024;
const WINDOW: usize = 16;
/// SHA-256's initial state, FIPS 180-4 section 5.3.3.
const SHA256_IV: Fingerprint = [
    0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
];

struct Scanned<'a, R> {
    reader: R,
    label: &'a str,
    fingerprints: &'a [Fingerprint],
    block: [u8; 64],
    tail: [u8; WINDOW - 1],
    kept: usize,
    bytes: u64,
}

impl<'a, R: Read> Scanned<'a, R> {
    fn new(reader: R, label: &'a str, fingerprints: &'a [Fingerprint]) -> Self {
        let mut block = [0; 64];
        // Every input to SHA-256 here is exactly 128 bits, so only this one padded block is needed.
        block[WINDOW] = 0x80;
        block[63] = 128;
        Self {
            reader,
            label,
            fingerprints,
            block,
            tail: [0; WINDOW - 1],
            kept: 0,
            bytes: 0,
        }
    }

    fn windows(&mut self, bytes: &[u8], offset: u64) -> io::Result<()> {
        for (i, window) in bytes.windows(WINDOW).enumerate() {
            self.block[..WINDOW].copy_from_slice(window);
            let mut digest = SHA256_IV;
            sha2::block_api::compress256(&mut digest, std::slice::from_ref(&self.block));
            if self.fingerprints.contains(&digest) {
                let offset = offset + i as u64;
                return Err(io::Error::other(format!(
                    "{}: forbidden Wii common-key fingerprint at byte {offset}",
                    self.label
                )));
            }
        }
        Ok(())
    }

    fn finish(mut self) -> io::Result<u64> {
        let mut buffer = [0; CHUNK];
        loop {
            match self.read(&mut buffer) {
                Ok(0) => return Ok(self.bytes),
                Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
                result => {
                    result?;
                }
            }
        }
    }
}

impl<R: Read> Read for Scanned<'_, R> {
    fn read(&mut self, buffer: &mut [u8]) -> io::Result<usize> {
        let n = self.reader.read(buffer)?;
        let new = &buffer[..n];
        let head = n.min(WINDOW - 1);
        let mut edge = [0; 2 * (WINDOW - 1)];
        edge[..self.kept].copy_from_slice(&self.tail[..self.kept]);
        edge[self.kept..self.kept + head].copy_from_slice(&new[..head]);
        let edge = &edge[..self.kept + head];
        self.windows(edge, self.bytes - self.kept as u64)?;
        self.windows(new, self.bytes)?;
        self.bytes += n as u64;
        let last = if n < WINDOW - 1 { edge } else { new };
        self.kept = last.len().min(WINDOW - 1);
        self.tail[..self.kept].copy_from_slice(&last[last.len() - self.kept..]);
        Ok(n)
    }
}

fn scan_bytes(reader: impl Read, label: &str, fingerprints: &[Fingerprint]) -> io::Result<u64> {
    Scanned::new(reader, label, fingerprints).finish()
}

fn list_files(path: &Path, files: &mut Vec<PathBuf>, explicit: bool) -> io::Result<()> {
    let ty = fs::symlink_metadata(path)?.file_type();
    if ty.is_dir() {
        for entry in path.read_dir()? {
            list_files(&entry?.path(), files, false)?;
        }
    } else if ty.is_file() {
        files.push(path.to_owned());
    } else if explicit || !ty.is_symlink() {
        return Err(io::Error::other(format!(
            "not a regular file or directory: {}",
            path.display()
        )));
    }
    Ok(())
}

fn scan_file(path: &Path, label: &str, fingerprints: &[Fingerprint], depth: u8) -> io::Result<u64> {
    let mut file = File::open(path)?;
    let prefix = archives::prefix(&mut file)?;
    file.rewind()?;
    let name = path.file_name().unwrap_or_default().to_string_lossy();
    let extra = match Format::detect(&name, &prefix) {
        Format::Plain => 0,
        Format::AppImage => archives::appimage(path, &prefix, label, fingerprints, depth)?,
        format => {
            let bytes = archives::contents(format, &name, label, &mut file, fingerprints, depth)?;
            file.rewind()?;
            bytes
        }
    };
    Ok(extra + scan_bytes(file, label, fingerprints)?)
}

fn scan_paths(paths: &[impl AsRef<Path>], fingerprints: &[Fingerprint]) -> io::Result<u64> {
    let mut files = Vec::new();
    for path in paths {
        let path = path.as_ref();
        list_files(path, &mut files, true).map_err(|e| at(&path.display().to_string(), e))?;
    }
    if files.is_empty() {
        return Err(io::Error::other("no files to scan"));
    }
    let jobs = thread::available_parallelism().map_or(1, usize::from);
    let next = AtomicUsize::new(0);
    thread::scope(|scope| {
        let workers: Vec<_> = (0..jobs.min(files.len()))
            .map(|_| {
                scope.spawn(|| -> io::Result<u64> {
                    let mut bytes = 0;
                    while let Some(path) = files.get(next.fetch_add(1, Ordering::Relaxed)) {
                        let label = path.display().to_string();
                        bytes +=
                            scan_file(path, &label, fingerprints, 0).map_err(|e| at(&label, e))?;
                    }
                    Ok(bytes)
                })
            })
            .collect();
        workers
            .into_iter()
            .map(|worker| worker.join().unwrap())
            .sum()
    })
}

fn at(label: &str, error: impl std::fmt::Display) -> io::Error {
    io::Error::other(format!("{label}: {error}"))
}

fn main() -> ExitCode {
    let paths: Vec<PathBuf> = std::env::args_os().skip(1).map(PathBuf::from).collect();
    if paths.is_empty() {
        eprintln!("usage: relift-keyguard FILE_OR_DIRECTORY...");
        return ExitCode::from(2);
    }
    let start = Instant::now();
    match scan_paths(&paths, &WII_FINGERPRINTS) {
        Ok(bytes) => {
            let mb = bytes as f64 / 1_000_000.0;
            let seconds = start.elapsed().as_secs_f64();
            println!(
                "keyguard: {mb:.2} MB scanned in {seconds:.2} s ({:.2} MB/s)",
                mb / seconds
            );
            ExitCode::SUCCESS
        }
        Err(e) => {
            eprintln!("keyguard: {e}");
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod tests;
