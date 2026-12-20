// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! NVN vertex format to Vulkan `VkFormat` mapping (`vin_format` in `engine/gfx/vk_android/vka_draw.c`).
//! Matches `VROW[4][12]`, `VSCALED[4][2][2]`, and the packed-format branches verbatim.

const DMSH_VK_TYPE_FLOAT: i32 = 0;
const DMSH_VK_TYPE_SINT: i32 = 1;
const DMSH_VK_TYPE_UINT: i32 = 2;

const VK_FORMAT_UNDEFINED: u32 = 0;
const VK_FORMAT_B8G8R8A8_UNORM: u32 = 44;
const VK_FORMAT_A2B10G10R10_UNORM_PACK32: u32 = 64;
const VK_FORMAT_A2B10G10R10_SNORM_PACK32: u32 = 65;
const VK_FORMAT_R32_UINT: u32 = 98;
const VK_FORMAT_R32_SINT: u32 = 99;
const VK_FORMAT_B10G11R11_UFLOAT_PACK32: u32 = 122;

/// NVN vertex formats 0x01-0x30: four rows (1-4 components) of
/// `{UNORM8, SNORM8, UINT8, SINT8, FLOAT16, UNORM16, SNORM16, UINT16, SINT16, FLOAT32, UINT32, SINT32}`.
const VROW: [[u32; 12]; 4] = [
    [9, 10, 13, 14, 76, 70, 71, 74, 75, 100, 98, 99],
    [16, 17, 20, 21, 83, 77, 78, 81, 82, 103, 101, 102],
    [23, 24, 27, 28, 90, 84, 85, 88, 89, 106, 104, 105],
    [37, 38, 41, 42, 97, 91, 92, 95, 96, 109, 107, 108],
];

/// `[components][8 / 16 bits][unsigned / signed]`.
const VSCALED: [[[u32; 2]; 2]; 4] = [
    [[11, 12], [72, 73]],
    [[18, 19], [79, 80]],
    [[25, 26], [86, 87]],
    [[39, 40], [93, 94]],
];

/// `DMSH_VK_TYPE_*` of each `VROW` column.
const CLS: [i32; 12] = [0, 0, 2, 1, 0, 0, 0, 2, 1, 0, 2, 1];

/// Maps an NVN vertex format `fmt` for shader input class `want` (`DMSH_VK_TYPE_*`).
/// Returns `(vk_format, changed, retype, cvt)`.
pub fn vin_format(fmt: i32, want: i32, vin_scaled_cvt: bool, has_retype: bool) -> (u32, i32, i32, i32) {
    let mut changed = 0i32;
    let n: usize;
    let col: usize;

    if (0x01..=0x30).contains(&fmt) {
        n = ((fmt - 1) / 12 + 1) as usize;
        col = ((fmt - 1) % 12) as usize;
    } else if (0x51..=0x68).contains(&fmt) {
        let i = (fmt - 0x51) >> 1;
        let sg = (fmt - 0x51) & 1;
        let bits = 8 << (i % 3);
        n = (i / 3 + 1) as usize;
        col = if bits == 8 {
            (2 + sg) as usize
        } else if bits == 16 {
            (7 + sg) as usize
        } else {
            (10 + sg) as usize
        };
        if bits < 32 && want == DMSH_VK_TYPE_FLOAT && vin_scaled_cvt && has_retype {
            let retype = if sg != 0 {
                DMSH_VK_TYPE_SINT
            } else {
                DMSH_VK_TYPE_UINT
            };
            return (VROW[n - 1][col], 0, retype, 1);
        }
        if bits < 32 && want == DMSH_VK_TYPE_FLOAT {
            return (VSCALED[n - 1][usize::from(bits == 16)][sg as usize], 0, 0, 0);
        }
        changed = i32::from(want == DMSH_VK_TYPE_FLOAT);
        if want == DMSH_VK_TYPE_FLOAT {
            return (VROW[n - 1][col], changed, 0, 0);
        }
    } else {
        let p = match fmt {
            0x3D => VK_FORMAT_A2B10G10R10_UNORM_PACK32,
            0x69 => VK_FORMAT_A2B10G10R10_SNORM_PACK32,
            0x3F => VK_FORMAT_B10G11R11_UFLOAT_PACK32,
            0x9A => VK_FORMAT_B8G8R8A8_UNORM,
            _ => VK_FORMAT_UNDEFINED,
        };
        if p != VK_FORMAT_UNDEFINED && want != DMSH_VK_TYPE_FLOAT {
            let out = if want == DMSH_VK_TYPE_UINT {
                VK_FORMAT_R32_UINT
            } else {
                VK_FORMAT_R32_SINT
            };
            return (out, 1, 0, 0);
        }
        return (p, 0, 0, 0);
    }

    if CLS[col] == want {
        return (VROW[n - 1][col], changed, 0, 0);
    }
    if want == DMSH_VK_TYPE_FLOAT && has_retype {
        return (VROW[n - 1][col], changed, CLS[col], 0);
    }
    changed = 1;
    let bits = if col < 4 {
        8
    } else if col < 9 {
        16
    } else {
        32
    };
    let sg = matches!(col, 1 | 3 | 6 | 8 | 11);
    if want == DMSH_VK_TYPE_FLOAT {
        let out = if bits < 32 {
            VSCALED[n - 1][usize::from(bits == 16)][usize::from(sg)]
        } else {
            VROW[n - 1][9]
        };
        return (out, changed, 0, 0);
    }
    let base = if bits == 8 {
        2
    } else if bits == 16 {
        7
    } else {
        10
    };
    (
        VROW[n - 1][base + usize::from(want == DMSH_VK_TYPE_SINT)],
        changed,
        0,
        0,
    )
}

/// C ABI of [`vin_format`]: returns the numeric `VkFormat` value (`0` = `VK_FORMAT_UNDEFINED`).
///
/// # Safety
/// `changed`, `retype`, and `cvt` must each be null or point to a writable `i32`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_pso_vin_format(
    fmt: i32,
    want: i32,
    vin_scaled_cvt: bool,
    changed: *mut i32,
    retype: *mut i32,
    cvt: *mut i32,
) -> u32 {
    let (vk_fmt, out_changed, out_retype, out_cvt) =
        vin_format(fmt, want, vin_scaled_cvt, !retype.is_null());
    if !changed.is_null() {
        // SAFETY: writable per contract.
        unsafe { *changed = out_changed };
    }
    if !retype.is_null() {
        // SAFETY: writable per contract.
        unsafe { *retype = out_retype };
    }
    if !cvt.is_null() {
        // SAFETY: writable per contract.
        unsafe { *cvt = out_cvt };
    }
    vk_fmt
}
