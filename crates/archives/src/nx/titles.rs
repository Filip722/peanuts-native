// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//
// The titles of a container, from the .cnmt in each meta NCA's PFS0 (nx_nca.c nx_container_titles): base, update or add-on, its version, and the
// NCA ids of its program, control and data contents for program index 0.

use super::container::{Container, Kind};
use super::keys::Keys;
use super::nca::{FS_PFS0, Nca};
use super::read_at::{u16le, u32le, u64le};
use super::{NxError, Result};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TitleKind {
    Base,
    Update,
    AddOn,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Title {
    pub title_id: u64,
    /// the application a base, update or add-on belongs to
    pub app_id: u64,
    pub kind: TitleKind,
    pub version: u32,
    /// NCA ids as hex ("" none)
    pub program: String,
    pub control: String,
    pub data: String,
}

fn hexid(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

/// The titles of a .cnmt's bytes; None for a system or delta meta, which is no title of the library
pub fn parse_cnmt(b: &[u8]) -> Option<Title> {
    if b.len() < 0x20 {
        return None;
    }
    let kind = match b[0xC] {
        0x80 => TitleKind::Base,
        0x81 => TitleKind::Update,
        0x82 => TitleKind::AddOn,
        _ => return None,
    };
    let (title_id, version, ext, cc) = (
        u64le(b, 0),
        u32le(b, 8),
        u16le(b, 0xE) as usize,
        u16le(b, 0x10) as usize,
    );
    let app_id = if kind == TitleKind::Base {
        title_id
    } else if ext >= 8 && b.len() >= 0x28 {
        u64le(b, 0x20)
    } else {
        0
    };
    let mut t = Title {
        title_id,
        app_id,
        kind,
        version,
        program: String::new(),
        control: String::new(),
        data: String::new(),
    };
    for k in 0..cc {
        let ro = 0x20 + ext + 0x38 * k;
        if ro + 0x38 > b.len() {
            break;
        }
        // a record: the content's SHA-256 (0x20), its NCA id (0x10), its size (6 bytes), its type, its program index
        let r = &b[ro..ro + 0x38];
        if kind != TitleKind::AddOn && r[0x37] != 0 {
            continue; // a multi-program application: a base's and an update's records of program index 0 (nx_program)
        }
        let slot = match r[0x36] {
            1 => &mut t.program,
            3 => &mut t.control,
            2 => &mut t.data,
            _ => continue,
        };
        if slot.is_empty() {
            *slot = hexid(&r[0x20..0x30]);
        }
    }
    Some(t)
}

/// The titles of every meta NCA of the container (a bare NCA is its own meta)
pub fn titles(c: &Container, keys: &Keys) -> Result<Vec<Title>> {
    let mut out = Vec::new();
    for e in &c.entries {
        if !(e.name.ends_with(".cnmt.nca") || c.kind == Kind::BareNca) {
            continue;
        }
        let m = match Nca::open(c, e, keys) {
            Ok(m) => m,
            Err(_) if c.kind == Kind::BareNca => continue,
            Err(err) => return Err(err),
        };
        if m.content_type != 1 {
            continue;
        }
        let Some(s) = m.find_section(FS_PFS0) else {
            return Err(NxError(format!(
                "{}: the meta NCA {} has no PFS0 section",
                c.path, e.name
            )));
        };
        let files = m.pfs0_files(s).map_err(|err| {
            if m.key_ok() {
                err
            } else {
                NxError(format!("{}: {}: {}", c.leaf(), e.name, m.key_why))
            }
        })?;
        let Some((_, off, size)) = files
            .iter()
            .find(|f| f.0.len() > 5 && f.0.ends_with(".cnmt"))
        else {
            return Err(NxError(format!("{}: no .cnmt in {}", c.path, e.name)));
        };
        if *size < 0x20 || *size > 1 << 20 {
            return Err(NxError(format!("{}: no .cnmt in {}", c.path, e.name)));
        }
        let mut b = vec![0u8; *size as usize];
        m.read(s, *off, &mut b)?;
        if let Some(t) = parse_cnmt(&b) {
            out.push(t);
        }
    }
    if out.is_empty() {
        return Err(NxError(format!(
            "{}: no title metadata (.cnmt.nca) found",
            c.path
        )));
    }
    Ok(out)
}

/// A .cnmt of a test dump: type, title id, version, the application id (update, add-on) and records (type, program index, NCA id)
#[cfg(test)]
pub(crate) fn cnmt(
    kind: u8,
    title_id: u64,
    version: u32,
    app_id: u64,
    records: &[(u8, u8, [u8; 16])],
) -> Vec<u8> {
    let mut b = vec![0u8; 0x20];
    b[0..8].copy_from_slice(&title_id.to_le_bytes());
    b[8..12].copy_from_slice(&version.to_le_bytes());
    b[0xC] = kind;
    b[0xE..0x10].copy_from_slice(&8u16.to_le_bytes());
    b[0x10..0x12].copy_from_slice(&(records.len() as u16).to_le_bytes());
    b.extend(app_id.to_le_bytes());
    for (t, idx, id) in records {
        let mut r = vec![0u8; 0x38];
        r[0x20..0x30].copy_from_slice(id);
        r[0x36] = *t;
        r[0x37] = *idx;
        b.extend(r);
    }
    b
}

#[cfg(test)]
mod tests {
    use super::super::testdump::{self, Sec};
    use super::*;
    use std::sync::Arc;

    #[test]
    fn cnmt_records() {
        let t = parse_cnmt(&cnmt(
            0x81,
            0x0100_AAAA_0000_B800,
            131072,
            0x0100_AAAA_0000_B000,
            &[
                (1, 1, [9; 16]),
                (1, 0, [1; 16]),
                (3, 0, [3; 16]),
                (1, 0, [7; 16]),
            ],
        ))
        .unwrap();
        assert_eq!(
            (t.kind, t.version, t.app_id),
            (TitleKind::Update, 131072, 0x0100_AAAA_0000_B000)
        );
        assert_eq!(
            t.program,
            "01".repeat(16),
            "program index 0's first program record"
        );
        assert_eq!(t.control, "03".repeat(16));
        assert_eq!(t.data, "");
        assert!(
            parse_cnmt(&cnmt(0x01, 1, 0, 0, &[])).is_none(),
            "a system title"
        );
        let a = parse_cnmt(&cnmt(
            0x82,
            0x0100_AAAA_0000_C001,
            0,
            0x0100_AAAA_0000_B000,
            &[(2, 5, [4; 16])],
        ))
        .unwrap();
        assert_eq!(
            (a.kind, a.data.as_str()),
            (TitleKind::AddOn, "04".repeat(16).as_str()),
            "an add-on's records whatever their index"
        );
    }

    #[test]
    fn titles_of_an_nsp() {
        let meta = super::super::container::pfs0(
            &[(
                "Application.cnmt",
                &cnmt(0x80, 0x0100_AAAA_0000_B000, 0, 0, &[(1, 0, [0xAA; 16])]),
            )],
            false,
        );
        let m = testdump::nca(
            1,
            0x0100_AAAA_0000_B000,
            [0; 16],
            &[Sec {
                fs_type: FS_PFS0,
                crypt_type: 3,
                data_off: 0,
                bytes: meta,
            }],
        );
        let c = Container::from_reader(
            "g.nsp".into(),
            Arc::new(testdump::nsp(&[(
                "0123456789abcdef0123456789abcdef.cnmt.nca",
                &m,
            )])),
            &testdump::keys(),
        )
        .unwrap();
        let ts = titles(&c, &testdump::keys()).unwrap();
        assert_eq!(ts.len(), 1);
        assert_eq!(
            (ts[0].kind, ts[0].title_id, ts[0].program.as_str()),
            (
                TitleKind::Base,
                0x0100_AAAA_0000_B000,
                "aa".repeat(16).as_str()
            )
        );
        let empty = Container::from_reader(
            "e.nsp".into(),
            Arc::new(testdump::nsp(&[("x.nca", b"x")])),
            &testdump::keys(),
        )
        .unwrap();
        assert_eq!(
            titles(&empty, &testdump::keys()).err().unwrap().0,
            "e.nsp: no title metadata (.cnmt.nca) found"
        );
    }
}
