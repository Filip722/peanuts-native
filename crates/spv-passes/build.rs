// Peanuts Native — Rust SPIR-V Post-Passes
// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx

//! `spvn_source()`: the SHA-256 of `src/*.rs` (by file name: name, NUL, bytes, NUL), which
//! `packer/vk_android_spvn.py` holds as `RUST_SOURCE`, so a library built from other sources is
//! not used and a change of these passes moves the shader chain digest. Only the flat `src/` is
//! hashed (as the Python does): a submodule folder would need both sides changed.

use sha2::{Digest, Sha256};
use std::fs;
use std::path::Path;

fn main() {
    let src = Path::new("src");
    println!("cargo:rerun-if-changed=src");
    let mut files: Vec<_> = fs::read_dir(src)
        .expect("src")
        .map(|e| e.expect("src entry").path())
        .filter(|p| p.extension().is_some_and(|e| e == "rs"))
        .collect();
    files.sort();
    let mut h = Sha256::new();
    for f in &files {
        h.update(f.file_name().expect("name").to_string_lossy().as_bytes());
        h.update([0]);
        h.update(fs::read(f).expect("read"));
        h.update([0]);
    }
    let hex: String = h.finalize().iter().map(|b| format!("{b:02x}")).collect();
    println!("cargo:rustc-env=SPVN_RUST_SOURCE={hex}");
}
