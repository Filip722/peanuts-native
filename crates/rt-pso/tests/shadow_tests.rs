// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// The shadow wrappers with stand-ins for the C functions: mode 0 passes the C result through, mode 1 compares and
// counts a difference, mode 2 returns the Rust result in memory `free` releases. One test: the counts are global.

use core::ffi::{c_char, c_int, c_void};
use rt_pso::{
    pn_pso_dual_src_alloc, pn_pso_sh_pfb, pn_pso_sh_precise_depth, pn_pso_sh_vin_retype,
    pn_pso_shadow_line, pn_pso_spec_freeze_alloc,
};

unsafe extern "C" {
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
        let (mut err, mut dn) = ([0 as c_char; 64], 0usize);
        let p = pn_pso_spec_freeze_alloc(m.as_ptr(), m.len(), 0, 1, &mut n);
        assert!(!p.is_null());
        assert_eq!(
            core::slice::from_raw_parts(p, n),
            want.as_slice(),
            "allocated module"
        );
        free(p.cast());
        let p = pn_pso_dual_src_alloc([0u32; 2].as_ptr(), 2, &mut dn, err.as_mut_ptr(), 64);
        assert!(p.is_null());
        assert_eq!(
            core::ffi::CStr::from_ptr(err.as_ptr()).to_str().unwrap(),
            "not SPIR-V",
            "dual-source refusal"
        );

        assert!(pn_pso_sh_precise_depth(c_depth_none, m.as_ptr(), m.len(), &mut n, 1).is_null());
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
        // The stand-in reports the wrong reason for a module without vertex inputs.
        for mode in [0, 1, 2] {
            err.fill(0);
            let p = pn_pso_sh_vin_retype(
                c_vin_refuse,
                m.as_ptr(),
                m.len(),
                1,
                0,
                &mut n,
                err.as_mut_ptr(),
                64,
                mode,
            );
            assert!(p.is_null());
            assert_eq!(
                core::ffi::CStr::from_ptr(err.as_ptr()).to_bytes() == b"not SPIR-V",
                mode != 2
            );
        }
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
        "; shader rewrites compared with Rust (DM_VK_SPV_RT=1): 4, 1 differ (vin_retype 1 of 2) [precise_depth 1, vin_retype 2, pool_fb 1]"
    );
}
