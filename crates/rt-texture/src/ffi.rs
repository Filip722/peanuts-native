// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! The C ABI (`engine/include/pn_texture.h`).

use core::ffi::c_void;
use std::panic::{AssertUnwindSafe, catch_unwind};

use crate::format::{self, PnFormatPlan};

/// A device's optimal-tiling `VkFormatFeatureFlags` for a VkFormat.
pub type PnTexFeatsFn = Option<unsafe extern "C" fn(ctx: *mut c_void, vk_format: i32) -> u32>;

/// NVN format `nvn_format`'s plan (`format::plan`) to `*out`: true when it has one. False with
/// `out->vk` the VkFormat this device has no use for (the caller logs it), and false on a null
/// pointer or a panic. `feats(ctx, vk)` answers the device's features for a VkFormat.
///
/// # Safety
/// `out` is null or valid; `feats` may be called with `ctx` any number of times.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_tex_format_plan(
    nvn_format: i32,
    bcn_fallback: bool,
    feats: PnTexFeatsFn,
    ctx: *mut c_void,
    out: *mut PnFormatPlan,
) -> bool {
    // SAFETY: the caller passes null or a valid pointer.
    let Some(out) = (unsafe { out.as_mut() }) else {
        return false;
    };
    *out = PnFormatPlan::default();
    let Some(feats) = feats else {
        return false;
    };
    // SAFETY: the caller's callback, called with its own context.
    let r = catch_unwind(AssertUnwindSafe(|| {
        format::plan(nvn_format, bcn_fallback, |v| unsafe { feats(ctx, v) })
    }));
    match r {
        Ok(Ok(p)) => {
            *out = p;
            true
        }
        Ok(Err(v)) => {
            out.vk = v;
            false
        }
        Err(_) => false,
    }
}

/// The sRGB VkFormat viewing a UNORM one, itself when it has none (`format::srgb_twin`).
#[unsafe(no_mangle)]
pub extern "C" fn pn_tex_srgb_twin(vk_format: i32) -> i32 {
    format::srgb_twin(vk_format)
}

/// The UNORM VkFormat an sRGB one stores, itself otherwise (`format::raw_unorm_twin`).
#[unsafe(no_mangle)]
pub extern "C" fn pn_tex_raw_unorm_twin(vk_format: i32) -> i32 {
    format::raw_unorm_twin(vk_format)
}

/// Bytes per texel of an uncompressed colour VkFormat the textures use, else 0
/// (`format::texel_bytes`).
#[unsafe(no_mangle)]
pub extern "C" fn pn_tex_texel_bytes(vk_format: i32) -> u8 {
    format::texel_bytes(vk_format)
}
