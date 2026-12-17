// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// The shadow wrappers with stand-ins for the C functions: mode 0 passes the C result through, mode 1 compares and
// counts a difference, mode 2 returns the Rust result in memory `free` releases. One test: the counts are global.

use core::ffi::{c_char, c_int, c_void};
use rt_pso::{
    pn_pso_sh_dual_src, pn_pso_sh_fout_comps, pn_pso_sh_has_cap, pn_pso_sh_pfb,
    pn_pso_sh_precise_depth, pn_pso_sh_spec_freeze, pn_pso_sh_subgroup_rows, pn_pso_sh_vin_retype,
    pn_pso_shadow_line,
};

unsafe extern "C" {
    fn malloc(size: usize) -> *mut c_void;
    fn free(p: *mut c_void);
}

fn ins(op: u32, a: &[u32]) -> Vec<u32> {
    let mut v = vec![((a.len() as u32 + 1) << 16) | op];
    v.extend_from_slice(a);
    v
}

/// A compute module with a bool spec constant (SpecId 0) and a lane built-in: spec_freeze rewrites it.
fn freezable() -> Vec<u32> {
    let mut w = vec![0x0723_0203, 0x0001_0300, 0, 16, 0];
    for x in [
        ins(17, &[1]),
        ins(14, &[0, 1]),
        ins(71, &[10, 1, 0]),
        ins(71, &[12, 11, 41]),
        ins(20, &[4]),
        ins(49, &[4, 10]),
        ins(253, &[]),
    ] {
        w.extend(x);
    }
    w
}

/// `words` in `malloc`'d memory, as a C function returns it.
fn c_alloc(words: &[u32], out_nw: *mut usize) -> *mut u32 {
    // SAFETY: plain allocation of the words' size, filled below.
    let p = unsafe { malloc(words.len() * 4) }.cast::<u32>();
    // SAFETY: `p` has room for the words; `out_nw` is the caller's.
    unsafe {
        core::ptr::copy_nonoverlapping(words.as_ptr(), p, words.len());
        *out_nw = words.len();
    }
    p
}

/// Stand-in for vka_spv_spec_freeze that agrees with Rust.
unsafe extern "C" fn c_freeze_ok(
    w: *const u32,
    nw: usize,
    id: u32,
    v: u32,
    out_nw: *mut usize,
) -> *mut u32 {
    // SAFETY: the shadow passes the module it was given.
    let words = unsafe { core::slice::from_raw_parts(w, nw) };
    match rt_pso::spec_freeze(words, id, v) {
        Some(o) => c_alloc(&o, out_nw),
        None => core::ptr::null_mut(),
    }
}

/// Stand-in that rewrites but writes one word wrong.
unsafe extern "C" fn c_freeze_off(
    w: *const u32,
    nw: usize,
    id: u32,
    v: u32,
    out_nw: *mut usize,
) -> *mut u32 {
    // SAFETY: as above.
    let words = unsafe { core::slice::from_raw_parts(w, nw) };
    let mut o = rt_pso::spec_freeze(words, id, v).unwrap();
    o[1] ^= 1;
    c_alloc(&o, out_nw)
}

/// Stand-in for vka_spv_dual_src that refuses with Rust's text.
unsafe extern "C" fn c_dual_refuse(
    _w: *const u32,
    _nw: usize,
    _out_nw: *mut usize,
    err: *mut c_char,
    errn: usize,
) -> *mut u32 {
    let t = b"not SPIR-V\0";
    // SAFETY: the shadow passes its caller's buffer of `errn` bytes.
    unsafe { core::ptr::copy_nonoverlapping(t.as_ptr(), err.cast::<u8>(), t.len().min(errn)) };
    core::ptr::null_mut()
}

/// Stand-in for vka_spv_fout_comps: the Rust function through its C ABI.
unsafe extern "C" fn c_comps(w: *const u32, nw: usize, comp: *mut u8) -> c_int {
    // SAFETY: the shadow passes its caller's arguments.
    unsafe { rt_pso::pn_pso_fout_comps(w, nw, comp) }
}

/// Stand-in for vka_spv_precise_depth with nothing to do.
unsafe extern "C" fn c_depth_none(_w: *const u32, _nw: usize, _out_nw: *mut usize) -> *mut u32 {
    core::ptr::null_mut()
}

/// Stand-in for vka_spv_vin_retype that refuses with Rust's text for a non-module.
unsafe extern "C" fn c_vin_refuse(
    _w: *const u32,
    _nw: usize,
    _u: u32,
    _s: u32,
    _out_nw: *mut usize,
    err: *mut c_char,
    errn: usize,
) -> *mut u32 {
    let t = b"not SPIR-V\0";
    // SAFETY: the shadow passes its caller's buffer of `errn` bytes.
    unsafe { core::ptr::copy_nonoverlapping(t.as_ptr(), err.cast::<u8>(), t.len().min(errn)) };
    core::ptr::null_mut()
}

/// Stand-in for vka_spv_subgroup_rows that says yes to everything.
unsafe extern "C" fn c_rows_yes(_w: *const u32, _nw: usize) -> c_int {
    1
}

/// Stand-in for vka_spv_has_cap that says yes to everything.
unsafe extern "C" fn c_cap_yes(_w: *const u32, _nw: usize, _cap: u32) -> c_int {
    1
}

/// Stand-in for vka_spv_pool_fb: no pool read (NULL, empty error), as the C says for a module without one.
unsafe extern "C" fn c_pfb_none(
    _w: *const u32,
    _nw: usize,
    _set: u32,
    _tb: u32,
    _fs: u32,
    _fb: u32,
    _fl: u32,
    _al: u32,
    _on: *mut usize,
    sites: *mut c_int,
    early: *mut c_int,
    err: *mut std::ffi::c_char,
    errn: usize,
) -> *mut u32 {
    // SAFETY: the wrapper's own pointers.
    unsafe {
        *sites = 0;
        *early = 0;
        if errn > 0 {
            *err = 0;
        }
    }
    core::ptr::null_mut()
}

fn line() -> String {
    let mut b = [0 as c_char; 512];
    // SAFETY: a 512-byte buffer.
    unsafe { pn_pso_shadow_line(b.as_mut_ptr(), b.len()) };
    // SAFETY: NUL-terminated by the call.
    unsafe { core::ffi::CStr::from_ptr(b.as_ptr()) }
        .to_str()
        .unwrap()
        .to_owned()
}

#[test]
fn modes_pass_through_compare_and_replace() {
    let m = freezable();
    let want = rt_pso::spec_freeze(&m, 0, 1).expect("the module is rewritten");
    let mut n = 0usize;
    // SAFETY: valid module and length slot; the C stand-ins return malloc'd memory.
    unsafe {
        let p = pn_pso_sh_spec_freeze(c_freeze_off, m.as_ptr(), m.len(), 0, 1, &mut n, 0 as c_int);
        assert_eq!(
            core::slice::from_raw_parts(p, n)[1],
            want[1] ^ 1,
            "mode 0: the C result as it is"
        );
        free(p.cast());
        assert_eq!(line(), "", "mode 0 compares nothing");

        let p = pn_pso_sh_spec_freeze(c_freeze_ok, m.as_ptr(), m.len(), 0, 1, &mut n, 1);
        free(p.cast());
        let p = pn_pso_sh_spec_freeze(c_freeze_off, m.as_ptr(), m.len(), 0, 1, &mut n, 1);
        assert_eq!(
            core::slice::from_raw_parts(p, n)[1],
            want[1] ^ 1,
            "mode 1: still the C result"
        );
        free(p.cast());
        let (mut err, mut dn) = ([0 as c_char; 64], 0usize);
        let p = pn_pso_sh_dual_src(
            c_dual_refuse,
            [0u32; 2].as_ptr(),
            2,
            &mut dn,
            err.as_mut_ptr(),
            64,
            1,
        );
        assert!(p.is_null());

        let p = pn_pso_sh_spec_freeze(c_freeze_off, m.as_ptr(), m.len(), 0, 1, &mut n, 2);
        assert_eq!(
            core::slice::from_raw_parts(p, n),
            want.as_slice(),
            "mode 2: the Rust result"
        );
        free(p.cast());
        let p = pn_pso_sh_dual_src(
            c_dual_refuse,
            [0u32; 2].as_ptr(),
            2,
            &mut dn,
            err.as_mut_ptr(),
            64,
            2,
        );
        assert!(p.is_null());
        assert_eq!(
            core::ffi::CStr::from_ptr(err.as_ptr()).to_str().unwrap(),
            "not SPIR-V",
            "mode 2: Rust's reason"
        );

        let mut comp = [0u8; 8];
        assert_eq!(
            pn_pso_sh_fout_comps(c_comps, m.as_ptr(), m.len(), comp.as_mut_ptr(), 1),
            0
        );
        assert!(pn_pso_sh_precise_depth(c_depth_none, m.as_ptr(), m.len(), &mut n, 1).is_null());
        assert_eq!(
            pn_pso_sh_subgroup_rows(c_rows_yes, m.as_ptr(), m.len(), 1),
            1,
            "mode 1: still the C answer"
        );
        assert_eq!(
            pn_pso_sh_subgroup_rows(c_rows_yes, m.as_ptr(), m.len(), 2),
            0,
            "mode 2: Rust's answer"
        );
        assert_eq!(
            pn_pso_sh_has_cap(c_cap_yes, m.as_ptr(), m.len(), 57, 1),
            1,
            "mode 1: still the C answer"
        );
        assert_eq!(
            pn_pso_sh_has_cap(c_cap_yes, m.as_ptr(), m.len(), 57, 2),
            0,
            "mode 2: Rust's answer"
        );
        let (mut on, mut ps, mut pe) = (0usize, 9, 9);
        let mut pfb_err = [1 as c_char; 16];
        let o = pn_pso_sh_pfb(
            c_pfb_none,
            1,
            m.as_ptr(),
            m.len(),
            1,
            0,
            2,
            0,
            2,
            1,
            &mut on,
            &mut ps,
            &mut pe,
            pfb_err.as_mut_ptr(),
            16,
        );
        assert!(
            o.is_null() && ps == 0 && pe == 0 && pfb_err[0] == 0,
            "mode 1, no pool read: the C answer, and the same in Rust"
        );
        let o = pn_pso_sh_pfb(
            c_pfb_none,
            2,
            m.as_ptr(),
            m.len(),
            1,
            0,
            2,
            0,
            2,
            1,
            &mut on,
            std::ptr::null_mut(),
            std::ptr::null_mut(),
            pfb_err.as_mut_ptr(),
            16,
        );
        assert!(
            o.is_null(),
            "mode 2: Rust's answer, sites and early may be null"
        );
        let p = pn_pso_sh_vin_retype(
            c_vin_refuse,
            [0u32; 2].as_ptr(),
            2,
            1,
            0,
            &mut n,
            err.as_mut_ptr(),
            64,
            1,
        );
        assert!(p.is_null());
    }
    assert_eq!(
        line(),
        "; shader rewrites compared with Rust (DM_VK_SPV_RT=1): 9, 3 differ (spec_freeze 1 of 2) (subgroup_rows 1 of 1) (has_cap 1 of 1) [spec_freeze 2, dual_src 1, fout_comps 1, precise_depth 1, vin_retype 1, subgroup_rows 1, has_cap 1, pool_fb 1]; 1 shader module rewrite(s) made in Rust (DM_VK_SPV_RT=2)"
    );
}
