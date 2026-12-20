// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
use rt_pso::pn_pso_vin_format;

const TYPE_FLOAT: i32 = 0;
const TYPE_SINT: i32 = 1;
const TYPE_UINT: i32 = 2;

const VROW: [[u32; 12]; 4] = [
    [9, 10, 13, 14, 76, 70, 71, 74, 75, 100, 98, 99],
    [16, 17, 20, 21, 83, 77, 78, 81, 82, 103, 101, 102],
    [23, 24, 27, 28, 90, 84, 85, 88, 89, 106, 104, 105],
    [37, 38, 41, 42, 97, 91, 92, 95, 96, 109, 107, 108],
];

const VSCALED: [[[u32; 2]; 2]; 4] = [
    [[11, 12], [72, 73]],
    [[18, 19], [79, 80]],
    [[25, 26], [86, 87]],
    [[39, 40], [93, 94]],
];

fn ref_vin_format(f: i32, want: i32, vin_scaled_cvt: bool, with_retype: bool) -> (u32, i32, i32, i32) {
    let mut changed = 0;
    let (n, col) = if (0x01..=0x30).contains(&f) {
        (((f - 1) / 12 + 1) as usize, ((f - 1) % 12) as usize)
    } else if (0x51..=0x68).contains(&f) {
        let i = (f - 0x51) >> 1;
        let sg = (f - 0x51) & 1;
        let bits = 8 << (i % 3);
        let n = (i / 3 + 1) as usize;
        let col = if bits == 8 {
            (2 + sg) as usize
        } else if bits == 16 {
            (7 + sg) as usize
        } else {
            (10 + sg) as usize
        };
        if bits < 32 && want == TYPE_FLOAT && vin_scaled_cvt && with_retype {
            return (VROW[n - 1][col], 0, if sg != 0 { TYPE_SINT } else { TYPE_UINT }, 1);
        }
        if bits < 32 && want == TYPE_FLOAT {
            return (VSCALED[n - 1][usize::from(bits == 16)][sg as usize], 0, 0, 0);
        }
        changed = i32::from(want == TYPE_FLOAT);
        if want == TYPE_FLOAT {
            return (VROW[n - 1][col], changed, 0, 0);
        }
        (n, col)
    } else {
        let p = match f {
            0x3D => 64,
            0x69 => 65,
            0x3F => 122,
            0x9A => 44,
            _ => 0,
        };
        if p != 0 && want != TYPE_FLOAT {
            return (if want == TYPE_UINT { 98 } else { 99 }, 1, 0, 0);
        }
        return (p, 0, 0, 0);
    };
    let cls: [i32; 12] = [0, 0, 2, 1, 0, 0, 0, 2, 1, 0, 2, 1];
    if cls[col] == want {
        return (VROW[n - 1][col], changed, 0, 0);
    }
    if want == TYPE_FLOAT && with_retype {
        return (VROW[n - 1][col], changed, cls[col], 0);
    }
    changed = 1;
    let bits = if col < 4 { 8 } else if col < 9 { 16 } else { 32 };
    let sg = matches!(col, 1 | 3 | 6 | 8 | 11);
    if want == TYPE_FLOAT {
        let fmt = if bits < 32 {
            VSCALED[n - 1][usize::from(bits == 16)][usize::from(sg)]
        } else {
            VROW[n - 1][9]
        };
        return (fmt, changed, 0, 0);
    }
    let base = if bits == 8 { 2 } else if bits == 16 { 7 } else { 10 };
    (VROW[n - 1][base + usize::from(want == TYPE_SINT)], changed, 0, 0)
}

#[test]
fn exhaustive_all_1536_combinations_match_c_table() {
    let mut checked = 0usize;
    for fmt in 0..=0xff {
        for want in 0..3 {
            for vin_scaled_cvt in [false, true] {
                let (mut ch, mut rt, mut cv) = (-1, -1, -1);
                // SAFETY: all output pointers are valid writable locals.
                let got = unsafe {
                    pn_pso_vin_format(fmt, want, vin_scaled_cvt, &mut ch, &mut rt, &mut cv)
                };
                assert_eq!(
                    (got, ch, rt, cv),
                    ref_vin_format(fmt, want, vin_scaled_cvt, true),
                    "mismatch for fmt={fmt:#x} want={want} vin_scaled_cvt={vin_scaled_cvt}"
                );
                checked += 1;
            }
        }
    }
    assert_eq!(checked, 1536);
}

#[test]
fn null_pointers_and_null_retype_match_c_semantics() {
    // Null changed/retype/cvt must not crash and null retype falls back to USCALED/SSCALED.
    // SAFETY: null pointers are explicitly permitted by the C ABI contract.
    assert_eq!(
        unsafe { pn_pso_vin_format(0x51, TYPE_FLOAT, true, std::ptr::null_mut(), std::ptr::null_mut(), std::ptr::null_mut()) },
        11 // VK_FORMAT_R8_USCALED
    );
    // Out-of-range formats map to VK_FORMAT_UNDEFINED (0).
    let (mut ch, mut rt, mut cv) = (9, 9, 9);
    // SAFETY: writable locals.
    assert_eq!(unsafe { pn_pso_vin_format(-1, TYPE_FLOAT, false, &mut ch, &mut rt, &mut cv) }, 0);
    assert_eq!((ch, rt, cv), (0, 0, 0));
    // SAFETY: writable locals.
    assert_eq!(unsafe { pn_pso_vin_format(0x100, TYPE_UINT, false, &mut ch, &mut rt, &mut cv) }, 0);
    assert_eq!((ch, rt, cv), (0, 0, 0));

    // Exhaustive null-retype parity across all 1,536 combinations.
    for fmt in 0..=0xff {
        for want in 0..3 {
            for vin_scaled_cvt in [false, true] {
                let (mut c, mut v) = (-1, -1);
                // SAFETY: writable locals; null retype permitted.
                let got = unsafe {
                    pn_pso_vin_format(fmt, want, vin_scaled_cvt, &mut c, std::ptr::null_mut(), &mut v)
                };
                let (eg, ec, _, ev) = ref_vin_format(fmt, want, vin_scaled_cvt, false);
                assert_eq!((got, c, v), (eg, ec, ev), "null retype mismatch fmt={fmt:#x} want={want} cvt={vin_scaled_cvt}");
            }
        }
    }

    // Invalid `want` values match C fallback behavior without panicking.
    for bad_want in [-1, 3, 99] {
        let (mut c, mut r, mut v) = (-1, -1, -1);
        // SAFETY: writable locals.
        let got = unsafe { pn_pso_vin_format(0x01, bad_want, false, &mut c, &mut r, &mut v) };
        assert_eq!((got, c, r, v), ref_vin_format(0x01, bad_want, false, true));
    }
}
