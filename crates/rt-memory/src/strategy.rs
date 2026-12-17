// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! How the GPU sees guest memory on this device, chosen from what the startup probes found
//! (`vka_dev.c` device setup and the HAL's `mem_strategy`), not from the driver's name.

/// The probes' results at device setup. The flags are C `bool` (0 or 1 only).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PnMemProbe {
    /// `DM_VK_FORCE_SHADOW`: shadow buffers whatever the device offers.
    pub force_shadow: bool,
    /// A placed map at a reserved address worked (advertised or not).
    pub placed_ok: bool,
    /// The driver's own exportable memory fd mapped over a test range, both ways coherent.
    pub fd_ok: bool,
    /// The HAL prefers the exported fd over placed maps (Qualcomm's driver).
    pub prefer_fd: bool,
    /// The AHardwareBuffer alias is wanted (`DM_VK_AHB_ALIAS`, else the HAL's `ahb_alias`) and the
    /// device has both extensions it needs.
    pub ahb_wanted: bool,
    /// The AHardwareBuffer alias probe passed (fixed map, mprotect, the GPU and the CPU seeing each
    /// other's writes through it).
    pub ahb_ok: bool,
}

/// The strategy. `AhbAlias` runs on the exported alias path with AHardwareBuffers as its memory
/// (the HAL reports it as `ExportedAlias`).
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PnMemChoice {
    PlacedMap = 0,
    ExportedAlias = 1,
    ShadowBufferPool = 2,
    AhbAlias = 3,
}

/// Whether the AHardwareBuffer probe should run at all: only when it is wanted and nothing better
/// is there, and never under `force_shadow` (whose pools are shadow buffers anyway).
pub fn ahb_probe_due(p: &PnMemProbe) -> bool {
    p.ahb_wanted && !p.force_shadow && !p.placed_ok && !p.fd_ok
}

pub fn choose(p: &PnMemProbe) -> PnMemChoice {
    if p.force_shadow {
        PnMemChoice::ShadowBufferPool
    } else if p.prefer_fd && p.fd_ok {
        PnMemChoice::ExportedAlias
    } else if p.placed_ok {
        PnMemChoice::PlacedMap
    } else if p.fd_ok {
        PnMemChoice::ExportedAlias
    } else if ahb_probe_due(p) && p.ahb_ok {
        PnMemChoice::AhbAlias
    } else {
        PnMemChoice::ShadowBufferPool
    }
}
