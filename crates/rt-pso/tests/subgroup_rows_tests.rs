// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// subgroup_rows: the NumSubgroups / SubgroupId built-ins before the first function, and malformed modules.

use rt_pso::subgroup_rows;

#[test]
fn subgroup_rows_sees_num_subgroups_and_subgroup_id_before_the_functions() {
    let head = [0x0723_0203u32, 0x0001_0300, 0, 20, 0];
    let with = |bi: u32, after_fn: bool| {
        let mut w = head.to_vec();
        let deco = [(4 << 16) | 71, 9, 11, bi];
        let func = [(5 << 16) | 54, 2, 1, 0, 3];
        if after_fn {
            w.extend(func);
            w.extend(deco);
        } else {
            w.extend(deco);
            w.extend(func);
        }
        w
    };
    assert!(subgroup_rows(&with(38, false)));
    assert!(subgroup_rows(&with(40, false)));
    assert!(!subgroup_rows(&with(41, false)), "the lane id is no row");
    assert!(
        !subgroup_rows(&with(38, true)),
        "decorations after a function are not read"
    );
    assert!(!subgroup_rows(&[1, 2, 3]));
    let mut cut = with(38, false);
    cut[5] = 71; // a zero-length instruction ahead of the decoration
    assert!(
        !subgroup_rows(&cut),
        "a malformed instruction stops the walk"
    );
    let mut long = head.to_vec();
    long.extend([(9 << 16) | 71, 9, 11, 38]); // longer than the module
    assert!(!subgroup_rows(&long));
}
