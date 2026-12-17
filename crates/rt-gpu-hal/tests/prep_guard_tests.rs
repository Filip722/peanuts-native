// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// The preparing step's guard (the cases of engine/host/tests/t_android_psoguard.c before it moved here), and its files.

use rt_gpu_hal::prep_guard::{
    PN_PREP_SKIP_MAX, PN_PREP_SLOTS, absorb, pn_prep_open, pn_prep_skip, pn_prep_slot, read_skip,
};

const MAGIC: u64 = 0x3147_5050_5350_4e50;

fn inflight(magic: u64, slots: &[(usize, u64)]) -> Vec<u8> {
    let mut w = [0u64; 1 + PN_PREP_SLOTS];
    w[0] = magic;
    for &(i, h) in slots {
        w[1 + i] = h;
    }
    w.iter().flat_map(|x| x.to_ne_bytes()).collect()
}

#[test]
fn absorb_adds_programs_a_killed_run_was_in() {
    let mut list = Vec::new();
    assert_eq!(
        absorb(&inflight(MAGIC, &[]), &mut list),
        0,
        "a clean file leaves nothing out"
    );
    let two = inflight(MAGIC, &[(0, 0x5641), (3, 0xabc)]);
    assert_eq!(absorb(&two, &mut list), 2);
    assert!(list.contains(&0x5641) && list.contains(&0xabc) && !list.contains(&1));
    assert_eq!(
        absorb(&two, &mut list),
        0,
        "killed twice in it: not added twice"
    );
    assert_eq!(
        absorb(&inflight(0, &[(0, 7)]), &mut Vec::new()),
        0,
        "a file of another kind holds nothing"
    );
    assert_eq!(
        absorb(&two[..40], &mut Vec::new()),
        0,
        "a short file holds nothing"
    );
    let mut capped = Vec::new();
    for k in 1..100u64 {
        let slots: Vec<(usize, u64)> = (0..PN_PREP_SLOTS)
            .map(|i| (i, k * 100 + i as u64))
            .collect();
        absorb(&inflight(MAGIC, &slots), &mut capped);
    }
    assert_eq!(capped.len(), PN_PREP_SKIP_MAX);
}

#[test]
fn the_files_carry_over_to_the_next_start() {
    let d = std::env::temp_dir().join(format!("pn-prep-test-{}", std::process::id()));
    std::fs::create_dir_all(&d).unwrap();
    let base = d.join("parts.bin");
    let c = std::ffi::CString::new(base.to_str().unwrap()).unwrap();
    let open = |on: bool| {
        // SAFETY: a NUL-terminated path.
        let r = unsafe { pn_prep_open(c.as_ptr(), on) };
        // SAFETY: NUL-terminated, valid until this thread's next guard call.
        (
            r,
            unsafe { std::ffi::CStr::from_ptr(rt_gpu_hal::guard::pn_guard_line()) }
                .to_string_lossy()
                .into_owned(),
        )
    };
    assert!(!open(false).0, "off: nothing opened");
    assert!(!open(true).0, "a first start");
    assert!(!pn_prep_skip(0x5641));
    pn_prep_slot(2, 0x5641); // the run dies here
    pn_prep_slot(9, 0x1); // no such slot
    let (r, line) = open(true);
    assert!(r);
    assert!(
        line.contains("ended inside 1 program(s)") && line.contains("(1 left out in all)"),
        "{line}"
    );
    assert!(pn_prep_skip(0x5641) && !pn_prep_skip(0x1));
    assert_eq!(
        read_skip(&std::fs::read(d.join("parts.bin.skip")).unwrap()),
        vec![0x5641]
    );
    pn_prep_slot(2, 0x5641);
    pn_prep_slot(2, 0); // done
    assert!(!open(true).0, "a clean run adds nothing");
    assert!(pn_prep_skip(0x5641), "still left out");
    let _ = std::fs::remove_dir_all(&d);
}
