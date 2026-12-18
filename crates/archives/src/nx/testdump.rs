// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//
// Test dumps with made-up keys: an NCA3 with a header encrypted as consoles encrypt it, a key area, and sections in the clear or AES-CTR, packed in
// an NSP with or without a ticket. No game data.

use super::container::pfs0;
use super::crypto::Aes128Key;
use super::crypto::{ctr_apply, ctr_for, xts_encrypt};
use super::keys::Keys;

pub const HEADER_KEY: [u8; 32] = [0x5a; 32];
pub const KAEK: [u8; 16] = [0x11; 16];
pub const BODY_KEY: [u8; 16] = [0x22; 16];
pub const TITLEKEK: [u8; 16] = [0x33; 16];

pub fn keys() -> Keys {
    let mut k = Keys {
        header_key: Some(HEADER_KEY),
        ..Default::default()
    };
    k.kaek[0][0] = Some(KAEK);
    k.titlekek[0] = Some(TITLEKEK);
    k
}

pub struct Sec {
    pub fs_type: u8,
    pub crypt_type: u8,
    pub data_off: u64,
    pub bytes: Vec<u8>,
}

/// An NCA3: content type, title id, rights id (zero: the key area holds the key), and its sections laid out from 0xC00 in media units of 0x200
pub fn nca(content_type: u8, title_id: u64, rights: [u8; 16], secs: &[Sec]) -> Vec<u8> {
    let mut hdr = vec![0u8; 0xC00];
    let mut body = Vec::new();
    for (i, s) in secs.iter().enumerate() {
        let start = 0xC00 + body.len() as u64;
        let mut b = s.bytes.clone();
        b.resize((b.len() + 0x1FF) & !0x1FF, 0);
        let fh = 0x400 + 0x200 * i;
        hdr[fh + 2] = s.fs_type;
        hdr[fh + 4] = s.crypt_type;
        let tmpl_hi = 0x0102_0304_0506_0700u64 | i as u64; // the section's counter, stored reversed in the fs header
        hdr[fh + 0x140..fh + 0x148].copy_from_slice(&tmpl_hi.to_le_bytes());
        let off_field = if s.fs_type == 1 { 0x40 } else { 0x90 }; // PFS0 superblock pfs0_offset; IVFC level 6 logical offset
        hdr[fh + off_field..fh + off_field + 8].copy_from_slice(&s.data_off.to_le_bytes());
        if s.crypt_type == 3 {
            let mut tmpl = [0u8; 16];
            tmpl[..8].copy_from_slice(&tmpl_hi.to_be_bytes());
            ctr_apply(&Aes128Key::new(&BODY_KEY), ctr_for(&tmpl, start), &mut b);
        }
        let te = 0x240 + 0x10 * i;
        hdr[te..te + 4].copy_from_slice(&((start / 0x200) as u32).to_le_bytes());
        hdr[te + 4..te + 8]
            .copy_from_slice(&(((start + b.len() as u64) / 0x200) as u32).to_le_bytes());
        body.extend(b);
    }
    hdr[0x200..0x204].copy_from_slice(b"NCA3");
    hdr[0x205] = content_type;
    hdr[0x208..0x210].copy_from_slice(&(0xC00 + body.len() as u64).to_le_bytes());
    hdr[0x210..0x218].copy_from_slice(&title_id.to_le_bytes());
    hdr[0x230..0x240].copy_from_slice(&rights);
    let mut area = [0u8; 0x40];
    area[0x20..0x30].copy_from_slice(&BODY_KEY);
    let ka = Aes128Key::new(&KAEK);
    for b in area.chunks_exact_mut(16) {
        ka.encrypt_block_in_place(b.try_into().unwrap());
    }
    hdr[0x300..0x340].copy_from_slice(&area);
    xts_encrypt(
        &Aes128Key::new(HEADER_KEY[..16].try_into().unwrap()),
        &Aes128Key::new(HEADER_KEY[16..].try_into().unwrap()),
        0,
        0x200,
        &mut hdr,
    );
    hdr.extend(body);
    hdr
}

/// A common ticket for `rights` whose title key is BODY_KEY wrapped with TITLEKEK
pub fn ticket(rights: [u8; 16]) -> Vec<u8> {
    let mut t = vec![0u8; 0x2C0];
    t[0..4].copy_from_slice(&0x10004u32.to_le_bytes());
    let mut k = BODY_KEY;
    Aes128Key::new(&TITLEKEK).encrypt_block_in_place(&mut k);
    t[0x140 + 0x40..0x140 + 0x50].copy_from_slice(&k);
    t[0x140 + 0x160..0x140 + 0x170].copy_from_slice(&rights);
    t
}

/// An NSP of named files, padded to at least 0x400 bytes as every real one is
pub fn nsp(files: &[(&str, &[u8])]) -> Vec<u8> {
    let mut v = pfs0(files, false);
    if v.len() < 0x400 {
        v.resize(0x400, 0);
    }
    v
}
