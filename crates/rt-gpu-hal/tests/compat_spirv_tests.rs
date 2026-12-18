// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// The fix table where the replay uses it: modules unpacked (`pn_compat_spirv`: DM_VK_SPV_OVERRIDE pairs and `spv_replace`
// rows by hash) and switch rows set only where the player did not (`pn_compat_apply_switches`). One test: the state is
// process-wide.

use rt_gpu_hal::compat::{
    pn_compat_apply_switches, pn_compat_enable, pn_compat_facts, pn_compat_line, pn_compat_load,
    pn_compat_overrides, pn_compat_spirv,
};
use std::ffi::{CStr, CString, c_char, c_void};
use std::path::Path;
use std::sync::Mutex;

unsafe extern "C" {
    fn malloc(n: usize) -> *mut c_void;
    fn free(p: *mut c_void);
}

const SAMPLE: &str = include_str!("../../../tests/fixtures/compat/sample/compat.tsv");
const NOISE: &[u8] = include_bytes!("../../../tests/fixtures/compat/sample/noise.spv");

/// A SPIR-V header with id bound `bound`: 20 bytes.
fn module(bound: u32) -> Vec<u8> {
    [0x0723_0203, 0x0001_0000, 0, bound, 0]
        .iter()
        .flat_map(|w: &u32| w.to_le_bytes())
        .collect()
}

/// Runs `pn_compat_spirv` on a `malloc` copy of `bytes`: whether it returned another buffer, and the bytes it holds.
fn spirv(bytes: &[u8]) -> (bool, Vec<u8>) {
    // SAFETY: a fresh buffer of `bytes.len()` bytes, handed over to `pn_compat_spirv`, the one it returns freed here.
    unsafe {
        let w = malloc(bytes.len()).cast::<u32>();
        std::ptr::copy_nonoverlapping(bytes.as_ptr(), w.cast::<u8>(), bytes.len());
        let mut n = bytes.len();
        let o = pn_compat_spirv(w, &mut n);
        let out = std::slice::from_raw_parts(o.cast::<u8>(), n).to_vec();
        free(o.cast());
        (o != w, out)
    }
}

fn cs(s: &str) -> CString {
    CString::new(s).unwrap()
}

fn overrides(spec: Option<&str>) {
    let s = spec.map(cs);
    // SAFETY: null or NUL-terminated.
    unsafe { pn_compat_overrides(s.as_ref().map_or(std::ptr::null(), |s| s.as_ptr())) }
}

fn line() -> Option<String> {
    let mut out = vec![0 as c_char; 256];
    // SAFETY: `out` writable for 256 bytes.
    let n = unsafe { pn_compat_line(out.as_mut_ptr(), out.len()) };
    // SAFETY: written NUL-terminated when n > 0.
    (n > 0).then(|| {
        unsafe { CStr::from_ptr(out.as_ptr()) }
            .to_string_lossy()
            .into_owned()
    })
}

/// What `set` was given; `get` finds only `DM_VK_PSO_SLOTS` (the player set it).
static SET: Mutex<Vec<(String, String)>> = Mutex::new(Vec::new());

unsafe extern "C" fn get(key: *const c_char) -> *const c_char {
    // SAFETY: NUL-terminated per pn_compat_apply_switches.
    let k = unsafe { CStr::from_ptr(key) }.to_string_lossy();
    if k == "DM_VK_PSO_SLOTS" {
        c"4".as_ptr()
    } else {
        std::ptr::null()
    }
}

unsafe extern "C" fn set(key: *const c_char, val: *const c_char) {
    // SAFETY: NUL-terminated per pn_compat_apply_switches.
    let (k, v) = unsafe { (CStr::from_ptr(key), CStr::from_ptr(val)) };
    SET.lock().unwrap().push((
        k.to_string_lossy().into_owned(),
        v.to_string_lossy().into_owned(),
    ));
}

#[test]
fn modules_and_switches_through_the_c_abi() {
    let (orig, patched, hashed) = (module(3), module(4), module(2));
    assert_eq!(
        spirv(&orig),
        (false, orig.clone()),
        "nothing to replace: the module as it was"
    );
    // SAFETY: a null buffer is returned as it is.
    assert!(unsafe { pn_compat_spirv(std::ptr::null_mut(), &mut 4) }.is_null());

    // DM_VK_SPV_OVERRIDE: paths without a drive letter (a ':' separates them), so the test works from its own folder
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join("compat-spirv");
    std::fs::create_dir_all(&dir).unwrap();
    std::env::set_current_dir(&dir).unwrap();
    std::fs::write("orig.spv", &orig).unwrap();
    std::fs::write("patched.spv", &patched).unwrap();
    overrides(Some(
        "no-colon,missing.spv:patched.spv,,orig.spv:patched.spv",
    ));
    assert_eq!(
        spirv(&orig),
        (true, patched.clone()),
        "the original's bytes"
    );
    assert_eq!(
        spirv(&orig[..16]),
        (false, orig[..16].to_vec()),
        "another size"
    );
    assert_eq!(
        spirv(&hashed),
        (false, hashed.clone()),
        "no row applies yet"
    );

    // spv_replace rows: by the SHA-256 of the module's bytes, the file read from the kit's folder
    let kit = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../tests/fixtures/compat/sample");
    let (t, f, d) = (cs(SAMPLE), cs("fixes"), cs(kit.to_str().unwrap()));
    // SAFETY: NUL-terminated strings.
    assert_eq!(
        unsafe { pn_compat_load(t.as_ptr(), f.as_ptr(), d.as_ptr()) },
        7
    );
    // SAFETY: null tag = the system driver. A Qualcomm device on driver ID 18: qcom-hash-only, turnip-one-slot and
    // every-device-chunk apply.
    unsafe { pn_compat_facts(0x5143, 0x1, 18, 0, std::ptr::null(), 0) };
    assert_eq!(
        spirv(&hashed),
        (true, NOISE.to_vec()),
        "replaced by its hash"
    );
    assert_eq!(spirv(&hashed), (true, NOISE.to_vec()), "the file is kept");
    assert_eq!(spirv(&patched), (false, patched.clone()));
    assert_eq!(
        spirv(&orig),
        (true, patched.clone()),
        "the pairs still apply"
    );

    // SAFETY: no skip list.
    unsafe { pn_compat_enable(false, std::ptr::null()) };
    assert_eq!(spirv(&hashed), (false, hashed.clone()), "DM_COMPAT=0");
    overrides(None);
    assert_eq!(
        spirv(&orig),
        (false, orig.clone()),
        "no pairs: the fast path"
    );
    // SAFETY: as above.
    unsafe { pn_compat_enable(true, std::ptr::null()) };
    assert_eq!(spirv(&hashed), (true, NOISE.to_vec()));

    // Switch rows: the player's DM_VK_PSO_SLOTS stays; DM_VK_CHUNK_PASS is set; once
    // SAFETY: the callbacks take and return NUL-terminated strings.
    assert_eq!(unsafe { pn_compat_apply_switches(Some(get), Some(set)) }, 1);
    assert_eq!(
        *SET.lock().unwrap(),
        [("DM_VK_CHUNK_PASS".to_string(), "100".to_string())]
    );
    // SAFETY: as above; null callbacks set nothing.
    assert_eq!(unsafe { pn_compat_apply_switches(Some(get), Some(set)) }, 0);
    assert_eq!(unsafe { pn_compat_apply_switches(None, Some(set)) }, 0);
    assert_eq!(SET.lock().unwrap().len(), 1, "each switch once");
    let mut lines = Vec::new();
    while let Some(l) = line() {
        lines.push(l);
    }
    assert!(
        lines.contains(
            &"compat turnip-one-slot: DM_VK_PSO_SLOTS left as the player set it".to_string()
        ),
        "{lines:?}"
    );
    assert_eq!(
        lines.iter().filter(|l| l.contains("left as")).count(),
        1,
        "{lines:?}"
    );
}
