// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// A stop by the user inside the prewarm is no death (pn_guard_stop): its own test binary, since the stop is
// process-wide and lasts until the process ends.

use rt_gpu_hal::guard::{
    PN_GUARD_PREWARM as PW, pn_guard_enter, pn_guard_hold, pn_guard_open, pn_guard_prewarm_threads,
    pn_guard_stop,
};
use std::ffi::CString;

fn open(dir: &CString) -> bool {
    // SAFETY: NUL-terminated strings or null.
    unsafe {
        pn_guard_open(
            dir.as_ptr(),
            std::ptr::null(),
            0x13b5,
            0x1234,
            0x0a00_0000,
            std::ptr::null(),
            true,
        )
    }
}

#[test]
fn a_stop_inside_the_prewarm_is_no_death() {
    let d = std::env::temp_dir().join(format!("pn-guard-stop-{}", std::process::id()));
    std::fs::create_dir_all(&d).unwrap();
    let dir = CString::new(d.to_str().unwrap()).unwrap();
    let file = d.join("adapt-13b5-1234-0a000000.txt");
    assert!(!open(&dir), "a first start: no history");
    pn_guard_enter(PW);
    assert!(std::fs::read_to_string(&file).unwrap().contains("open 0"));

    pn_guard_stop();
    assert!(
        !std::fs::read_to_string(&file).unwrap().contains("open"),
        "the stop lifts the mark"
    );
    // the submission thread's hold and a later phase start set no mark again before the kill
    pn_guard_hold(true);
    pn_guard_hold(false);
    pn_guard_enter(PW);
    assert!(
        !std::fs::read_to_string(&file).unwrap().contains("open"),
        "the mark stays lifted"
    );

    // the next start (the kill came inside the prewarm) finds no death
    assert!(!open(&dir), "no death reported");
    assert_eq!(pn_guard_prewarm_threads(4), 4);
    let _ = std::fs::remove_dir_all(&d);
}
