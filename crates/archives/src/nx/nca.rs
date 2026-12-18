// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//
// An NCA of a container: its header (AES-128-XTS), its key (a ticket's title key, or the key area), its four sections, and a section's bytes read
// at any offset, decrypted as they are read (AES-128-CTR from the section's counter template and the byte's position in the NCA), as nx_nca.c
// nx_nca_open_store and ctr_read_at. Sparse sections, patch (BKTR) sections and compressed sections are read by later steps of this reader.

use super::container::{Container, Entry};
use super::crypto::Aes128Key;
use super::crypto::{ctr_apply, ctr_for, ecb_decrypt, xts_decrypt};
use super::keys::{KAEK_NAMES, Keys};
use super::read_at::{ReadAt, u32le, u64le};
use super::{NxError, Result};
use sha2::{Digest, Sha256};
use std::sync::Arc;

pub const FS_ROMFS: u8 = 0;
pub const FS_PFS0: u8 = 1;
/// A section's encryption (fs header 0x04): none, XTS, CTR, a patch of another title's RomFS (BKTR)
pub const CRYPT_NONE: u8 = 1;
pub const CRYPT_XTS: u8 = 2;
pub const CRYPT_CTR: u8 = 3;
pub const CRYPT_BKTR: u8 = 4;

#[derive(Clone, Debug)]
pub struct Section {
    pub fs_type: u8,
    pub hash_type: u8,
    pub crypt_type: u8,
    /// in the NCA
    pub off: u64,
    pub size: u64,
    /// the counter template (bytes 0..8; 8..16 come from the position)
    pub ctr: [u8; 16],
    /// the PFS0 header's or the RomFS header's offset in the section
    pub data_off: u64,
    /// the fs header has a SparseInfo (0x148) / a CompressionInfo (0x178)
    pub sparse: bool,
    pub compressed: bool,
}

pub struct Nca {
    pub id: String,
    file: Arc<dyn ReadAt>,
    base_off: u64,
    pub size: u64,
    pub hdr: Box<[u8; 0xC00]>,
    pub content_type: u8,
    pub title_id: u64,
    pub key_gen: usize,
    pub has_rights: bool,
    key: Option<Aes128Key>,
    /// why there is no key, when there is none
    pub key_why: String,
    pub sections: [Option<Section>; 4],
}

fn xts_keys(hk: &[u8; 32]) -> (Aes128Key, Aes128Key) {
    (
        Aes128Key::new(hk[..16].try_into().unwrap()),
        Aes128Key::new(hk[16..].try_into().unwrap()),
    )
}

/// An NCA is named by the first half of its SHA-256 as hex: the `size` bytes at `off` hash to the name's 32 hex digits
fn named_by_sha(f: &dyn ReadAt, off: u64, size: u64, name: &str) -> bool {
    let Some(id) = name.get(..32).filter(|h| h.is_ascii()).and_then(|h| {
        (0..16)
            .map(|i| u8::from_str_radix(&h[2 * i..2 * i + 2], 16).ok())
            .collect::<Option<Vec<u8>>>()
    }) else {
        return false;
    };
    let mut h = Sha256::new();
    let mut buf = vec![0u8; 1 << 20];
    let mut o = 0;
    while o < size {
        let k = (size - o).min(buf.len() as u64) as usize;
        if f.read_at(off + o, &mut buf[..k]).is_err() {
            return false;
        }
        h.update(&buf[..k]);
        o += k as u64;
    }
    h.finalize()[..16] == id[..]
}

impl Nca {
    /// The NCA of container entry `e`
    pub fn open(c: &Container, e: &Entry, keys: &Keys) -> Result<Self> {
        let id: String = e.name.chars().take(64).collect();
        let Some(hk) = keys.header_key else {
            return Err(NxError("keys not loaded (nximport_keys)".into()));
        };
        let file_size = c.file.len();
        let avail = file_size.saturating_sub(e.off);
        let past = e.size > avail;
        let cut_off = || {
            NxError(format!(
                "{}: {} lies outside its file ({} + {} > {} bytes): the file is cut off",
                c.leaf(),
                id,
                e.off,
                e.size,
                file_size
            ))
        };
        if e.size < 0xC00 {
            return Err(NxError(format!("{id}: too small for an NCA")));
        }
        if past && avail < 0xC00 {
            return Err(cut_off());
        }
        let mut hdr = Box::new([0u8; 0xC00]);
        c.file.read_at(e.off, &mut hdr[..])?;
        let (k1, k2) = xts_keys(&hk);
        xts_decrypt(&k1, &k2, 0, 0x200, &mut hdr[..0x400]);
        match &hdr[0x200..0x204] {
            b"NCA3" => xts_decrypt(&k1, &k2, 2, 0x200, &mut hdr[0x400..]),
            b"NCA2" => {
                for i in 0..4 {
                    xts_decrypt(
                        &k1,
                        &k2,
                        0,
                        0x200,
                        &mut hdr[0x400 + 0x200 * i..0x600 + 0x200 * i],
                    );
                }
            }
            _ if past => return Err(cut_off()),
            _ => return Err(NxError(format!("{id}: not an NCA (wrong header key?)"))),
        }
        let mut size = e.size;
        if past {
            // an entry larger than the NCA in it (NARUTO X BORUTO's DLC Pack 5): the NCA's own size when it fits and its bytes hash to its name
            let hs = u64le(&hdr[..], 0x208);
            if hs < 0xC00 || hs > avail || !named_by_sha(&*c.file, e.off, hs, &e.name) {
                return Err(cut_off());
            }
            size = hs;
        }
        let content_type = hdr[0x205];
        let title_id = u64le(&hdr[..], 0x210);
        let kg = (hdr[0x206].max(hdr[0x220]) as usize).saturating_sub(1);
        let kaek = hdr[0x207] as usize;
        let rights: [u8; 16] = hdr[0x230..0x240].try_into().unwrap();
        let has_rights = rights != [0u8; 16];
        let (mut key, mut key_why) = (None, String::new());
        if kg >= 32 || kaek > 2 {
            key_why = format!("key generation {kg} / key area index {kaek} out of range");
        } else if has_rights {
            let tk = c
                .tickets
                .iter()
                .chain(keys.title_keys.iter())
                .find(|t| t.rights == rights);
            match (tk, keys.titlekek[kg]) {
                (None, _) => {
                    key_why =
                        "no ticket for its rights id (not in the file, nor in title.keys)".into()
                }
                (_, None) => key_why = format!("prod.keys has no titlekek_{kg:02x}"),
                (Some(t), Some(kek)) => {
                    let mut k = t.key;
                    Aes128Key::new(&kek).decrypt_block_in_place(&mut k);
                    key = Some(Aes128Key::new(&k));
                }
            }
        } else if let Some(ka) = keys.kaek[kaek][kg] {
            let mut area: [u8; 0x40] = hdr[0x300..0x340].try_into().unwrap();
            ecb_decrypt(&Aes128Key::new(&ka), &mut area);
            key = Some(Aes128Key::new(area[0x20..0x30].try_into().unwrap())); // key 2: the CTR key
        } else {
            key_why = format!(
                "prod.keys has no key_area_key_{}_{kg:02x}",
                KAEK_NAMES[kaek]
            );
        }
        let mut sections: [Option<Section>; 4] = Default::default();
        for (i, slot) in sections.iter_mut().enumerate() {
            let te = &hdr[0x240 + 0x10 * i..];
            let fh = &hdr[0x400 + 0x200 * i..0x600 + 0x200 * i];
            let (ms, me) = (u32le(te, 0) as u64, u32le(te, 4) as u64);
            if me == 0 {
                continue;
            }
            let sparse = fh[0x148..0x178].iter().any(|&b| b != 0);
            if me < ms || (!sparse && me * 0x200 > size) {
                return Err(NxError(format!(
                    "{id}: section {i} ({:#x}..{:#x}) lies outside the NCA ({size:#x} bytes)",
                    ms * 0x200,
                    me * 0x200
                )));
            }
            let compressed = fh[0x178..0x1A0].iter().any(|&b| b != 0);
            if compressed && (&fh[0x188..0x18C] != b"BKTR" || u32le(fh, 0x18C) != 1) {
                return Err(NxError(format!(
                    "{id}: section {i}: bad compression table header"
                )));
            }
            let mut ctr = [0u8; 16];
            for j in 0..8 {
                ctr[j] = fh[0x140 + 7 - j];
            }
            let fs_type = fh[2];
            let data_off = match fs_type {
                FS_PFS0 => u64le(fh, 0x40),
                FS_ROMFS => u64le(fh, 0x8 + 0x10 + 0x18 * 5), // IVFC level 6 (the data) logical offset: the superblock at 8, its levels of 0x18 from 0x10
                _ => 0,
            };
            *slot = Some(Section {
                fs_type,
                hash_type: fh[3],
                crypt_type: fh[4],
                off: ms * 0x200,
                size: (me - ms) * 0x200,
                ctr,
                data_off,
                sparse,
                compressed,
            });
        }
        Ok(Self {
            id,
            file: c.file.clone(),
            base_off: e.off,
            size,
            hdr,
            content_type,
            title_id,
            key_gen: kg,
            has_rights,
            key,
            key_why,
            sections,
        })
    }

    pub fn key_ok(&self) -> bool {
        self.key.is_some()
    }

    /// The first present section of that type (an ExeFS is the lowest PFS0)
    pub fn find_section(&self, fs_type: u8) -> Option<usize> {
        self.sections
            .iter()
            .position(|s| s.as_ref().is_some_and(|s| s.fs_type == fs_type))
    }

    /// The section's bytes at `off`, decrypted
    pub fn read(&self, sec: usize, off: u64, buf: &mut [u8]) -> Result<()> {
        let s = self
            .sections
            .get(sec)
            .and_then(Option::as_ref)
            .ok_or_else(|| NxError(format!("{}: no section {sec}", self.id)))?;
        if s.sparse || s.compressed || s.crypt_type == CRYPT_BKTR {
            return Err(NxError(format!(
                "{}: section {sec}: sparse, compressed and patch sections are not read here yet",
                self.id
            )));
        }
        if off.checked_add(buf.len() as u64).is_none_or(|e| e > s.size) {
            return Err(NxError(format!(
                "{}: section {sec}: read of {} bytes at {off:#x} past its end ({:#x})",
                self.id,
                buf.len(),
                s.size
            )));
        }
        let abs = s.off + off; // the position in the NCA, which the counter counts
        match s.crypt_type {
            CRYPT_NONE => Ok(self.file.read_at(self.base_off + abs, buf)?),
            CRYPT_CTR => {
                let key = self
                    .key
                    .as_ref()
                    .ok_or_else(|| NxError(format!("{}: {}", self.id, self.key_why)))?;
                self.ctr_read(key, &s.ctr, abs, buf)
            }
            t => Err(NxError(format!(
                "{}: section {sec} uses encryption type {t}, which this reader does not read",
                self.id
            ))),
        }
    }

    /// The NCA's bytes at `abs` decrypted with counter template `tmpl` into buf, in place (nx_nca.c ctr_read_at): a 16-byte block the range begins inside,
    /// the whole blocks straight into buf, a block it ends inside
    fn ctr_read(&self, key: &Aes128Key, tmpl: &[u8; 16], abs: u64, buf: &mut [u8]) -> Result<()> {
        let skip = (abs & 15) as usize;
        let head = if skip > 0 {
            (16 - skip).min(buf.len())
        } else {
            0
        };
        if head > 0 {
            let mut b = [0u8; 16];
            self.file
                .read_at(self.base_off + abs - skip as u64, &mut b)?;
            ctr_apply(key, ctr_for(tmpl, abs - skip as u64), &mut b);
            buf[..head].copy_from_slice(&b[skip..skip + head]);
        }
        let mid = (buf.len() - head) & !15;
        let at = abs + head as u64;
        if mid > 0 {
            let m = &mut buf[head..head + mid];
            self.file.read_at(self.base_off + at, m)?;
            ctr_apply(key, ctr_for(tmpl, at), m);
        }
        let tail = buf.len() - head - mid;
        if tail > 0 {
            let at = at + mid as u64;
            let mut b = [0u8; 16];
            self.file.read_at(self.base_off + at, &mut b)?;
            ctr_apply(key, ctr_for(tmpl, at), &mut b);
            buf[head + mid..].copy_from_slice(&b[..tail]);
        }
        Ok(())
    }

    /// The files of a PFS0 section: (name, offset in the section, size), sorted by name
    pub fn pfs0_files(&self, sec: usize) -> Result<Vec<(String, u64, u64)>> {
        let s = self.sections[sec]
            .as_ref()
            .filter(|s| s.fs_type == FS_PFS0)
            .ok_or_else(|| NxError(format!("{}: section {sec} is not a PFS0", self.id)))?;
        let mut h = [0u8; 0x10];
        self.read(sec, s.data_off, &mut h)?;
        if &h[..4] != b"PFS0" {
            return Err(NxError(format!(
                "{}: section {sec} has no PFS0 header (wrong key?)",
                self.id
            )));
        }
        let (cnt, ss) = (u32le(&h, 4) as usize, u32le(&h, 8) as usize);
        if cnt > 10_000 || ss > 16 << 20 {
            return Err(NxError(format!("{}: bad PFS0 header", self.id)));
        }
        let mut tab = vec![0u8; 0x18 * cnt + ss];
        self.read(sec, s.data_off + 0x10, &mut tab)?;
        let data = s.data_off + 0x10 + tab.len() as u64;
        let strings = &tab[0x18 * cnt..];
        let mut out = Vec::with_capacity(cnt);
        for i in 0..cnt {
            let e = &tab[0x18 * i..];
            let no = u32le(e, 0x10) as usize;
            if no >= ss {
                return Err(NxError(format!("{}: PFS0 name out of range", self.id)));
            }
            let n = &strings[no..];
            let n = &n[..n.iter().position(|&b| b == 0).unwrap_or(n.len())];
            out.push((
                String::from_utf8_lossy(n).into_owned(),
                data.checked_add(u64le(e, 0))
                    .ok_or_else(|| NxError(format!("{}: PFS0 entry out of range", self.id)))?,
                u64le(e, 8),
            ));
        }
        out.sort_by(|a, b| a.0.as_bytes().cmp(b.0.as_bytes()));
        Ok(out)
    }
}

#[cfg(test)]
mod tests {
    use super::super::testdump::{self, Sec};
    use super::*;

    fn open(nsp: Vec<u8>, name: &str, keys: &Keys) -> Result<Nca> {
        let c = Container::from_reader("t.nsp".into(), Arc::new(nsp), keys)?;
        let e = c.find(name).unwrap().clone();
        Nca::open(&c, &e, keys)
    }

    #[test]
    fn key_area_ctr_and_plain_sections() {
        let data: Vec<u8> = (0..5000u32).map(|i| (i * 7) as u8).collect();
        let n = testdump::nca(
            1,
            0x0100_AAAA_0000_B000,
            [0; 16],
            &[
                Sec {
                    fs_type: FS_PFS0,
                    crypt_type: CRYPT_CTR,
                    data_off: 0,
                    bytes: data.clone(),
                },
                Sec {
                    fs_type: FS_ROMFS,
                    crypt_type: CRYPT_NONE,
                    data_off: 0x10,
                    bytes: b"plain bytes".to_vec(),
                },
            ],
        );
        let nca = open(testdump::nsp(&[("a.nca", &n)]), "a.nca", &testdump::keys()).unwrap();
        assert!(nca.key_ok());
        assert_eq!(
            (nca.content_type, nca.title_id, nca.key_gen, nca.has_rights),
            (1, 0x0100_AAAA_0000_B000, 0, false)
        );
        assert_eq!(nca.find_section(FS_ROMFS), Some(1));
        assert_eq!(nca.sections[1].as_ref().unwrap().data_off, 0x10);
        for (off, len) in [
            (0u64, 16usize),
            (3, 29),
            (17, 1),
            (4000, 1000),
            (0, 5000),
            (4999, 1),
        ] {
            let mut b = vec![0u8; len];
            nca.read(0, off, &mut b).unwrap();
            assert_eq!(
                b,
                data[off as usize..off as usize + len],
                "CTR at {off} for {len}"
            );
        }
        let mut b = [0u8; 11];
        nca.read(1, 0, &mut b).unwrap();
        assert_eq!(&b, b"plain bytes");
        assert!(
            nca.read(1, 0x200 - 4, &mut b).is_err(),
            "past the section's end"
        );
    }

    #[test]
    fn a_ticket_and_the_reasons_without_a_key() {
        let rights = [0xAB; 16];
        let n = testdump::nca(
            0,
            1,
            rights,
            &[Sec {
                fs_type: FS_ROMFS,
                crypt_type: CRYPT_CTR,
                data_off: 0,
                bytes: b"secret".to_vec(),
            }],
        );
        let t = testdump::ticket(rights);
        let nca = open(
            testdump::nsp(&[("a.nca", &n), ("a.tik", &t)]),
            "a.nca",
            &testdump::keys(),
        )
        .unwrap();
        let mut b = [0u8; 6];
        nca.read(0, 0, &mut b).unwrap();
        assert_eq!(&b, b"secret", "the title key of the NSP's own ticket");
        let no_tik = open(testdump::nsp(&[("a.nca", &n)]), "a.nca", &testdump::keys()).unwrap();
        assert!(!no_tik.key_ok());
        assert_eq!(
            no_tik.key_why,
            "no ticket for its rights id (not in the file, nor in title.keys)"
        );
        assert!(no_tik.read(0, 0, &mut b).is_err());
        let mut k = testdump::keys();
        k.title_keys.push(super::super::keys::TitleKey {
            rights,
            key: {
                let mut x = testdump::BODY_KEY;
                Aes128Key::new(&testdump::TITLEKEK).encrypt_block_in_place(&mut x);
                x
            },
        });
        assert!(
            open(testdump::nsp(&[("a.nca", &n)]), "a.nca", &k)
                .unwrap()
                .key_ok(),
            "title.keys"
        );
        k.titlekek[0] = None;
        assert_eq!(
            open(testdump::nsp(&[("a.nca", &n)]), "a.nca", &k)
                .unwrap()
                .key_why,
            "prod.keys has no titlekek_00"
        );
        let mut k = testdump::keys();
        k.kaek[0][0] = None;
        let plain = testdump::nca(
            0,
            1,
            [0; 16],
            &[Sec {
                fs_type: FS_ROMFS,
                crypt_type: CRYPT_CTR,
                data_off: 0,
                bytes: vec![1],
            }],
        );
        assert_eq!(
            open(testdump::nsp(&[("a.nca", &plain)]), "a.nca", &k)
                .unwrap()
                .key_why,
            "prod.keys has no key_area_key_application_00"
        );
    }

    #[test]
    fn wrong_header_key_and_a_cut_off_file() {
        let n = testdump::nca(
            0,
            1,
            [0; 16],
            &[Sec {
                fs_type: FS_ROMFS,
                crypt_type: CRYPT_NONE,
                data_off: 0,
                bytes: vec![1; 0x400],
            }],
        );
        let mut k = testdump::keys();
        k.header_key = Some([0; 32]);
        assert_eq!(
            open(testdump::nsp(&[("a.nca", &n)]), "a.nca", &k)
                .err()
                .unwrap()
                .0,
            "a.nca: not an NCA (wrong header key?)"
        );
        let mut nsp = testdump::nsp(&[("a.nca", &n)]);
        let cut = nsp.len() - 0x300;
        nsp.truncate(cut);
        let e = open(nsp, "a.nca", &testdump::keys()).err().unwrap().0;
        assert!(
            e.starts_with("t.nsp: a.nca lies outside its file")
                && e.ends_with("the file is cut off"),
            "{e}"
        );
    }

    #[test]
    fn pfs0_files_sorted() {
        let inner = super::super::container::pfs0(&[("b.cnmt", b"BB"), ("a.bin", b"A")], false);
        let n = testdump::nca(
            1,
            1,
            [0; 16],
            &[Sec {
                fs_type: FS_PFS0,
                crypt_type: CRYPT_CTR,
                data_off: 0,
                bytes: inner,
            }],
        );
        let nca = open(
            testdump::nsp(&[("m.cnmt.nca", &n)]),
            "m.cnmt.nca",
            &testdump::keys(),
        )
        .unwrap();
        let files = nca.pfs0_files(0).unwrap();
        assert_eq!(
            files.iter().map(|f| f.0.as_str()).collect::<Vec<_>>(),
            ["a.bin", "b.cnmt"]
        );
        let mut b = [0u8; 2];
        nca.read(0, files[1].1, &mut b).unwrap();
        assert_eq!(&b, b"BB");
    }
}
