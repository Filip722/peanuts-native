// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// The C ABI answers like the plan and safely on null pointers, and the checked-in header matches cbindgen.

use core::ffi::c_void;
use std::path::{Path, PathBuf};
use std::process::Command;

use rt_texture::format::vk;
use rt_texture::*;

unsafe extern "C" fn all(_: *mut c_void, _: i32) -> u32 {
    u32::MAX
}

unsafe extern "C" fn count(ctx: *mut c_void, _: i32) -> u32 {
    unsafe { *(ctx as *mut u32) += 1 };
    0
}

#[test]
fn the_abi_answers_like_the_plan() {
    let mut p = PnFormatPlan {
        vk: 7,
        ..Default::default()
    };
    assert!(unsafe { pn_tex_format_plan(0x4E, false, Some(all), core::ptr::null_mut(), &mut p) });
    assert_eq!(p, plan(0x4E, false, |_| u32::MAX).unwrap());
    let mut n = 0u32;
    assert!(!unsafe {
        pn_tex_format_plan(
            0x25,
            false,
            Some(count),
            (&mut n as *mut u32).cast(),
            &mut p,
        )
    });
    assert_eq!(
        (p.vk, p.bpb),
        (vk::R8G8B8A8_UNORM, 0),
        "no plan: the format the device cannot use, nothing else"
    );
    assert!(n > 0);
    assert!(!unsafe { pn_tex_format_plan(0x25, false, None, core::ptr::null_mut(), &mut p) });
    assert_eq!(p, PnFormatPlan::default());
    assert!(!unsafe {
        pn_tex_format_plan(
            0x25,
            false,
            Some(all),
            core::ptr::null_mut(),
            core::ptr::null_mut(),
        )
    });
}

#[test]
fn the_plan_has_the_c_layout() {
    assert_eq!(core::mem::size_of::<PnFormatPlan>(), 16);
    assert_eq!(core::mem::offset_of!(PnFormatPlan, kind), 8);
    assert_eq!(core::mem::offset_of!(PnFormatPlan, decode), 13);
}

fn find_cbindgen() -> Option<PathBuf> {
    if let Ok(p) = std::env::var("CBINDGEN") {
        let pb = PathBuf::from(p);
        if pb.is_file() {
            return Some(pb);
        }
    }
    let exe = if cfg!(windows) {
        "cbindgen.exe"
    } else {
        "cbindgen"
    };
    if let Ok(path_var) = std::env::var("PATH") {
        for dir in std::env::split_paths(&path_var) {
            let cand = dir.join(exe);
            if cand.is_file() {
                return Some(cand);
            }
        }
    }
    for home_var in ["CARGO_HOME", "USERPROFILE", "HOME"] {
        if let Ok(base) = std::env::var(home_var) {
            let cand = if home_var == "CARGO_HOME" {
                Path::new(&base).join("bin").join(exe)
            } else {
                Path::new(&base).join(".cargo").join("bin").join(exe)
            };
            if cand.is_file() {
                return Some(cand);
            }
        }
    }
    None
}

#[test]
fn checked_in_header_matches_cbindgen() {
    let crate_dir = Path::new(env!("CARGO_MANIFEST_DIR"));
    let repo_root = crate_dir
        .parent()
        .and_then(|p| p.parent())
        .expect("crates/rt-texture lives two levels below the repo root");
    let header_path = repo_root
        .join("engine")
        .join("include")
        .join("pn_texture.h");
    assert!(
        header_path.is_file(),
        "missing checked-in header at {}",
        header_path.display()
    );
    let Some(cbindgen_bin) = find_cbindgen() else {
        if std::env::var("CI").is_ok() {
            panic!("cbindgen binary must be installed in CI to verify header parity");
        }
        eprintln!("skipping checked_in_header_matches_cbindgen: cbindgen not found locally");
        return;
    };
    let output = Command::new(cbindgen_bin)
        .arg("--config")
        .arg(crate_dir.join("cbindgen.toml"))
        .arg("--crate")
        .arg("rt-texture")
        .arg(crate_dir)
        .output()
        .expect("run cbindgen");
    assert!(
        output.status.success(),
        "cbindgen failed: {}",
        String::from_utf8_lossy(&output.stderr)
    );
    let fresh = String::from_utf8(output.stdout).expect("cbindgen output is UTF-8");
    let checked_in = std::fs::read_to_string(&header_path).expect("read the checked-in header");
    assert_eq!(
        fresh.replace("\r\n", "\n"),
        checked_in.replace("\r\n", "\n"),
        "engine/include/pn_texture.h is stale: regenerate it with cbindgen"
    );
}
