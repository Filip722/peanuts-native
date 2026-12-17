// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! Texture pool reads (`vka_tex.c` "Texture pool reads", `DM_VK_POOL_FB`): which of a module's
//! pool reads report the texture IDs they read. A vertex, tessellation or geometry module reports
//! only on a device with `vertexPipelineStoresAndAtomics`; without it (Mali-G1 with the system
//! driver) its reads report nothing, and a texture only it reads through the pool is not made.
//! `DM_VK_FORCE_NO_VSTORES` takes a device as one without, to test that case on others.

/// Whether vertex-pipeline modules report their pool reads, on a device with (`vstores`) or
/// without `vertexPipelineStoresAndAtomics`, under `force_no_vstores` (`DM_VK_FORCE_NO_VSTORES`).
pub fn vertex_reports(vstores: bool, force_no_vstores: bool) -> bool {
    vstores && !force_no_vstores
}

/// The pool-read rewrite's flags for a module (`vka_spv_pool_fb`): `vtx_bit` when vertex-pipeline
/// modules report, and `early_bit` always (pixel modules get early depth tests).
pub fn flags(vstores: bool, force_no_vstores: bool, vtx_bit: u32, early_bit: u32) -> u32 {
    (if vertex_reports(vstores, force_no_vstores) {
        vtx_bit
    } else {
        0
    }) | early_bit
}
