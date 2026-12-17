// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! Textures for the Vulkan replay.
//!
//! - [`format`]: the format plan, one per NVN format and device: the Vulkan format an image is
//!   made in, the one it is viewed in, its block, and whether its blocks are decoded on the CPU.
//! - [`ffi`]: the C ABI (`engine/include/pn_texture.h`), asked once per NVN format.

pub mod ffi;
pub mod format;

pub use ffi::*;
pub use format::{PnFormatPlan, PnTexDecode, plan};
