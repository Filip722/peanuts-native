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

#[test]
fn lowers_standalone_float_array_to_scalar_output_copying_elem_zero() {
    let vs = mod_with(
        20,
        &[
            ins(OP_CAPABILITY, &[1]),
            ins(OP_CAPABILITY, &[32]), // ClipDistance
            ins(OP_ENTRY_POINT, &[0, 4, 0x6e69616d, 0, 12]),
            ins(OP_DECORATE, &[12, 11, 3]), // BuiltIn ClipDistance
            ins(OP_DECORATE, &[14, 30, 0]), // Location 0 already used
            ins(OP_TYPE_VOID, &[1]),
            ins(OP_TYPE_FUNCTION, &[2, 1]),
            ins(OP_TYPE_FLOAT, &[3, 32]),
            ins(OP_TYPE_INT, &[5, 32, 0]),
            ins(OP_CONSTANT, &[5, 6, 4]), // array len 4
            ins(OP_CONSTANT, &[5, 7, 0]), // index 0
            ins(OP_CONSTANT, &[3, 8, 0]), // 0.0f
            ins(OP_TYPE_ARRAY, &[9, 3, 6]),
            ins(OP_TYPE_POINTER, &[10, 3, 9]), // Output float[4]*
            ins(OP_TYPE_POINTER, &[11, 3, 3]), // Output float*
            ins(OP_VARIABLE, &[10, 12, 3]),    // standalone Output float[4]
            ins(OP_FUNCTION, &[1, 4, 0, 2]),
            ins(OP_LABEL, &[13]),
            ins(OP_ACCESS_CHAIN, &[11, 15, 12, 7]),
            ins(OP_STORE, &[15, 8]),
            ins(OP_RETURN, &[]),
            ins(OP_FUNCTION_END, &[]),
        ],
    );

    let out = lower_clip_dist_vertex(&vs, 3).unwrap().unwrap();
    assert!(!has_cap(&out, 32));
    assert_eq!(clip_dist_scan(&out), 0);
    assert!(out[3] > vs[3]);

    // Walk instructions to verify:
    // - new Output scalar float variable decorated with Location 3
    // - original var %12 became Private (storage class 6)
    // - entry point interface contains the new Output scalar var, not %12
    // - OpAccessChain into %12 uses a Private pointer type
    // - before OpReturn, element [0] is loaded from %12 and stored to the scalar Output var
    let mut loc3_var = None;
    let mut priv_var_12 = false;
    let mut priv_ptr_f32 = None;
    let mut out_ptr_f32 = vec![11u32];
    let mut ptr_to_sc = Vec::new();
    let mut ep_iface = Vec::new();
    let mut saw_ac_12_priv = false;
    let mut saw_load_before_ret = false;
    let mut saw_store_out_before_ret = false;
    let mut last_store_target = 0u32;

    let mut i = 5;
    while i < out.len() {
        let op = out[i] & 0xffff;
        let len = (out[i] >> 16) as usize;
        match op {
            OP_DECORATE if len >= 4 && out[i + 2] == 30 && out[i + 3] == 3 => {
                loc3_var = Some(out[i + 1]);
            }
            OP_TYPE_POINTER if len == 4 => {
                ptr_to_sc.push((out[i + 1], out[i + 2], out[i + 3]));
                if out[i + 2] == 6 && out[i + 3] == 3 {
                    priv_ptr_f32 = Some(out[i + 1]);
                }
                if out[i + 2] == 3 && out[i + 3] == 3 {
                    out_ptr_f32.push(out[i + 1]);
                }
            }
            OP_VARIABLE if len >= 4 && out[i + 2] == 12 => {
                priv_var_12 = out[i + 3] == 6;
            }
            OP_ENTRY_POINT if len >= 5 => {
                ep_iface.extend_from_slice(&out[i + 4..i + len]);
            }
            OP_ACCESS_CHAIN if len >= 5 && out[i + 3] == 12 => {
                if Some(out[i + 1]) == priv_ptr_f32 {
                    saw_ac_12_priv = true;
                }
            }
            OP_LOAD if len >= 4 => {
                saw_load_before_ret = true;
            }
            OP_STORE if len >= 3 => {
                last_store_target = out[i + 1];
            }
            OP_RETURN => {
                saw_store_out_before_ret = Some(last_store_target) == loc3_var;
            }
            _ => {}
        }
        i += len;
    }

    let loc3_var = loc3_var.expect("scalar Output variable decorated with Location 3");
    assert_ne!(loc3_var, 12);
    assert!(priv_var_12, "original array variable %12 must be Private");
    assert!(saw_ac_12_priv, "access chain into %12 must use Private float*");
    assert!(ep_iface.contains(&loc3_var), "entry point interface must include scalar Output");
    assert!(!ep_iface.contains(&12), "entry point interface must not include Private array %12");
    assert!(saw_load_before_ret, "must load element [0] before OpReturn");
    assert!(saw_store_out_before_ret, "must store element [0] to scalar Output before OpReturn");
    // Verify the scalar variable is actually an Output pointer to float (type %3).
    let mut loc3_is_out_scalar_f32 = false;
    let mut j = 5;
    while j < out.len() {
        let op = out[j] & 0xffff;
        let len = (out[j] >> 16) as usize;
        if op == OP_VARIABLE && len >= 4 && out[j + 2] == loc3_var {
            loc3_is_out_scalar_f32 =
                out[j + 3] == 3 && out_ptr_f32.contains(&out[j + 1]) && ptr_to_sc.contains(&(out[j + 1], 3, 3));
        }
        j += len;
    }
    assert!(loc3_is_out_scalar_f32, "new Location 3 variable must be Output float");
}

#[test]
fn standalone_array_copy_object_zero_index_strips_decos_and_preserves_init() {
    let vs = mod_with(
        30,
        &[
            ins(OP_CAPABILITY, &[1]),
            ins(OP_CAPABILITY, &[32]), // ClipDistance
            ins(OP_ENTRY_POINT, &[0, 4, 0x6e69616d, 0, 12]),
            ins(OP_DECORATE, &[12, 11, 3]), // BuiltIn ClipDistance
            ins(OP_DECORATE, &[12, 18]),    // Invariant (forbidden on Private)
            ins(OP_DECORATE, &[12, 14]),    // Flat (forbidden on Private)
            ins(OP_TYPE_VOID, &[1]),
            ins(OP_TYPE_FUNCTION, &[2, 1]),
            ins(OP_TYPE_FLOAT, &[3, 32]),
            ins(OP_TYPE_INT, &[5, 32, 0]),
            ins(OP_CONSTANT, &[5, 6, 4]), // array len 4
            ins(OP_CONSTANT, &[5, 7, 0]), // index 0
            ins(OP_CONSTANT, &[3, 8, 0]), // 0.0f
            ins(OP_TYPE_ARRAY, &[9, 3, 6]),
            ins(44, &[9, 18, 8, 8, 8, 8]),      // OpConstantComposite float[4]
            ins(OP_TYPE_POINTER, &[10, 3, 9]),  // Output float[4]*
            ins(OP_TYPE_POINTER, &[11, 3, 3]),  // Output float*
            ins(OP_VARIABLE, &[10, 12, 3, 18]), // with initializer %18
            ins(OP_FUNCTION, &[1, 4, 0, 2]),
            ins(OP_LABEL, &[13]),
            ins(83, &[10, 16, 12]),                  // OpCopyObject %16 = %12
            ins(OP_ACCESS_CHAIN, &[10, 17, 16]),     // 0-index OpAccessChain %17 = %16
            ins(OP_ACCESS_CHAIN, &[11, 15, 17, 7]),  // OpAccessChain %15 = &%17[0]
            ins(OP_STORE, &[15, 8]),
            ins(OP_RETURN, &[]),
            ins(OP_FUNCTION_END, &[]),
        ],
    );
    let out = lower_clip_dist_vertex(&vs, 2).unwrap().unwrap();
    assert!(!has_cap(&out, 32));

    let mut priv_ptr_arr = None;
    let mut priv_ptr_f32 = None;
    let mut var_12_init = None;
    let mut var_12_forbidden_deco = false;
    let mut copy_16_ty = None;
    let mut ac_17_ty = None;
    let mut ac_15_ty = None;
    let mut i = 5;
    while i < out.len() {
        let op = out[i] & 0xffff;
        let len = (out[i] >> 16) as usize;
        match op {
            OP_TYPE_POINTER if len == 4 && out[i + 2] == 6 && out[i + 3] == 9 => {
                priv_ptr_arr = Some(out[i + 1]);
            }
            OP_TYPE_POINTER if len == 4 && out[i + 2] == 6 && out[i + 3] == 3 => {
                priv_ptr_f32 = Some(out[i + 1]);
            }
            OP_DECORATE if len >= 3 && out[i + 1] == 12 => {
                if matches!(out[i + 2], 11 | 13 | 14 | 18 | 29 | 30) {
                    var_12_forbidden_deco = true;
                }
            }
            OP_VARIABLE if len >= 4 && out[i + 2] == 12 => {
                assert_eq!(out[i + 3], 6);
                var_12_init = (len == 5).then(|| out[i + 4]);
            }
            83 if len == 4 && out[i + 2] == 16 => copy_16_ty = Some(out[i + 1]),
            OP_ACCESS_CHAIN if len == 4 && out[i + 2] == 17 => ac_17_ty = Some(out[i + 1]),
            OP_ACCESS_CHAIN if len == 5 && out[i + 2] == 15 => ac_15_ty = Some(out[i + 1]),
            _ => {}
        }
        i += len;
    }
    assert!(!var_12_forbidden_deco, "forbidden interface decorations must be stripped from Private var");
    assert_eq!(var_12_init, Some(18), "OpVariable initializer must be preserved");
    assert_eq!(copy_16_ty, priv_ptr_arr);
    assert_eq!(ac_17_ty, priv_ptr_arr);
    assert_eq!(ac_15_ty, priv_ptr_f32);
}

#[test]
fn standalone_array_rejects_multiple_entry_points_and_bad_uses_and_scalar_rejects_non_f32() {
    // Multiple OpEntryPoints must return Err.
    let multi_ep = mod_with(
        20,
        &[
            ins(OP_CAPABILITY, &[1]),
            ins(OP_CAPABILITY, &[32]),
            ins(OP_ENTRY_POINT, &[0, 4, 0x6e69616d, 0, 12]),
            ins(OP_ENTRY_POINT, &[0, 14, 0x326e696d, 0, 12]),
            ins(OP_DECORATE, &[12, 11, 3]),
            ins(OP_TYPE_VOID, &[1]),
            ins(OP_TYPE_FUNCTION, &[2, 1]),
            ins(OP_TYPE_FLOAT, &[3, 32]),
            ins(OP_TYPE_INT, &[5, 32, 0]),
            ins(OP_CONSTANT, &[5, 6, 4]),
            ins(OP_TYPE_ARRAY, &[9, 3, 6]),
            ins(OP_TYPE_POINTER, &[10, 3, 9]),
            ins(OP_VARIABLE, &[10, 12, 3]),
            ins(OP_FUNCTION, &[1, 4, 0, 2]),
            ins(OP_LABEL, &[13]),
            ins(OP_RETURN, &[]),
            ins(OP_FUNCTION_END, &[]),
            ins(OP_FUNCTION, &[1, 14, 0, 2]),
            ins(OP_LABEL, &[15]),
            ins(OP_RETURN, &[]),
            ins(OP_FUNCTION_END, &[]),
        ],
    );
    assert!(lower_clip_dist_vertex(&multi_ep, 2).is_err());

    // Passing ClipDistance pointer to OpFunctionCall (opcode 57) must return Err.
    let bad_call = mod_with(
        20,
        &[
            ins(OP_CAPABILITY, &[1]),
            ins(OP_CAPABILITY, &[32]),
            ins(OP_ENTRY_POINT, &[0, 4, 0x6e69616d, 0, 12]),
            ins(OP_DECORATE, &[12, 11, 3]),
            ins(OP_TYPE_VOID, &[1]),
            ins(OP_TYPE_FUNCTION, &[2, 1]),
            ins(OP_TYPE_FLOAT, &[3, 32]),
            ins(OP_TYPE_INT, &[5, 32, 0]),
            ins(OP_CONSTANT, &[5, 6, 4]),
            ins(OP_TYPE_ARRAY, &[9, 3, 6]),
            ins(OP_TYPE_POINTER, &[10, 3, 9]),
            ins(OP_VARIABLE, &[10, 12, 3]),
            ins(OP_FUNCTION, &[1, 4, 0, 2]),
            ins(OP_LABEL, &[13]),
            ins(57, &[1, 14, 15, 12]), // OpFunctionCall with %12
            ins(OP_RETURN, &[]),
            ins(OP_FUNCTION_END, &[]),
        ],
    );
    assert!(lower_clip_dist_vertex(&bad_call, 2).is_err());

    // Scalar fallback must reject non-float Output variable.
    let bad_scalar = mod_with(
        20,
        &[
            ins(OP_CAPABILITY, &[1]),
            ins(OP_CAPABILITY, &[32]),
            ins(OP_ENTRY_POINT, &[0, 4, 0x6e69616d, 0, 10]),
            ins(OP_DECORATE, &[10, 11, 3]),
            ins(OP_TYPE_VOID, &[1]),
            ins(OP_TYPE_FUNCTION, &[2, 1]),
            ins(OP_TYPE_INT, &[3, 32, 0]),
            ins(OP_TYPE_POINTER, &[6, 3, 3]),
            ins(OP_VARIABLE, &[6, 10, 3]),
            ins(OP_FUNCTION, &[1, 4, 0, 2]),
            ins(OP_LABEL, &[5]),
            ins(OP_RETURN, &[]),
            ins(OP_FUNCTION_END, &[]),
        ],
    );
    assert!(lower_clip_dist_vertex(&bad_scalar, 2).is_err());
}
