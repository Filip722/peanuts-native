// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! Texture-use feedback for the texture pool (`vka_spv_pool_fb` and its `pf_pass` in
//! `engine/gfx/vk_android/vka_spvpatch.c`). A shader whose texture handle the translator could not trace to a slot
//! reads the NVN texture pool, the sampled-image array at set `set` binding `tex_binding`, at the handle's texture ID;
//! the host cannot see those IDs, so the GPU reports them: before each one-index access chain into the pool the module
//! loads word `id >> 5` of a storage buffer (set `fb_set` binding `fb_binding`, a Block of uint words, id the index's
//! low 20 bits) and, when bit `id & 31` is clear, sets it with an atomic OR. The same index read again in the same
//! block gets no second test; in a loop header block (whose first instructions must stay the header's) the atomic OR
//! is done without the test. A block split by the test ends in its last piece, so the phis of its successors name
//! that piece (a first walk records it, a second one writes the module).
//!
//! A pixel shader with a store loses its early depth test: with [`PN_PSO_PFB_EARLY`] the module gets
//! EarlyFragmentTests where that gives the same result (no discard, demote or terminate, no depth, sample mask or
//! stencil export, no other memory write; or one discard under the `alpha_spec` constant, the alpha test's, which the
//! pipeline turns off). Vertex-pipeline stages take the code only with [`PN_PSO_PFB_VTX_STORES`].
//!
//! The words are walked as the C function walks them, so any input, malformed included, gives the same words, the
//! same counts and the same refusal text.

/// The device has vertexPipelineStoresAndAtomics: vertex, tessellation and geometry modules may take the code
/// (`VKA_PFB_VTX_STORES`).
pub const PN_PSO_PFB_VTX_STORES: u32 = 1;
/// A pixel shader whose tests give the same result early gets EarlyFragmentTests (`VKA_PFB_EARLY`).
pub const PN_PSO_PFB_EARLY: u32 = 2;

const OP_UNDEF: u32 = 1;
const OP_EXT_INST: u32 = 12;
const OP_ENTRY_POINT: u32 = 15;
const OP_EXECUTION_MODE: u32 = 16;
const OP_TYPE_BOOL: u32 = 20;
const OP_TYPE_INT: u32 = 21;
const OP_TYPE_RUNTIME_ARRAY: u32 = 29;
const OP_TYPE_STRUCT: u32 = 30;
const OP_TYPE_POINTER: u32 = 32;
const OP_TYPE_FORWARD_POINTER: u32 = 39;
const OP_CONSTANT: u32 = 43;
const OP_CONSTANT_NULL: u32 = 46;
const OP_SPEC_CONSTANT: u32 = 50;
const OP_FUNCTION: u32 = 54;
const OP_FUNCTION_END: u32 = 56;
const OP_VARIABLE: u32 = 59;
const OP_LOAD: u32 = 61;
const OP_STORE: u32 = 62;
const OP_COPY_MEMORY: u32 = 63;
const OP_COPY_MEMORY_SIZED: u32 = 64;
const OP_ACCESS_CHAIN: u32 = 65;
const OP_IN_BOUNDS_ACCESS_CHAIN: u32 = 66;
const OP_DECORATE: u32 = 71;
const OP_MEMBER_DECORATE: u32 = 72;
const OP_IMAGE_WRITE: u32 = 99;
const OP_BITCAST: u32 = 124;
const OP_I_EQUAL: u32 = 170;
const OP_SHIFT_RIGHT_LOGICAL: u32 = 194;
const OP_SHIFT_LEFT_LOGICAL: u32 = 196;
const OP_BITWISE_AND: u32 = 199;
const OP_ATOMIC_STORE: u32 = 228;
const OP_ATOMIC_OR: u32 = 241;
const OP_PHI: u32 = 245;
const OP_LOOP_MERGE: u32 = 246;
const OP_SELECTION_MERGE: u32 = 247;
const OP_LABEL: u32 = 248;
const OP_BRANCH: u32 = 249;
const OP_BRANCH_CONDITIONAL: u32 = 250;
const OP_SWITCH: u32 = 251;
const OP_KILL: u32 = 252;
const OP_TERMINATE_INVOCATION: u32 = 4416;
const OP_DEMOTE: u32 = 5380;
const DEC_SPEC_ID: u32 = 1;
const DEC_BLOCK: u32 = 2;
const DEC_BUFFER_BLOCK: u32 = 3;
const DEC_ARRAY_STRIDE: u32 = 6;
const DEC_BUILTIN: u32 = 11;
const DEC_BINDING: u32 = 33;
const DEC_DESCRIPTOR_SET: u32 = 34;
const DEC_OFFSET: u32 = 35;
const SC_UNIFORM: u32 = 2;
const SC_OUTPUT: u32 = 3;
const SC_IMAGE: u32 = 11;
const SC_STORAGE_BUFFER: u32 = 12;
const SC_PHYSICAL_STORAGE_BUFFER: u32 = 5349;
const EM_EARLY_FRAGMENT_TESTS: u32 = 9;
const EM_DEPTH_REPLACING: u32 = 12;
const BI_SAMPLE_MASK: u32 = 20;
const BI_FRAG_DEPTH: u32 = 22;
const BI_STENCIL_REF: u32 = 5014;
const MODEL_FRAGMENT: u32 = 4;
const OOM: &str = "out of memory";

/// Where the pool and the bitmap are, and what the device and pipeline allow.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PoolFbArgs {
    /// Descriptor set of the texture pool.
    pub set: u32,
    /// Binding of the texture pool.
    pub tex_binding: u32,
    /// Descriptor set of the bitmap buffer.
    pub fb_set: u32,
    /// Binding of the bitmap buffer.
    pub fb_binding: u32,
    /// [`PN_PSO_PFB_VTX_STORES`] and [`PN_PSO_PFB_EARLY`].
    pub flags: u32,
    /// SpecId of the alpha test's function.
    pub alpha_spec: u32,
}

/// The rewritten module.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PoolFbOut {
    /// The module's words.
    pub words: Vec<u32>,
    /// The pool reads given the code.
    pub sites: i32,
    /// 0 no mode added, 1 EarlyFragmentTests added and right for every pipeline without alpha to coverage, 2 added
    /// and right only with the alpha test off too.
    pub early: i32,
}

/// A table of `n` copies of `v`, or "out of memory" when it cannot be had (C: a failed `calloc`).
fn table<T: Clone>(n: usize, v: T) -> Result<Vec<T>, String> {
    let mut t = Vec::new();
    t.try_reserve_exact(n).map_err(|_| OOM.to_string())?;
    t.resize(n, v);
    Ok(t)
}

fn fresh(nb: &mut u32) -> u32 {
    let id = *nb;
    *nb = nb.wrapping_add(1);
    id
}

/// Word `k` of an instruction of opcode `op` is a literal, not an id, among the function-body instructions that
/// carry literals among ids (`pf_lit`).
fn pf_lit(op: u32, k: usize) -> bool {
    match op {
        OP_EXT_INST => k == 4,
        OP_LOAD => k >= 4,
        OP_STORE => k >= 3,
        79 => k >= 5, // OpVectorShuffle: its components
        81 => k >= 4, // OpCompositeExtract: its indices
        82 => k >= 5, // OpCompositeInsert
        OP_SELECTION_MERGE => k == 2,
        OP_LOOP_MERGE => k >= 3,
        OP_BRANCH_CONDITIONAL => k >= 4, // branch weights
        OP_SWITCH => k >= 3 && (k - 3) & 1 == 0,
        87 | 88 | 91 | 92 | 95 | 98 => k == 5, // image operands' mask (the operands after it are ids)
        89 | 90 | 93 | 94 | 96 | 97 => k == 6,
        _ => false,
    }
}

fn mem_write(op: u32) -> bool {
    matches!(
        op,
        OP_STORE | OP_COPY_MEMORY | OP_COPY_MEMORY_SIZED | 228..=242 | 5614 | 5615 | 6035
    )
}

fn sc_mem(sc: u32) -> bool {
    matches!(
        sc,
        SC_UNIFORM | SC_IMAGE | SC_STORAGE_BUFFER | SC_PHYSICAL_STORAGE_BUFFER
    )
}

fn is_term(op: u32) -> bool {
    matches!(op, 249..=255 | OP_TERMINATE_INVOCATION)
}

fn is_annot(op: u32) -> bool {
    matches!(op, 71..=75 | 332 | 5632 | 5633)
}

/// Function-body instructions without a result type (the rest carry [type, result] in words 1-2).
fn no_result(op: u32) -> bool {
    // OpLine, OpFunctionEnd, OpStore and the copies, OpImageWrite, the emits, the barriers, OpAtomicStore, the
    // merges, labels, branches and returns, 317, OpTerminateInvocation, OpDemoteToHelperInvocation (as C lists them)
    matches!(op, 8 | 56 | 62..=64 | 99 | 218 | 219 | 224 | 225 | 228 | 246..=255 | 317 | 4416 | 5380)
}

/// One walk of `pf_pass`: the scan, then the module written. The first walk records in `rec` the block each split
/// block ends in, the second (`last`) points the phis there.
fn pass(
    w: &[u32],
    a: &PoolFbArgs,
    last: Option<&[u32]>,
    mut rec: Option<&mut [u32]>,
) -> Result<Option<PoolFbOut>, String> {
    let nw = w.len();
    let bound32 = w[3];
    let bound = bound32 as usize;
    let mut nb = bound32;
    let mut psc = table(bound, 0u32)?;
    let mut rt = table(bound, 0u32)?;
    let mut dset = table(bound, u32::MAX)?;
    let mut dbind = table(bound, u32::MAX)?;
    let mut ity = table(bound, 0u32)?;
    let mut bi = table(bound, 0u32)?;
    let mut vsc = table(bound, 0u32)?;
    let mut pool = table(bound, false)?;
    let (mut t_u32, mut t_bool, mut p_uni_u32, mut model) = (0u32, 0u32, 0u32, u32::MAX);
    // (1.3 on: StorageBuffer and Block; before: Uniform and BufferBlock)
    let (scb, blk) = if w[1] >= 0x10300 {
        (SC_STORAGE_BUFFER, DEC_BLOCK)
    } else {
        (SC_UNIFORM, DEC_BUFFER_BLOCK)
    };
    let (mut vtx, mut mem_writes, mut has_early, mut depth_mode, mut aspec) =
        (false, false, false, false, false);
    let (mut kill, mut nsites) = (0usize, 0usize);
    let (mut first_fn, mut first_annot, mut last_ep) = (nw, nw, nw);
    // What the rewrite needs: types, the pool's variables, the sites, and whether a pixel shader's tests can run early
    let mut i = 5;
    while i < nw {
        let (op, len) = (w[i] & 0xffff, w[i] >> 16);
        let l = len as usize;
        if l == 0 || l > nw - i {
            return Err(format!("bad instruction at word {i}"));
        }
        let x = &w[i..i + l];
        if op == OP_ENTRY_POINT && len >= 3 {
            last_ep = i;
            if model == u32::MAX {
                model = x[1];
            } else if model != x[1] {
                return Err("entry points of two execution models".into());
            }
            if x[1] <= 3 {
                vtx = true;
            }
        } else if op == OP_EXECUTION_MODE && len >= 3 {
            if x[2] == EM_EARLY_FRAGMENT_TESTS {
                has_early = true;
            }
            if x[2] == EM_DEPTH_REPLACING || (14..=16).contains(&x[2]) {
                depth_mode = true;
            }
        } else if op == OP_DECORATE && len >= 4 && x[1] < bound32 {
            let id = x[1] as usize;
            match x[2] {
                DEC_DESCRIPTOR_SET => dset[id] = x[3],
                DEC_BINDING => dbind[id] = x[3],
                DEC_BUILTIN => bi[id] = x[3].wrapping_add(1),
                DEC_SPEC_ID if x[3] == a.alpha_spec => aspec = true,
                _ => {}
            }
        } else if op == OP_TYPE_INT && len >= 4 && x[1] < bound32 {
            ity[x[1] as usize] = x[2] | if x[3] != 0 { 0x100 } else { 0 };
            if x[2] == 32 && x[3] == 0 && t_u32 == 0 {
                t_u32 = x[1];
            }
        } else if op == OP_TYPE_BOOL && len >= 2 && t_bool == 0 {
            t_bool = x[1];
        } else if (op == OP_TYPE_POINTER || op == OP_TYPE_FORWARD_POINTER)
            && len >= 3
            && x[1] < bound32
        {
            psc[x[1] as usize] = x[2].wrapping_add(1);
            if op == OP_TYPE_POINTER
                && len >= 4
                && x[2] == scb
                && x[3] != 0
                && x[3] == t_u32
                && p_uni_u32 == 0
            {
                p_uni_u32 = x[1];
            }
        } else if op == OP_VARIABLE && len >= 4 && x[2] < bound32 {
            let id = x[2] as usize;
            rt[id] = x[1];
            vsc[id] = x[3].wrapping_add(1);
            if dset[id] == a.set && dbind[id] == a.tex_binding {
                pool[id] = true;
            }
        } else if matches!(
            op,
            OP_CONSTANT | OP_SPEC_CONSTANT | OP_CONSTANT_NULL | OP_UNDEF
        ) && len >= 3
            && x[2] < bound32
        {
            rt[x[2] as usize] = x[1];
        }
        if is_annot(op) && first_annot == nw {
            first_annot = i;
        }
        if op == OP_FUNCTION && first_fn == nw {
            first_fn = i;
        }
        if first_fn < nw {
            // a function's body
            if matches!(op, OP_KILL | OP_TERMINATE_INVOCATION | OP_DEMOTE) {
                kill += 1;
            }
            if op == OP_IMAGE_WRITE {
                mem_writes = true;
            } else if mem_write(op) && len >= 2 {
                let p = if matches!(
                    op,
                    OP_STORE | OP_COPY_MEMORY | OP_COPY_MEMORY_SIZED | OP_ATOMIC_STORE
                ) {
                    x[1]
                } else if len >= 4 {
                    x[3]
                } else {
                    0
                };
                // (a pointer of unknown class: counted as memory)
                let t = if p < bound32 { rt[p as usize] } else { bound32 };
                let sc = if t < bound32 && psc[t as usize] != 0 {
                    psc[t as usize] - 1
                } else {
                    SC_UNIFORM
                };
                if sc_mem(sc) {
                    mem_writes = true;
                }
            }
            if !no_result(op) && len >= 3 && x[2] < bound32 {
                rt[x[2] as usize] = x[1];
            }
            let site = (op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN)
                && len >= 4
                && x[3] < bound32
                && pool[x[3] as usize];
            if site {
                if len != 5 {
                    return Err(format!(
                        "a texture pool access chain with {} indices",
                        len - 4
                    ));
                }
                let t = if x[4] < bound32 { rt[x[4] as usize] } else { 0 };
                if t == 0 || t >= bound32 || ity[t as usize] & 0xff != 32 {
                    return Err("a texture pool index that is not a 32-bit integer".into());
                }
                nsites += 1;
            }
            for (k, &id) in x.iter().enumerate().skip(1) {
                if id < bound32 && pool[id as usize] && !(site && k == 3) && !pf_lit(op, k) {
                    return Err(format!(
                        "the texture pool used by opcode {op}, not a one-index access chain"
                    ));
                }
            }
        }
        i += l;
    }
    if nsites == 0 {
        return Ok(None);
    }
    if model == u32::MAX || first_fn == nw {
        return Err("no entry point or function".into());
    }
    if vtx && a.flags & PN_PSO_PFB_VTX_STORES == 0 {
        return Err(
            "a vertex-pipeline stage on a device without vertexPipelineStoresAndAtomics".into(),
        );
    }
    let exports = depth_mode
        || (1..bound).any(|id| {
            bi[id] != 0
                && vsc[id] == SC_OUTPUT + 1
                && matches!(bi[id] - 1, BI_FRAG_DEPTH | BI_SAMPLE_MASK | BI_STENCIL_REF)
        });
    // Early tests give the result late ones do: kind 1 always, kind 2 when the alpha test is off (its one discard,
    // under the alpha_spec constant, the only one), 0 never
    let kind = if model != MODEL_FRAGMENT || has_early || exports || mem_writes {
        0
    } else if kill == 0 {
        1
    } else if kill == 1 && aspec {
        2
    } else {
        0
    };
    let add_early = a.flags & PN_PSO_PFB_EARLY != 0 && kind != 0;
    let first_annot = first_annot.min(first_fn);
    // New ids, in the same order in both walks: missing types, the buffer's types and variable, the constants; then
    // each site's
    let mk_u32 = if t_u32 != 0 { 0 } else { fresh(&mut nb) };
    let mk_bool = if t_bool != 0 { 0 } else { fresh(&mut nb) };
    if t_u32 == 0 {
        t_u32 = mk_u32;
    }
    if t_bool == 0 {
        t_bool = mk_bool;
    }
    let mk_pu = if p_uni_u32 != 0 && mk_u32 == 0 {
        0
    } else {
        fresh(&mut nb)
    };
    if mk_pu != 0 {
        p_uni_u32 = mk_pu;
    }
    let [rta, st, pst, fbv, c0, c1, c5, c31, cmask] = [(); 9].map(|_| fresh(&mut nb));
    let mut o: Vec<u32> = Vec::new();
    o.try_reserve(nw + 64).map_err(|_| OOM.to_string())?;
    o.extend_from_slice(&w[..5]);
    let (mut cur_orig, mut done, mut ndone, mut in_fn, mut sites) =
        (0u32, [0u32; 16], 0usize, false, 0i32);
    let mut i = 5;
    while i < nw {
        let (op, len) = (w[i] & 0xffff, w[i] >> 16);
        let l = len as usize;
        let ins = &w[i..i + l];
        if op == OP_ENTRY_POINT && w[1] >= 0x10400 {
            // SPIR-V 1.4 on: every global variable the entry point uses is in its interface
            o.push(((len + 1) << 16) | OP_ENTRY_POINT);
            o.extend_from_slice(&ins[1..]);
            o.push(fbv);
            if i == last_ep && add_early {
                o.extend_from_slice(&[
                    (3 << 16) | OP_EXECUTION_MODE,
                    ins[2],
                    EM_EARLY_FRAGMENT_TESTS,
                ]);
            }
            i += l;
            continue;
        }
        if i == first_annot {
            o.extend_from_slice(&[
                (4 << 16) | OP_DECORATE,
                rta,
                DEC_ARRAY_STRIDE,
                4,
                (3 << 16) | OP_DECORATE,
                st,
                blk,
                (5 << 16) | OP_MEMBER_DECORATE,
                st,
                0,
                DEC_OFFSET,
                0,
                (4 << 16) | OP_DECORATE,
                fbv,
                DEC_DESCRIPTOR_SET,
                a.fb_set,
                (4 << 16) | OP_DECORATE,
                fbv,
                DEC_BINDING,
                a.fb_binding,
            ]);
        }
        if i == first_fn {
            if mk_u32 != 0 {
                o.extend_from_slice(&[(4 << 16) | OP_TYPE_INT, mk_u32, 32, 0]);
            }
            if mk_bool != 0 {
                o.extend_from_slice(&[(2 << 16) | OP_TYPE_BOOL, mk_bool]);
            }
            if mk_pu != 0 {
                o.extend_from_slice(&[(4 << 16) | OP_TYPE_POINTER, mk_pu, scb, t_u32]);
            }
            o.extend_from_slice(&[
                (3 << 16) | OP_TYPE_RUNTIME_ARRAY,
                rta,
                t_u32,
                (3 << 16) | OP_TYPE_STRUCT,
                st,
                rta,
                (4 << 16) | OP_TYPE_POINTER,
                pst,
                scb,
                st,
                (4 << 16) | OP_VARIABLE,
                pst,
                fbv,
                scb,
                (4 << 16) | OP_CONSTANT,
                t_u32,
                c0,
                0,
                (4 << 16) | OP_CONSTANT,
                t_u32,
                c1,
                1,
                (4 << 16) | OP_CONSTANT,
                t_u32,
                c5,
                5,
                (4 << 16) | OP_CONSTANT,
                t_u32,
                c31,
                31,
                (4 << 16) | OP_CONSTANT,
                t_u32,
                cmask,
                0xF_FFFF,
            ]);
        }
        if op == OP_FUNCTION {
            in_fn = true;
        } else if op == OP_FUNCTION_END {
            in_fn = false;
        }
        if op == OP_ENTRY_POINT && i == last_ep && add_early {
            // (before 1.4: the mode after the last entry point)
            o.extend_from_slice(ins);
            o.extend_from_slice(&[
                (3 << 16) | OP_EXECUTION_MODE,
                ins[2],
                EM_EARLY_FRAGMENT_TESTS,
            ]);
            i += l;
            continue;
        }
        if op == OP_LABEL {
            // (C reads word 1 even of a one-word label: the next instruction's first word, or past the end, where 0
            // stands in; nothing follows there that could use it)
            cur_orig = w.get(i + 1).copied().unwrap_or(0);
            ndone = 0;
            o.extend_from_slice(ins);
            i += l;
            continue;
        }
        if op == OP_PHI {
            if let Some(last) = last {
                // a parent block that was split ends in its last piece; C copies three words whatever the length
                o.extend((0..3).map(|k| w.get(i + k).copied().unwrap_or(0)));
                let mut k = 3;
                while k + 1 < l {
                    let par = ins[k + 1];
                    o.push(ins[k]);
                    o.push(if par < bound32 && last[par as usize] != 0 {
                        last[par as usize]
                    } else {
                        par
                    });
                    k += 2;
                }
                i += l;
                continue;
            }
        }
        if in_fn
            && (op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN)
            && len == 5
            && ins[3] < bound32
            && pool[ins[3] as usize]
        {
            let x = ins[4];
            if !done[..ndone].contains(&x) {
                if ndone < 16 {
                    done[ndone] = x;
                    ndone += 1;
                }
                sites += 1;
                let mut header = false;
                let mut j = i;
                while j < nw {
                    let oj = w[j] & 0xffff;
                    if oj == OP_LOOP_MERGE {
                        header = true;
                    }
                    if is_term(oj) {
                        break;
                    }
                    j += (w[j] >> 16) as usize;
                }
                let mut iu = x;
                // (x is past the bound only when the pool's variable comes after a chain into it, where C reads past
                // its table: here such an index is bit-cast)
                if rt.get(x as usize) != Some(&t_u32) {
                    iu = fresh(&mut nb);
                    o.extend_from_slice(&[(4 << 16) | OP_BITCAST, t_u32, iu, x]);
                }
                let [m, wi, bt, bit, p] = [(); 5].map(|_| fresh(&mut nb));
                o.extend_from_slice(&[
                    (5 << 16) | OP_BITWISE_AND,
                    t_u32,
                    m,
                    iu,
                    cmask,
                    (5 << 16) | OP_SHIFT_RIGHT_LOGICAL,
                    t_u32,
                    wi,
                    m,
                    c5,
                    (5 << 16) | OP_BITWISE_AND,
                    t_u32,
                    bt,
                    m,
                    c31,
                    (5 << 16) | OP_SHIFT_LEFT_LOGICAL,
                    t_u32,
                    bit,
                    c1,
                    bt,
                    (6 << 16) | OP_ACCESS_CHAIN,
                    p_uni_u32,
                    p,
                    fbv,
                    c0,
                    wi,
                ]);
                if header {
                    // (scope Device, semantics None)
                    let r = fresh(&mut nb);
                    o.extend_from_slice(&[(7 << 16) | OP_ATOMIC_OR, t_u32, r, p, c1, c0, bit]);
                } else {
                    let [old, has, clr, then, lm, r] = [(); 6].map(|_| fresh(&mut nb));
                    o.extend_from_slice(&[
                        (4 << 16) | OP_LOAD,
                        t_u32,
                        old,
                        p,
                        (5 << 16) | OP_BITWISE_AND,
                        t_u32,
                        has,
                        old,
                        bit,
                        (5 << 16) | OP_I_EQUAL,
                        t_bool,
                        clr,
                        has,
                        c0,
                        (3 << 16) | OP_SELECTION_MERGE,
                        lm,
                        0,
                        (4 << 16) | OP_BRANCH_CONDITIONAL,
                        clr,
                        then,
                        lm,
                        (2 << 16) | OP_LABEL,
                        then,
                        (7 << 16) | OP_ATOMIC_OR,
                        t_u32,
                        r,
                        p,
                        c1,
                        c0,
                        bit,
                        (2 << 16) | OP_BRANCH,
                        lm,
                        (2 << 16) | OP_LABEL,
                        lm,
                    ]);
                    if let Some(rec) = rec.as_deref_mut() {
                        if cur_orig < bound32 {
                            rec[cur_orig as usize] = lm;
                        }
                    }
                }
            }
        }
        o.extend_from_slice(ins);
        i += l;
    }
    o[3] = nb;
    Ok(Some(PoolFbOut {
        words: o,
        sites,
        early: if add_early { kind } else { 0 },
    }))
}

/// The module with the feedback code, `Ok(None)` when it reads no pool, or why it cannot take the code (it is then
/// used as it is).
pub fn pool_fb(w: &[u32], a: &PoolFbArgs) -> Result<Option<PoolFbOut>, String> {
    if w.len() < 5 || w[0] != 0x0723_0203 {
        return Err("not SPIR-V".into());
    }
    let mut rec = table(w[3] as usize, 0u32)?;
    if pass(w, a, None, Some(&mut rec))?.is_none() {
        return Ok(None);
    }
    pass(w, a, Some(&rec), None)
}

/// C ABI of [`pool_fb`]. Returns 1 with the rewritten module in `out`, its length in `*out_nw`, the reads given the
/// code in `*sites` and the mode added in `*early`; 0 when the module reads no pool (`err` empty); -3 when it cannot
/// take the code, with the reason in `err` (`errn` bytes, NUL-terminated and cut to fit, as `snprintf`); -2 when
/// `out` is null or `out_cap` too small, with the length needed in `*out_nw` (call again with that much room); -1 on
/// a null `w` or `out_nw`, or a panic. `*sites` and `*early` are 0 unless the module was rewritten; `sites`, `early`
/// and `err` may be null.
///
/// # Safety
/// `w` must point to `nw` readable words, `out` be null or point to `out_cap` writable words, `out_nw` point to a
/// writable `usize`, `sites` and `early` each be null or point to a writable `int32_t`, and `err` be null or point to
/// `errn` writable bytes.
#[unsafe(no_mangle)]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn pn_pso_pool_fb(
    w: *const u32,
    nw: usize,
    set: u32,
    tex_binding: u32,
    fb_set: u32,
    fb_binding: u32,
    flags: u32,
    alpha_spec: u32,
    out: *mut u32,
    out_cap: usize,
    out_nw: *mut usize,
    sites: *mut i32,
    early: *mut i32,
    err: *mut core::ffi::c_char,
    errn: usize,
) -> i32 {
    if w.is_null() || out_nw.is_null() {
        return -1;
    }
    let put_counts = |s: i32, e: i32| {
        // SAFETY: each is null or points to a writable `int32_t` per contract.
        unsafe {
            if !sites.is_null() {
                *sites = s;
            }
            if !early.is_null() {
                *early = e;
            }
        }
    };
    put_counts(0, 0);
    if !err.is_null() && errn > 0 {
        // SAFETY: `err` has room for `errn` > 0 bytes.
        unsafe { *err = 0 };
    }
    // SAFETY: non-null, and `nw` readable words per contract.
    let words = unsafe { core::slice::from_raw_parts(w, nw) };
    let a = PoolFbArgs {
        set,
        tex_binding,
        fb_set,
        fb_binding,
        flags,
        alpha_spec,
    };
    match std::panic::catch_unwind(|| pool_fb(words, &a)) {
        Ok(Ok(Some(o))) => {
            put_counts(o.sites, o.early);
            let n = o.words.len();
            // SAFETY: `out_nw` is non-null and writable per contract.
            unsafe { *out_nw = n };
            if out.is_null() || n > out_cap {
                return -2;
            }
            // SAFETY: `out` has room for `out_cap` >= `n` words and does not overlap `o.words`.
            unsafe { core::ptr::copy_nonoverlapping(o.words.as_ptr(), out, n) };
            1
        }
        Ok(Ok(None)) => 0,
        Ok(Err(why)) => {
            if !err.is_null() && errn > 0 {
                let n = why.len().min(errn - 1);
                // SAFETY: `err` has room for `errn` > `n` bytes.
                unsafe {
                    core::ptr::copy_nonoverlapping(why.as_ptr(), err.cast::<u8>(), n);
                    *err.add(n) = 0;
                }
            }
            -3
        }
        Err(_) => -1,
    }
}
