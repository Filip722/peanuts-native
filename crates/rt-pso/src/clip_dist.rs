// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! Clean-room `ClipDistance[0]` lowering for devices lacking `shaderClipDistance` (for example
//! Mali/PowerVR). Strictly no-op when a module does not declare `OpCapability ClipDistance` or
//! `BuiltIn ClipDistance`.
//!
//! Supported vertex layouts:
//! - Standalone `Output` variable (`float` or `float[N]`) decorated `BuiltIn ClipDistance`:
//!   removes `OpCapability ClipDistance` and replaces `BuiltIn ClipDistance` with `Location out_loc`.
//! - Trailing `BuiltIn ClipDistance` member of an `Output` interface struct (such as
//!   `gl_PerVertex`): removes `OpCapability ClipDistance` and the `OpMemberDecorate`, creates a
//!   `Private` backing variable of the same type for existing `OpAccessChain` writes/reads, adds an
//!   `Output float` variable `%clip_out` at `Location out_loc` to the entry point interface, and
//!   stores element 0 (`%clip_out`) before every `OpReturn` of the entry function.
//!
//! Paired fragment lowering:
//! - Declares an `Input float` variable `%clip_in` at `Location in_loc`, adds it to the entry point
//!   interface, and emits `if (%clip_in < 0.0) OpKill` at the start of the entry function (right
//!   after the entry block's leading `Function` `OpVariable` instructions).

use core::ffi::c_void;

const SPV_MAGIC: u32 = 0x0723_0203;
const OP_CAPABILITY: u32 = 17;
const OP_ENTRY_POINT: u32 = 15;
const OP_TYPE_BOOL: u32 = 20;
const OP_TYPE_INT: u32 = 21;
const OP_TYPE_FLOAT: u32 = 22;
const OP_TYPE_ARRAY: u32 = 28;
const OP_TYPE_STRUCT: u32 = 30;
const OP_TYPE_POINTER: u32 = 32;
const OP_CONSTANT: u32 = 43;
const OP_FUNCTION: u32 = 54;
const OP_FUNCTION_END: u32 = 56;
const OP_VARIABLE: u32 = 59;
const OP_LOAD: u32 = 61;
const OP_STORE: u32 = 62;
const OP_ACCESS_CHAIN: u32 = 65;
const OP_IN_BOUNDS_ACCESS_CHAIN: u32 = 66;
const OP_DECORATE: u32 = 71;
const OP_MEMBER_DECORATE: u32 = 72;
const OP_COPY_OBJECT: u32 = 83;
const OP_F_ORD_LESS_THAN: u32 = 184;
const OP_SELECTION_MERGE: u32 = 247;
const OP_LABEL: u32 = 248;
const OP_BRANCH_CONDITIONAL: u32 = 250;
const OP_KILL: u32 = 252;
const OP_RETURN: u32 = 253;

const CAP_CLIP_DISTANCE: u32 = 32;
const SC_INPUT: u32 = 1;
const SC_OUTPUT: u32 = 3;
const SC_PRIVATE: u32 = 6;
const SC_FUNCTION: u32 = 7;
const DEC_BUILTIN: u32 = 11;
const DEC_INVARIANT: u32 = 13;
const DEC_LOCATION: u32 = 30;
const BUILTIN_CLIP_DISTANCE: u32 = 3;

/// Scan bit: module declares `OpCapability ClipDistance`.
pub const PN_PSO_CLIP_CAP: u32 = 1 << 0;
/// Scan bit: module has a standalone `Output` variable decorated `BuiltIn ClipDistance`.
pub const PN_PSO_CLIP_STANDALONE: u32 = 1 << 1;
/// Scan bit: module has a `BuiltIn ClipDistance` member inside a struct.
pub const PN_PSO_CLIP_STRUCT_MEMBER: u32 = 1 << 2;

unsafe extern "C" {
    fn malloc(size: usize) -> *mut c_void;
}

fn word_op(w: u32) -> u32 {
    w & 0xffff
}

fn word_len(w: u32) -> usize {
    (w >> 16) as usize
}

fn ins(op: u32, operands: &[u32]) -> Vec<u32> {
    let len = operands.len() + 1;
    let mut out = Vec::with_capacity(len);
    out.push(((len as u32) << 16) | op);
    out.extend_from_slice(operands);
    out
}

fn parse_valid_header(w: &[u32]) -> Result<u32, &'static str> {
    if w.len() < 5 || w[0] != SPV_MAGIC {
        return Err("not SPIR-V");
    }
    let mut i = 5;
    while i < w.len() {
        let len = word_len(w[i]);
        if len == 0 || len > w.len() - i {
            return Err("truncated SPIR-V instruction");
        }
        i += len;
    }
    Ok(w[3])
}

/// Scans a SPIR-V module for `ClipDistance` usage and suggests a free user `Location` (bits 8..15).
pub fn clip_dist_scan(w: &[u32]) -> u32 {
    if parse_valid_header(w).is_err() {
        return 0;
    }
    let mut flags = 0u32;
    let mut used_locs = 0u32;
    let mut i = 5;
    while i < w.len() {
        let op = word_op(w[i]);
        let len = word_len(w[i]);
        match op {
            OP_CAPABILITY if len == 2 && w[i + 1] == CAP_CLIP_DISTANCE => {
                flags |= PN_PSO_CLIP_CAP;
            }
            OP_DECORATE
                if len >= 4 && w[i + 2] == DEC_BUILTIN && w[i + 3] == BUILTIN_CLIP_DISTANCE =>
            {
                flags |= PN_PSO_CLIP_STANDALONE;
            }
            OP_MEMBER_DECORATE
                if len >= 5 && w[i + 3] == DEC_BUILTIN && w[i + 4] == BUILTIN_CLIP_DISTANCE =>
            {
                flags |= PN_PSO_CLIP_STRUCT_MEMBER;
            }
            OP_DECORATE if len >= 4 && w[i + 2] == DEC_LOCATION && w[i + 3] < 32 => {
                used_locs |= 1u32 << w[i + 3];
            }
            _ => {}
        }
        i += len;
    }
    if flags == 0 {
        return 0;
    }
    let mut free_loc = 0u32;
    while free_loc < 31 && (used_locs & (1u32 << free_loc)) != 0 {
        free_loc += 1;
    }
    flags | (free_loc << 8)
}

/// Scans `OP_DECORATE` / `DEC_LOCATION` in both `vs` and `fs` and returns the lowest unused
/// location `< min(max_locations, 32)`. When `max_locations == 0`, falls back to
/// `(clip_dist_scan(vs) >> 8) & 0xff`.
pub(crate) fn clip_dist_joint_free_loc(vs: &[u32], fs: &[u32], max_locations: u32) -> Option<u32> {
    if max_locations == 0 {
        return Some((clip_dist_scan(vs) >> 8) & 0xff);
    }
    if parse_valid_header(vs).is_err() || parse_valid_header(fs).is_err() {
        return None;
    }
    let limit = max_locations.min(32);
    let mut used_locs = 0u32;
    for w in [vs, fs] {
        let mut i = 5;
        while i < w.len() {
            let op = word_op(w[i]);
            let len = word_len(w[i]);
            if op == OP_DECORATE && len >= 4 && w[i + 2] == DEC_LOCATION && w[i + 3] < 32 {
                used_locs |= 1u32 << w[i + 3];
            }
            i += len;
        }
    }
    (0..limit).find(|&loc| (used_locs & (1u32 << loc)) == 0)
}

fn entry_point_iface_start(ep: &[u32]) -> usize {
    let mut k = 3;
    while k < ep.len() {
        if ep[k].to_le_bytes().contains(&0) {
            return k + 1;
        }
        k += 1;
    }
    ep.len()
}

struct ModuleFacts {
    bound: u32,
    t_bool: u32,
    t_f32: u32,
    t_u32: u32,
    const_f0: u32,
    const_u0: u32,
    ptr_out_f32: u32,
    ptr_in_f32: u32,
    first_type_idx: Option<usize>,
    first_fn_idx: usize,
    entry_fn_id: u32,
    ptr_to: Vec<(u32, u32, u32)>, // (ptr_ty_id, storage_class, elem_ty_id)
    arr_elem: Vec<(u32, u32)>,    // (arr_ty_id, elem_ty_id)
    structs: Vec<(u32, Vec<u32>)>, // (struct_ty_id, member_ty_ids)
    vars: Vec<(u32, u32, u32)>,   // (var_id, ptr_ty_id, storage_class)
    standalone_clip: Vec<u32>,
    struct_clip: Vec<(u32, u32)>, // (struct_ty_id, member_idx)
    has_cap: bool,
}

fn scan_facts(w: &[u32]) -> Result<ModuleFacts, &'static str> {
    let bound = parse_valid_header(w)?;
    let mut f = ModuleFacts {
        bound,
        t_bool: 0,
        t_f32: 0,
        t_u32: 0,
        const_f0: 0,
        const_u0: 0,
        ptr_out_f32: 0,
        ptr_in_f32: 0,
        first_type_idx: None,
        first_fn_idx: w.len(),
        entry_fn_id: 0,
        ptr_to: Vec::new(),
        arr_elem: Vec::new(),
        structs: Vec::new(),
        vars: Vec::new(),
        standalone_clip: Vec::new(),
        struct_clip: Vec::new(),
        has_cap: false,
    };
    let mut i = 5;
    while i < w.len() {
        let op = word_op(w[i]);
        let len = word_len(w[i]);
        if f.first_type_idx.is_none()
            && matches!(
                op,
                OP_TYPE_BOOL
                    | OP_TYPE_INT
                    | OP_TYPE_FLOAT
                    | OP_TYPE_ARRAY
                    | OP_TYPE_STRUCT
                    | OP_TYPE_POINTER
            )
        {
            f.first_type_idx = Some(i);
        }
        match op {
            OP_CAPABILITY if len == 2 && w[i + 1] == CAP_CLIP_DISTANCE => f.has_cap = true,
            OP_ENTRY_POINT if len >= 3 && f.entry_fn_id == 0 => f.entry_fn_id = w[i + 2],
            OP_DECORATE
                if len >= 4 && w[i + 2] == DEC_BUILTIN && w[i + 3] == BUILTIN_CLIP_DISTANCE =>
            {
                f.standalone_clip.push(w[i + 1]);
            }
            OP_MEMBER_DECORATE
                if len >= 5 && w[i + 3] == DEC_BUILTIN && w[i + 4] == BUILTIN_CLIP_DISTANCE =>
            {
                f.struct_clip.push((w[i + 1], w[i + 2]));
            }
            OP_TYPE_BOOL if len == 2 => f.t_bool = w[i + 1],
            OP_TYPE_INT if len == 4 && w[i + 2] == 32 && w[i + 3] == 0 => f.t_u32 = w[i + 1],
            OP_TYPE_FLOAT if len == 3 && w[i + 2] == 32 => f.t_f32 = w[i + 1],
            OP_TYPE_ARRAY if len == 4 => f.arr_elem.push((w[i + 1], w[i + 2])),
            OP_TYPE_STRUCT if len >= 2 => f.structs.push((w[i + 1], w[i + 2..i + len].to_vec())),
            OP_TYPE_POINTER if len == 4 => f.ptr_to.push((w[i + 1], w[i + 2], w[i + 3])),
            OP_CONSTANT if len == 4 && w[i + 1] == f.t_f32 && f.t_f32 != 0 && w[i + 3] == 0 => {
                f.const_f0 = w[i + 2];
            }
            OP_CONSTANT if len == 4 && w[i + 1] == f.t_u32 && f.t_u32 != 0 && w[i + 3] == 0 => {
                f.const_u0 = w[i + 2];
            }
            OP_VARIABLE if len >= 4 => f.vars.push((w[i + 2], w[i + 1], w[i + 3])),
            OP_FUNCTION if f.first_fn_idx == w.len() => {
                f.first_fn_idx = i;
            }
            _ => {}
        }
        i += len;
    }
    if f.t_f32 != 0 {
        for &(pid, sc, elem) in &f.ptr_to {
            if elem == f.t_f32 && sc == SC_OUTPUT && f.ptr_out_f32 == 0 {
                f.ptr_out_f32 = pid;
            }
            if elem == f.t_f32 && sc == SC_INPUT && f.ptr_in_f32 == 0 {
                f.ptr_in_f32 = pid;
            }
        }
    }
    Ok(f)
}

fn find_ptr_elem(f: &ModuleFacts, ptr_ty: u32) -> Option<(u32, u32)> {
    f.ptr_to
        .iter()
        .find(|&&(pid, _, _)| pid == ptr_ty)
        .map(|&(_, sc, elem)| (sc, elem))
}

fn find_arr_elem(f: &ModuleFacts, arr_ty: u32) -> Option<u32> {
    f.arr_elem
        .iter()
        .find(|&&(aid, _)| aid == arr_ty)
        .map(|&(_, e)| e)
}

/// Lowers `BuiltIn ClipDistance` in a vertex/geometry/tess-eval SPIR-V module to user `Location out_loc`.
/// Returns `Ok(None)` when the module does not use `ClipDistance`.
pub fn lower_clip_dist_vertex(w: &[u32], out_loc: u32) -> Result<Option<Vec<u32>>, &'static str> {
    let f = scan_facts(w)?;
    if !f.has_cap && f.standalone_clip.is_empty() && f.struct_clip.is_empty() {
        return Ok(None);
    }

    // Case 1: standalone Output variable decorated BuiltIn ClipDistance (no struct member).
    if f.struct_clip.is_empty() {
        let standalone_array = if let Some(&clip_var) = f.standalone_clip.first() {
            if let Some(&(_, pty, sc)) = f.vars.iter().find(|&&(vid, _, _)| vid == clip_var)
                && sc == SC_OUTPUT
                && let Some((_, elem_ty)) = find_ptr_elem(&f, pty)
                && find_arr_elem(&f, elem_ty).is_some()
            {
                if f.standalone_clip.len() != 1 {
                    return Err("unsupported multiple ClipDistance declarations");
                }
                Some((clip_var, elem_ty))
            } else {
                None
            }
        } else {
            None
        };

        if let Some((clip_var, arr_ty)) = standalone_array {
            if f.t_f32 == 0 || f.entry_fn_id == 0 {
                return Err("missing f32 type or entry point");
            }
            if find_arr_elem(&f, arr_ty) != Some(f.t_f32) {
                return Err("unsupported non-float ClipDistance array element type");
            }
            let mut next_id = f.bound;
            let mut alloc_id = || {
                let id = next_id;
                next_id += 1;
                id
            };

            let mut extra_types = Vec::new();
            let ptr_out_f32 = if f.ptr_out_f32 != 0 {
                f.ptr_out_f32
            } else {
                let id = alloc_id();
                extra_types.extend_from_slice(&ins(OP_TYPE_POINTER, &[id, SC_OUTPUT, f.t_f32]));
                id
            };
            let t_u32 = if f.t_u32 != 0 {
                f.t_u32
            } else {
                let id = alloc_id();
                extra_types.extend_from_slice(&ins(OP_TYPE_INT, &[id, 32, 0]));
                id
            };
            let const_u0 = if f.const_u0 != 0 {
                f.const_u0
            } else {
                let id = alloc_id();
                extra_types.extend_from_slice(&ins(OP_CONSTANT, &[t_u32, id, 0]));
                id
            };
            let ptr_priv_arr = alloc_id();
            extra_types.extend_from_slice(&ins(OP_TYPE_POINTER, &[ptr_priv_arr, SC_PRIVATE, arr_ty]));
            let ptr_priv_f32 = alloc_id();
            extra_types.extend_from_slice(&ins(
                OP_TYPE_POINTER,
                &[ptr_priv_f32, SC_PRIVATE, f.t_f32],
            ));
            // Reuse `clip_var` ID as the Private backing array so existing OpName/OpLoad/OpStore stay valid.
            extra_types.extend_from_slice(&ins(OP_VARIABLE, &[ptr_priv_arr, clip_var, SC_PRIVATE]));
            let out_clip_var = alloc_id();
            extra_types.extend_from_slice(&ins(
                OP_VARIABLE,
                &[ptr_out_f32, out_clip_var, SC_OUTPUT],
            ));

            let mut out = Vec::with_capacity(w.len() + 64);
            out.extend_from_slice(&w[..5]);
            let mut inserted_globals = false;
            let mut in_entry = false;
            let mut priv_ptrs = vec![clip_var];
            let mut i = 5;
            while i < w.len() {
                let op = word_op(w[i]);
                let len = word_len(w[i]);
                if !inserted_globals && i >= f.first_fn_idx {
                    out.extend_from_slice(&extra_types);
                    inserted_globals = true;
                }
                if op == OP_CAPABILITY && len == 2 && w[i + 1] == CAP_CLIP_DISTANCE {
                    i += len;
                    continue;
                }
                if op == OP_ENTRY_POINT && len >= 3 {
                    let iface_start = entry_point_iface_start(&w[i..i + len]);
                    let mut ep = w[i..i + iface_start].to_vec();
                    let mut replaced = false;
                    for &id in &w[i + iface_start..i + len] {
                        if id == clip_var {
                            if w[i + 2] == f.entry_fn_id && !replaced {
                                ep.push(out_clip_var);
                                replaced = true;
                            }
                        } else {
                            ep.push(id);
                        }
                    }
                    if w[i + 2] == f.entry_fn_id && !replaced {
                        ep.push(out_clip_var);
                    }
                    ep[0] = ((ep.len() as u32) << 16) | OP_ENTRY_POINT;
                    out.extend_from_slice(&ep);
                    i += len;
                    continue;
                }
                if op == OP_DECORATE && len >= 4 && w[i + 1] == clip_var {
                    if w[i + 2] == DEC_BUILTIN && w[i + 3] == BUILTIN_CLIP_DISTANCE {
                        out.extend_from_slice(&ins(
                            OP_DECORATE,
                            &[out_clip_var, DEC_LOCATION, out_loc],
                        ));
                        i += len;
                        continue;
                    }
                    if w[i + 2] == DEC_INVARIANT {
                        i += len;
                        continue;
                    }
                }
                if op == OP_VARIABLE && len >= 4 && w[i + 2] == clip_var {
                    i += len;
                    continue;
                }
                if op == OP_COPY_OBJECT && len == 4 && priv_ptrs.contains(&w[i + 3]) {
                    priv_ptrs.push(w[i + 2]);
                    out.extend_from_slice(&ins(OP_COPY_OBJECT, &[ptr_priv_arr, w[i + 2], w[i + 3]]));
                    i += len;
                    continue;
                }
                if (op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN)
                    && len >= 4
                    && priv_ptrs.contains(&w[i + 3])
                {
                    let mut ac = w[i..i + len].to_vec();
                    ac[1] = if len == 4 { ptr_priv_arr } else { ptr_priv_f32 };
                    out.extend_from_slice(&ac);
                    i += len;
                    continue;
                }
                if op == OP_FUNCTION && len >= 3 {
                    in_entry = w[i + 2] == f.entry_fn_id;
                } else if op == OP_FUNCTION_END {
                    in_entry = false;
                }
                if in_entry && op == OP_RETURN && len == 1 {
                    let p0 = alloc_id();
                    let val = alloc_id();
                    out.extend_from_slice(&ins(
                        OP_ACCESS_CHAIN,
                        &[ptr_priv_f32, p0, clip_var, const_u0],
                    ));
                    out.extend_from_slice(&ins(OP_LOAD, &[f.t_f32, val, p0]));
                    out.extend_from_slice(&ins(OP_STORE, &[out_clip_var, val]));
                }
                out.extend_from_slice(&w[i..i + len]);
                i += len;
            }
            if !inserted_globals {
                out.extend_from_slice(&extra_types);
            }
            out[3] = next_id;
            return Ok(Some(out));
        }

        let mut out = Vec::with_capacity(w.len());
        out.extend_from_slice(&w[..5]);
        let mut i = 5;
        while i < w.len() {
            let op = word_op(w[i]);
            let len = word_len(w[i]);
            if op == OP_CAPABILITY && len == 2 && w[i + 1] == CAP_CLIP_DISTANCE {
                i += len;
                continue;
            }
            if op == OP_DECORATE
                && len >= 4
                && w[i + 2] == DEC_BUILTIN
                && w[i + 3] == BUILTIN_CLIP_DISTANCE
            {
                out.extend_from_slice(&ins(OP_DECORATE, &[w[i + 1], DEC_LOCATION, out_loc]));
                i += len;
                continue;
            }
            out.extend_from_slice(&w[i..i + len]);
            i += len;
        }
        return Ok(Some(out));
    }

    // Case 2: BuiltIn ClipDistance member inside a trailing Output struct (e.g. gl_PerVertex).
    if f.struct_clip.len() != 1 || !f.standalone_clip.is_empty() {
        return Err("unsupported multiple ClipDistance declarations");
    }
    let (struct_ty, member_idx) = f.struct_clip[0];
    let Some((_, members)) = f.structs.iter().find(|(sid, _)| *sid == struct_ty) else {
        return Err("ClipDistance struct type missing");
    };
    if member_idx as usize + 1 != members.len() {
        return Err("ClipDistance member is not trailing in struct");
    }
    let member_ty = members[member_idx as usize];
    let member_is_array = find_arr_elem(&f, member_ty).is_some();
    if f.t_f32 == 0 || f.entry_fn_id == 0 {
        return Err("missing f32 type or entry point");
    }
    let out_vars: Vec<u32> = f
        .vars
        .iter()
        .filter(|&&(_, pty, sc)| {
            sc == SC_OUTPUT && find_ptr_elem(&f, pty).is_some_and(|(_, e)| e == struct_ty)
        })
        .map(|&(vid, _, _)| vid)
        .collect();
    if out_vars.len() != 1 {
        return Err("expected single Output variable for ClipDistance struct");
    }
    let per_vertex_var = out_vars[0];

    let mut next_id = f.bound;
    let mut alloc_id = || {
        let id = next_id;
        next_id += 1;
        id
    };

    let mut extra_types = Vec::new();
    let ptr_out_f32 = if f.ptr_out_f32 != 0 {
        f.ptr_out_f32
    } else {
        let id = alloc_id();
        extra_types.extend_from_slice(&ins(OP_TYPE_POINTER, &[id, SC_OUTPUT, f.t_f32]));
        id
    };
    let (t_u32, const_u0) = if member_is_array {
        let u32_id = if f.t_u32 != 0 {
            f.t_u32
        } else {
            let id = alloc_id();
            extra_types.extend_from_slice(&ins(OP_TYPE_INT, &[id, 32, 0]));
            id
        };
        let c0 = if f.const_u0 != 0 {
            f.const_u0
        } else {
            let id = alloc_id();
            extra_types.extend_from_slice(&ins(OP_CONSTANT, &[u32_id, id, 0]));
            id
        };
        (u32_id, c0)
    } else {
        (0, 0)
    };
    let _ = t_u32;

    let ptr_priv_member = alloc_id();
    extra_types.extend_from_slice(&ins(
        OP_TYPE_POINTER,
        &[ptr_priv_member, SC_PRIVATE, member_ty],
    ));
    let ptr_priv_f32 = alloc_id();
    extra_types.extend_from_slice(&ins(OP_TYPE_POINTER, &[ptr_priv_f32, SC_PRIVATE, f.t_f32]));
    let priv_clip_var = alloc_id();
    extra_types.extend_from_slice(&ins(
        OP_VARIABLE,
        &[ptr_priv_member, priv_clip_var, SC_PRIVATE],
    ));
    let out_clip_var = alloc_id();
    extra_types.extend_from_slice(&ins(OP_VARIABLE, &[ptr_out_f32, out_clip_var, SC_OUTPUT]));

    let mut out = Vec::with_capacity(w.len() + 64);
    out.extend_from_slice(&w[..5]);
    let mut inserted_decos = false;
    let mut inserted_globals = false;
    let mut in_entry = false;
    let mut const_member_ids = Vec::new();
    let mut i = 5;
    while i < w.len() {
        let op = word_op(w[i]);
        let len = word_len(w[i]);
        if op == OP_CONSTANT && len == 4 && w[i + 3] == member_idx {
            const_member_ids.push(w[i + 2]);
        }
        if !inserted_decos && i >= f.first_type_idx.unwrap_or(f.first_fn_idx) {
            out.extend_from_slice(&ins(OP_DECORATE, &[out_clip_var, DEC_LOCATION, out_loc]));
            inserted_decos = true;
        }
        if !inserted_globals && i >= f.first_fn_idx {
            out.extend_from_slice(&extra_types);
            inserted_globals = true;
        }
        if op == OP_CAPABILITY && len == 2 && w[i + 1] == CAP_CLIP_DISTANCE {
            i += len;
            continue;
        }
        if op == OP_ENTRY_POINT && len >= 3 && w[i + 2] == f.entry_fn_id {
            let mut ep = w[i..i + len].to_vec();
            ep.push(out_clip_var);
            ep[0] = ((ep.len() as u32) << 16) | OP_ENTRY_POINT;
            out.extend_from_slice(&ep);
            i += len;
            continue;
        }
        if op == OP_MEMBER_DECORATE
            && len >= 5
            && w[i + 1] == struct_ty
            && w[i + 2] == member_idx
            && w[i + 3] == DEC_BUILTIN
            && w[i + 4] == BUILTIN_CLIP_DISTANCE
        {
            i += len;
            continue;
        }
        if op == OP_TYPE_STRUCT && len >= 2 && w[i + 1] == struct_ty {
            let mut st = w[i..i + len - 1].to_vec();
            st[0] = ((st.len() as u32) << 16) | OP_TYPE_STRUCT;
            out.extend_from_slice(&st);
            i += len;
            continue;
        }
        if (op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN)
            && len >= 5
            && w[i + 3] == per_vertex_var
            && const_member_ids.contains(&w[i + 4])
        {
            // Redirect access into the Private clip backing variable.
            if len == 5 {
                let mut ac = Vec::with_capacity(4);
                ac.push(priv_clip_var);
                ac.push(w[i + 2]);
                ac.push(priv_clip_var);
                // Emit OpCopyObject? No: for a 1-member redirect, emit an AccessChain with 0 extra indices is invalid;
                // use OpCopyObject (opcode 83) so any later OpLoad/OpStore/OpAccessChain uses the private backing var directly.
                out.extend_from_slice(&ins(83, &[ptr_priv_member, w[i + 2], priv_clip_var]));
            } else {
                let mut ac = Vec::with_capacity(len - 1);
                ac.push(ptr_priv_f32);
                ac.push(w[i + 2]);
                ac.push(priv_clip_var);
                ac.extend_from_slice(&w[i + 5..i + len]);
                out.extend_from_slice(&ins(op, &ac));
            }
            i += len;
            continue;
        }
        if op == OP_FUNCTION && len >= 3 {
            in_entry = w[i + 2] == f.entry_fn_id;
        } else if op == OP_FUNCTION_END {
            in_entry = false;
        }
        if in_entry && op == OP_RETURN && len == 1 {
            let src_ptr = if member_is_array {
                let p0 = alloc_id();
                out.extend_from_slice(&ins(
                    OP_ACCESS_CHAIN,
                    &[ptr_priv_f32, p0, priv_clip_var, const_u0],
                ));
                p0
            } else {
                priv_clip_var
            };
            let val = alloc_id();
            out.extend_from_slice(&ins(OP_LOAD, &[f.t_f32, val, src_ptr]));
            out.extend_from_slice(&ins(OP_STORE, &[out_clip_var, val]));
        }
        out.extend_from_slice(&w[i..i + len]);
        i += len;
    }
    out[3] = next_id;
    Ok(Some(out))
}

/// Inserts an `Input float` clip distance at `in_loc` into a fragment SPIR-V module and discards
/// fragments where it is strictly less than `0.0`.
pub fn lower_clip_dist_fragment(w: &[u32], in_loc: u32) -> Result<Option<Vec<u32>>, &'static str> {
    let f = scan_facts(w)?;
    if f.entry_fn_id == 0 {
        return Err("missing entry point");
    }
    let mut next_id = f.bound;
    let mut alloc_id = || {
        let id = next_id;
        next_id += 1;
        id
    };

    let mut extra_globals = Vec::new();
    let t_bool = if f.t_bool != 0 {
        f.t_bool
    } else {
        let id = alloc_id();
        extra_globals.extend_from_slice(&ins(OP_TYPE_BOOL, &[id]));
        id
    };
    let t_f32 = if f.t_f32 != 0 {
        f.t_f32
    } else {
        let id = alloc_id();
        extra_globals.extend_from_slice(&ins(OP_TYPE_FLOAT, &[id, 32]));
        id
    };
    let const_f0 = if f.const_f0 != 0 {
        f.const_f0
    } else {
        let id = alloc_id();
        extra_globals.extend_from_slice(&ins(OP_CONSTANT, &[t_f32, id, 0]));
        id
    };
    let ptr_in_f32 = if f.ptr_in_f32 != 0 {
        f.ptr_in_f32
    } else {
        let id = alloc_id();
        extra_globals.extend_from_slice(&ins(OP_TYPE_POINTER, &[id, SC_INPUT, t_f32]));
        id
    };
    let in_clip_var = alloc_id();
    extra_globals.extend_from_slice(&ins(OP_VARIABLE, &[ptr_in_f32, in_clip_var, SC_INPUT]));

    let val_id = alloc_id();
    let cmp_id = alloc_id();
    let kill_lbl = alloc_id();
    let merge_lbl = alloc_id();

    let mut out = Vec::with_capacity(w.len() + 48);
    out.extend_from_slice(&w[..5]);
    let mut inserted_decos = false;
    let mut inserted_globals = false;
    let mut in_entry = false;
    let mut seen_entry_label = false;
    let mut injected = false;
    let mut i = 5;
    while i < w.len() {
        let op = word_op(w[i]);
        let len = word_len(w[i]);
        if !inserted_decos && i >= f.first_type_idx.unwrap_or(f.first_fn_idx) {
            out.extend_from_slice(&ins(OP_DECORATE, &[in_clip_var, DEC_LOCATION, in_loc]));
            inserted_decos = true;
        }
        if !inserted_globals && i >= f.first_fn_idx {
            out.extend_from_slice(&extra_globals);
            inserted_globals = true;
        }
        if op == OP_ENTRY_POINT && len >= 3 && w[i + 2] == f.entry_fn_id {
            let mut ep = w[i..i + len].to_vec();
            ep.push(in_clip_var);
            ep[0] = ((ep.len() as u32) << 16) | OP_ENTRY_POINT;
            out.extend_from_slice(&ep);
            i += len;
            continue;
        }
        if op == OP_FUNCTION && len >= 3 {
            in_entry = w[i + 2] == f.entry_fn_id;
        } else if op == OP_FUNCTION_END {
            in_entry = false;
        }
        if in_entry
            && seen_entry_label
            && !injected
            && !(op == OP_VARIABLE && len >= 4 && w[i + 3] == SC_FUNCTION)
        {
            out.extend_from_slice(&ins(OP_LOAD, &[t_f32, val_id, in_clip_var]));
            out.extend_from_slice(&ins(
                OP_F_ORD_LESS_THAN,
                &[t_bool, cmp_id, val_id, const_f0],
            ));
            out.extend_from_slice(&ins(OP_SELECTION_MERGE, &[merge_lbl, 0]));
            out.extend_from_slice(&ins(OP_BRANCH_CONDITIONAL, &[cmp_id, kill_lbl, merge_lbl]));
            out.extend_from_slice(&ins(OP_LABEL, &[kill_lbl]));
            out.extend_from_slice(&ins(OP_KILL, &[]));
            out.extend_from_slice(&ins(OP_LABEL, &[merge_lbl]));
            injected = true;
        }
        out.extend_from_slice(&w[i..i + len]);
        if in_entry && op == OP_LABEL {
            seen_entry_label = true;
        }
        i += len;
    }
    if !injected {
        return Err("fragment entry block not found");
    }
    out[3] = next_id;
    Ok(Some(out))
}

unsafe fn to_c_alloc(words: &[u32], out_nw: *mut usize) -> *mut u32 {
    if words.is_empty() {
        return core::ptr::null_mut();
    }
    // SAFETY: plain allocation checked for null below.
    let p = unsafe { malloc(words.len() * 4) }.cast::<u32>();
    if p.is_null() {
        return core::ptr::null_mut();
    }
    // SAFETY: non-overlapping copy of exact byte length.
    unsafe { core::ptr::copy_nonoverlapping(words.as_ptr(), p, words.len()) };
    if !out_nw.is_null() {
        // SAFETY: writable per contract.
        unsafe { *out_nw = words.len() };
    }
    p
}

/// C ABI of [`clip_dist_scan`]: 0 when unused or invalid.
///
/// # Safety
/// `w` must be null or point to `nw` readable words.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_pso_clip_dist_scan(w: *const u32, nw: usize) -> u32 {
    if w.is_null() {
        return 0;
    }
    // SAFETY: per contract.
    let words = unsafe { core::slice::from_raw_parts(w, nw) };
    std::panic::catch_unwind(|| clip_dist_scan(words)).unwrap_or(0)
}

/// C ABI of [`lower_clip_dist_vertex`]: returns a `malloc`'d buffer when rewritten, else null.
///
/// # Safety
/// `w` must be null or point to `nw` readable words; `out_nw` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_pso_clip_dist_vertex_alloc(
    w: *const u32,
    nw: usize,
    out_loc: u32,
    out_nw: *mut usize,
) -> *mut u32 {
    if !out_nw.is_null() {
        // SAFETY: writable per contract.
        unsafe { *out_nw = 0 };
    }
    if w.is_null() {
        return core::ptr::null_mut();
    }
    // SAFETY: per contract.
    let words = unsafe { core::slice::from_raw_parts(w, nw) };
    std::panic::catch_unwind(|| match lower_clip_dist_vertex(words, out_loc) {
        Ok(Some(v)) => unsafe { to_c_alloc(&v, out_nw) },
        _ => core::ptr::null_mut(),
    })
    .unwrap_or(core::ptr::null_mut())
}

/// C ABI of [`lower_clip_dist_fragment`]: returns a `malloc`'d buffer when rewritten, else null.
///
/// # Safety
/// `w` must be null or point to `nw` readable words; `out_nw` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_pso_clip_dist_fragment_alloc(
    w: *const u32,
    nw: usize,
    in_loc: u32,
    out_nw: *mut usize,
) -> *mut u32 {
    if !out_nw.is_null() {
        // SAFETY: writable per contract.
        unsafe { *out_nw = 0 };
    }
    if w.is_null() {
        return core::ptr::null_mut();
    }
    // SAFETY: per contract.
    let words = unsafe { core::slice::from_raw_parts(w, nw) };
    std::panic::catch_unwind(|| match lower_clip_dist_fragment(words, in_loc) {
        Ok(Some(v)) => unsafe { to_c_alloc(&v, out_nw) },
        _ => core::ptr::null_mut(),
    })
    .unwrap_or(core::ptr::null_mut())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn mod_with(bound: u32, body: &[Vec<u32>]) -> Vec<u32> {
        let mut out = vec![SPV_MAGIC, 0x0001_0300, 0, bound, 0];
        for b in body {
            out.extend_from_slice(b);
        }
        out
    }

    #[test]
    fn joint_free_loc_skips_vs_and_fs_locations() {
        let vs = mod_with(
            12,
            &[
                ins(OP_CAPABILITY, &[CAP_CLIP_DISTANCE]),
                ins(OP_DECORATE, &[1, DEC_LOCATION, 0]),
                ins(OP_DECORATE, &[2, DEC_LOCATION, 2]),
            ],
        );
        let fs = mod_with(
            12,
            &[
                ins(OP_DECORATE, &[1, DEC_LOCATION, 1]),
                ins(OP_DECORATE, &[2, DEC_LOCATION, 4]),
            ],
        );
        assert_eq!(clip_dist_joint_free_loc(&vs, &fs, 8), Some(3));
        assert_eq!(clip_dist_joint_free_loc(&vs, &fs, 3), None);
        // max_locations == 0 falls back to clip_dist_scan(vs)'s suggestion (ignores fs).
        assert_eq!(clip_dist_joint_free_loc(&vs, &fs, 0), Some(1));
    }

    #[test]
    fn joint_free_loc_returns_none_when_full() {
        let vs = mod_with(
            10,
            &[
                ins(OP_DECORATE, &[1, DEC_LOCATION, 0]),
                ins(OP_DECORATE, &[2, DEC_LOCATION, 2]),
            ],
        );
        let fs = mod_with(
            10,
            &[
                ins(OP_DECORATE, &[1, DEC_LOCATION, 1]),
                ins(OP_DECORATE, &[2, DEC_LOCATION, 3]),
            ],
        );
        assert_eq!(clip_dist_joint_free_loc(&vs, &fs, 4), None);
        assert_eq!(clip_dist_joint_free_loc(&vs, &fs, 5), Some(4));
    }
}
