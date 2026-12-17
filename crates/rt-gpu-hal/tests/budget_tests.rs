// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// The GPU time budget: which pixel shaders a hang names, how their tiles grow, and their lines in the guard's file.

use rt_gpu_hal::budget::{
    PN_BUDGET_FIRST_TILES, PN_BUDGET_MAX_HANGS, PN_BUDGET_MAX_TILES, hang_keys, record,
};
use rt_gpu_hal::guard::GuardState;

#[test]
fn the_pass_after_the_breadcrumb_is_the_one_that_hung() {
    let noted = [
        (10, 0xa),
        (11, 0xb),
        (11, 0xc),
        (11, 0xb),
        (12, 0xd),
        (11, 0),
    ];
    assert_eq!(
        hang_keys(&noted, 10),
        vec![0xb, 0xc],
        "pass 11's shaders, each once, no zero key"
    );
    assert_eq!(
        hang_keys(&noted, 12),
        Vec::<u64>::new(),
        "nothing noted after the last finished pass"
    );
    assert_eq!(hang_keys(&[], 1), Vec::<u64>::new());
    // the breadcrumb holds the low 32 bits of the serial
    let high = [((7u64 << 32) | 5, 0xe), ((7u64 << 32) | 6, 0xf)];
    assert_eq!(hang_keys(&high, 5), vec![0xf]);
    let wrap = [(0xffff_ffff, 0x1), (0x1_0000_0000, 0x2)];
    assert_eq!(hang_keys(&wrap, 0xffff_fffe), vec![0x1]);
    assert_eq!(
        hang_keys(&wrap, 0xffff_ffff),
        vec![0x2],
        "across the 32-bit wrap"
    );
}

#[test]
fn a_key_that_hangs_again_gets_four_times_the_tiles() {
    let mut s = GuardState::default();
    record(&mut s, &[0xbff3_59bd_a0d1_59d1]);
    assert_eq!(
        s.hangs,
        vec![(0xbff3_59bd_a0d1_59d1, PN_BUDGET_FIRST_TILES)]
    );
    for _ in 0..10 {
        record(&mut s, &[0xbff3_59bd_a0d1_59d1]);
    }
    assert_eq!(s.hangs[0].1, PN_BUDGET_MAX_TILES);
    record(&mut s, &(1..100).collect::<Vec<u64>>());
    assert_eq!(s.hangs.len(), PN_BUDGET_MAX_HANGS);
}

#[test]
fn hang_lines_read_back() {
    let mut s = GuardState::default();
    record(&mut s, &[0xbff3_59bd_a0d1_59d1, 0x1]);
    let text = s.render();
    assert!(text.contains("hang bff359bda0d159d1 tiles=4"), "{text}");
    assert_eq!(GuardState::parse(&text), s);
    let odd = GuardState::parse(
        "pn-guard 1\nhang zz tiles=4\nhang 12\nhang 13 tiles=9999\nhang 14 tiles=1\n",
    );
    assert_eq!(
        odd.hangs,
        vec![(0x13, PN_BUDGET_MAX_TILES), (0x14, PN_BUDGET_FIRST_TILES)],
        "bad lines dropped, tiles clamped"
    );
}
