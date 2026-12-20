// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
use rt_pso::clip_dist::{
    PN_PSO_CLIP_CAP, PN_PSO_CLIP_STANDALONE, PN_PSO_CLIP_STRUCT_MEMBER, clip_dist_scan,
    lower_clip_dist_fragment, lower_clip_dist_vertex,
};

const SPV_MAGIC: u32 = 0x0723_0203;
const OP_CAPABILITY: u32 = 17;
const OP_ENTRY_POINT: u32 = 15;
const OP_TYPE_VOID: u32 = 19;
const OP_TYPE_FLOAT: u32 = 22;
const OP_TYPE_INT: u32 = 21;
const OP_TYPE_ARRAY: u32 = 28;
const OP_TYPE_STRUCT: u32 = 30;
const OP_TYPE_POINTER: u32 = 32;
const OP_TYPE_FUNCTION: u32 = 33;
const OP_CONSTANT: u32 = 43;
const OP_FUNCTION: u32 = 54;
const OP_FUNCTION_END: u32 = 56;
const OP_VARIABLE: u32 = 59;
const OP_LOAD: u32 = 61;
const OP_STORE: u32 = 62;
const OP_ACCESS_CHAIN: u32 = 65;
const OP_DECORATE: u32 = 71;
const OP_MEMBER_DECORATE: u32 = 72;
const OP_F_ORD_LESS_THAN: u32 = 184;
const OP_SELECTION_MERGE: u32 = 247;
const OP_LABEL: u32 = 248;
const OP_BRANCH_CONDITIONAL: u32 = 250;
const OP_KILL: u32 = 252;
const OP_RETURN: u32 = 253;

fn ins(op: u32, operands: &[u32]) -> Vec<u32> {
    let len = operands.len() + 1;
    let mut v = vec![((len as u32) << 16) | op];
    v.extend_from_slice(operands);
    v
}

fn mod_with(bound: u32, body: &[Vec<u32>]) -> Vec<u32> {
    let mut out = vec![SPV_MAGIC, 0x0001_0300, 0, bound, 0];
    for b in body {
        out.extend_from_slice(b);
    }
    out
}

fn has_op(w: &[u32], want: u32) -> bool {
    let mut i = 5;
    while i < w.len() {
        let len = (w[i] >> 16) as usize;
        if w[i] & 0xffff == want {
            return true;
        }
        i += len;
    }
    false
}

fn has_cap(w: &[u32], cap: u32) -> bool {
    let mut i = 5;
    while i < w.len() {
        let len = (w[i] >> 16) as usize;
        if w[i] & 0xffff == OP_CAPABILITY && len == 2 && w[i + 1] == cap {
            return true;
        }
        i += len;
    }
    false
}

#[test]
fn noop_when_clip_distance_absent() {
    let vs = mod_with(
        10,
        &[
            ins(OP_CAPABILITY, &[1]),
            ins(OP_ENTRY_POINT, &[0, 4, 0x6e69616d, 0]),
            ins(OP_TYPE_VOID, &[1]),
            ins(OP_TYPE_FUNCTION, &[2, 1]),
            ins(OP_FUNCTION, &[1, 4, 0, 2]),
            ins(OP_LABEL, &[5]),
            ins(OP_RETURN, &[]),
            ins(OP_FUNCTION_END, &[]),
        ],
    );
    assert_eq!(clip_dist_scan(&vs), 0);
    assert_eq!(lower_clip_dist_vertex(&vs, 7).unwrap(), None);
}

#[test]
fn lowers_standalone_clip_distance_output() {
    let vs = mod_with(
        20,
        &[
            ins(OP_CAPABILITY, &[1]),
            ins(OP_CAPABILITY, &[32]), // ClipDistance
            ins(OP_ENTRY_POINT, &[0, 4, 0x6e69616d, 0, 10]),
            ins(OP_DECORATE, &[10, 11, 3]), // BuiltIn ClipDistance
            ins(OP_DECORATE, &[11, 30, 0]), // Location 0 already used
            ins(OP_TYPE_VOID, &[1]),
            ins(OP_TYPE_FUNCTION, &[2, 1]),
            ins(OP_TYPE_FLOAT, &[3, 32]),
            ins(OP_TYPE_POINTER, &[6, 3, 3]),
            ins(OP_VARIABLE, &[6, 10, 3]),
            ins(OP_FUNCTION, &[1, 4, 0, 2]),
            ins(OP_LABEL, &[5]),
            ins(OP_RETURN, &[]),
            ins(OP_FUNCTION_END, &[]),
        ],
    );
    let scan = clip_dist_scan(&vs);
    assert_eq!(scan & 0xff, PN_PSO_CLIP_CAP | PN_PSO_CLIP_STANDALONE);
    assert_eq!(scan >> 8, 1); // Location 0 is taken -> suggest 1

    let out = lower_clip_dist_vertex(&vs, 1).unwrap().unwrap();
    assert!(!has_cap(&out, 32));
    assert_eq!(clip_dist_scan(&out), 0);
}

#[test]
fn lowers_trailing_gl_per_vertex_clip_distance_member() {
    let vs = mod_with(
        20,
        &[
            ins(OP_CAPABILITY, &[1]),
            ins(OP_CAPABILITY, &[32]), // ClipDistance
            ins(OP_ENTRY_POINT, &[0, 4, 0x6e69616d, 0, 12]),
            ins(OP_MEMBER_DECORATE, &[10, 0, 11, 0]), // Position
            ins(OP_MEMBER_DECORATE, &[10, 1, 11, 3]), // ClipDistance (trailing)
            ins(OP_TYPE_VOID, &[1]),
            ins(OP_TYPE_FUNCTION, &[2, 1]),
            ins(OP_TYPE_FLOAT, &[3, 32]),
            ins(OP_TYPE_INT, &[5, 32, 0]),
            ins(OP_CONSTANT, &[5, 6, 1]), // array len 1 / member idx 1
            ins(OP_CONSTANT, &[5, 7, 0]), // index 0
            ins(OP_CONSTANT, &[3, 8, 0]), // 0.0f
            ins(OP_TYPE_ARRAY, &[9, 3, 6]),
            ins(OP_TYPE_STRUCT, &[10, 3, 9]),
            ins(OP_TYPE_POINTER, &[11, 3, 10]),
            ins(OP_VARIABLE, &[11, 12, 3]),
            ins(OP_TYPE_POINTER, &[13, 3, 3]),
            ins(OP_FUNCTION, &[1, 4, 0, 2]),
            ins(OP_LABEL, &[14]),
            ins(OP_ACCESS_CHAIN, &[13, 15, 12, 6, 7]),
            ins(OP_STORE, &[15, 8]),
            ins(OP_RETURN, &[]),
            ins(OP_FUNCTION_END, &[]),
        ],
    );
    let scan = clip_dist_scan(&vs);
    assert_eq!(scan & 0xff, PN_PSO_CLIP_CAP | PN_PSO_CLIP_STRUCT_MEMBER);

    let out = lower_clip_dist_vertex(&vs, 4).unwrap().unwrap();
    assert!(!has_cap(&out, 32));
    assert_eq!(clip_dist_scan(&out), 0);
    assert!(has_op(&out, OP_LOAD));
    assert!(has_op(&out, OP_STORE));
    assert!(out[3] > vs[3]);
}

#[test]
fn lowers_fragment_with_kill_on_negative_clip_distance() {
    let fs = mod_with(
        10,
        &[
            ins(OP_CAPABILITY, &[1]),
            ins(OP_ENTRY_POINT, &[4, 4, 0x6e69616d, 0]),
            ins(OP_TYPE_VOID, &[1]),
            ins(OP_TYPE_FUNCTION, &[2, 1]),
            ins(OP_FUNCTION, &[1, 4, 0, 2]),
            ins(OP_LABEL, &[5]),
            ins(OP_RETURN, &[]),
            ins(OP_FUNCTION_END, &[]),
        ],
    );
    let out = lower_clip_dist_fragment(&fs, 4).unwrap().unwrap();
    assert!(has_op(&out, OP_LOAD));
    assert!(has_op(&out, OP_F_ORD_LESS_THAN));
    assert!(has_op(&out, OP_SELECTION_MERGE));
    assert!(has_op(&out, OP_BRANCH_CONDITIONAL));
    assert!(has_op(&out, OP_KILL));
    assert!(out[3] > fs[3]);
}
