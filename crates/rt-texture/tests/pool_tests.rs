// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// Texture pool reads: which modules report, on devices with and without
// vertexPipelineStoresAndAtomics, and under DM_VK_FORCE_NO_VSTORES.

use rt_texture::pool::{flags, vertex_reports};

const VTX: u32 = 1;
const EARLY: u32 = 2;

#[test]
fn vertex_modules_report_only_with_vertex_stores_and_without_the_simulation() {
    assert!(vertex_reports(true, false));
    assert!(
        !vertex_reports(false, false),
        "a device without them (Mali-G1)"
    );
    assert!(!vertex_reports(true, true), "the simulation");
    assert_eq!(flags(true, false, VTX, EARLY), VTX | EARLY);
    assert_eq!(
        flags(false, false, VTX, EARLY),
        EARLY,
        "pixel modules report, with early depth tests"
    );
    assert_eq!(flags(true, true, VTX, EARLY), EARLY);
}
