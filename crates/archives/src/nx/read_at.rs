// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//
// ReadAt: the one way every layer of a dump is read, a range at an offset, from any number of threads at once, with no position of its own.

use std::fs::File;
use std::io;
use std::sync::Arc;

/// Bytes read at an offset. A read past the end is an error, as a short read of the C importer is (nx_pread_all)
pub trait ReadAt: Send + Sync {
    /// The length in bytes
    fn len(&self) -> u64;
    /// Fills `buf` with the bytes at `off`
    fn read_at(&self, off: u64, buf: &mut [u8]) -> io::Result<()>;
    fn is_empty(&self) -> bool {
        self.len() == 0
    }
}

fn past_end(off: u64, n: usize, len: u64) -> io::Error {
    io::Error::new(
        io::ErrorKind::UnexpectedEof,
        format!("read of {n} bytes at {off:#x} past the end ({len:#x} bytes)"),
    )
}

/// A file, read with pread (no shared position)
pub struct FileAt {
    file: File,
    len: u64,
}

impl FileAt {
    pub fn open(path: &std::path::Path) -> io::Result<Self> {
        let file = File::open(path)?;
        let len = file.metadata()?.len();
        Ok(Self { file, len })
    }
}

impl ReadAt for FileAt {
    fn len(&self) -> u64 {
        self.len
    }
    fn read_at(&self, off: u64, buf: &mut [u8]) -> io::Result<()> {
        if off
            .checked_add(buf.len() as u64)
            .is_none_or(|e| e > self.len)
        {
            return Err(past_end(off, buf.len(), self.len));
        }
        #[cfg(unix)]
        {
            std::os::unix::fs::FileExt::read_exact_at(&self.file, buf, off)
        }
        #[cfg(windows)]
        {
            let mut done = 0;
            while done < buf.len() {
                let n = std::os::windows::fs::FileExt::seek_read(
                    &self.file,
                    &mut buf[done..],
                    off + done as u64,
                )?;
                if n == 0 {
                    return Err(past_end(off, buf.len(), self.len));
                }
                done += n;
            }
            Ok(())
        }
    }
}

impl ReadAt for [u8] {
    fn len(&self) -> u64 {
        <[u8]>::len(self) as u64
    }
    fn read_at(&self, off: u64, buf: &mut [u8]) -> io::Result<()> {
        let end = off
            .checked_add(buf.len() as u64)
            .filter(|&e| e <= self.len() as u64)
            .ok_or_else(|| past_end(off, buf.len(), self.len() as u64))?;
        buf.copy_from_slice(&self[off as usize..end as usize]);
        Ok(())
    }
}

impl ReadAt for Vec<u8> {
    fn len(&self) -> u64 {
        self.as_slice().len() as u64
    }
    fn read_at(&self, off: u64, buf: &mut [u8]) -> io::Result<()> {
        self.as_slice().read_at(off, buf)
    }
}

impl<R: ReadAt + ?Sized> ReadAt for Arc<R> {
    fn len(&self) -> u64 {
        (**self).len()
    }
    fn read_at(&self, off: u64, buf: &mut [u8]) -> io::Result<()> {
        (**self).read_at(off, buf)
    }
}

/// The range [start, start + len) of another ReadAt
pub struct Sub<R> {
    inner: R,
    start: u64,
    len: u64,
}

impl<R: ReadAt> Sub<R> {
    /// The range, which must lie inside `inner`
    pub fn new(inner: R, start: u64, len: u64) -> io::Result<Self> {
        if start.checked_add(len).is_none_or(|e| e > inner.len()) {
            return Err(past_end(start, len as usize, inner.len()));
        }
        Ok(Self { inner, start, len })
    }
}

impl<R: ReadAt> ReadAt for Sub<R> {
    fn len(&self) -> u64 {
        self.len
    }
    fn read_at(&self, off: u64, buf: &mut [u8]) -> io::Result<()> {
        if off
            .checked_add(buf.len() as u64)
            .is_none_or(|e| e > self.len)
        {
            return Err(past_end(off, buf.len(), self.len));
        }
        self.inner.read_at(self.start + off, buf)
    }
}

/// Little-endian fields of a byte slice that is known to hold them
pub(crate) fn u16le(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes(b[o..o + 2].try_into().unwrap())
}
pub(crate) fn u32le(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
pub(crate) fn u64le(b: &[u8], o: usize) -> u64 {
    u64::from_le_bytes(b[o..o + 8].try_into().unwrap())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn slices_files_and_ranges() {
        let data: Vec<u8> = (0..=255u8).collect();
        let mut b = [0u8; 4];
        data.read_at(10, &mut b).unwrap();
        assert_eq!(b, [10, 11, 12, 13]);
        assert!(data.read_at(253, &mut b).is_err(), "past the end");
        let s = Sub::new(Arc::new(data.clone()), 100, 50).unwrap();
        s.read_at(46, &mut b).unwrap();
        assert_eq!(b, [146, 147, 148, 149]);
        assert!(s.read_at(47, &mut b).is_err(), "past the range's end");
        assert!(
            Sub::new(Arc::new(data.clone()), 250, 10).is_err(),
            "a range past its inner end"
        );
        let dir = std::env::temp_dir().join(format!("nx_read_at_{}", std::process::id()));
        std::fs::write(&dir, &data).unwrap();
        let f = FileAt::open(&dir).unwrap();
        assert_eq!(f.len(), 256);
        f.read_at(200, &mut b).unwrap();
        assert_eq!(b, [200, 201, 202, 203]);
        assert!(f.read_at(254, &mut b).is_err());
        drop(f);
        std::fs::remove_file(&dir).unwrap();
    }
}
