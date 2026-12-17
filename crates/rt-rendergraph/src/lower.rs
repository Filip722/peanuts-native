// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// Lowers one submission's command records (crates/rt-ir) into planner ops, the way the replay reads
// them: render targets, scissor, program bindings and rasterizer discard carry over from earlier
// submissions of the same queue, exactly as the replay keeps its per-queue state.
//
// Every record becomes exactly one `PlanOp`, so a planner op index is the record's position in the
// submission's walk (JUMP, CALL and END are not records of the walk).

use rt_ir::{
    DISCARD_DS, IrError, OP_ALPHA_REF, OP_BARRIER, OP_BEGIN, OP_BIND_IMG, OP_BIND_PROGRAM,
    OP_BIND_SAMP, OP_BIND_SSBO, OP_BIND_STATE, OP_BIND_TEX, OP_BIND_TEX1, OP_BIND_UBO,
    OP_BIND_UBO_SMALL, OP_BIND_VATTR, OP_BIND_VBUF, OP_BIND_VBUF1, OP_BIND_VSTREAM, OP_BLEND_COLOR,
    OP_CLEAR_COLOR, OP_CLEAR_DS, OP_COPY_STRIDE, OP_DEPTH_CLAMP, OP_DEPTH_RANGE, OP_DISCARD,
    OP_DRAW, OP_DRAW_IDX, OP_FENCE_SYNC, OP_PATCH_SIZE, OP_POLY_OFFSET, OP_PRIM_RESTART,
    OP_PUSH_CONST, OP_RAST_DISCARD, OP_RENDER_COND, OP_REPORT_COUNTER, OP_RESET_COUNTER,
    OP_SCISSOR, OP_SET_RT, OP_SET_SAMP_POOL, OP_SET_TEX_POOL, OP_SIGNAL_EVENT, OP_STENCIL,
    OP_TF_BIND, OP_TF_STATE, OP_TILED_CACHE, OP_UPDATE_UB, OP_VIEWPORTS, OP_VP_SWIZZLE,
    OP_WAIT_EVENT, OP_WAIT_SYNC, PBindProgram, PBindState, PClearColor, PClearDs, PDiscard, PDraw,
    PDrawIdx, PRastDiscard, PRenderCond, PScissor, PSetRt, PTfState, PUpdateUb, Record,
};

use crate::plan::{
    AttId, COLORS_UNKNOWN, ClearTarget, DiscardTarget, PlanOp, Rect, RtSet, SkeletonConfig,
    SkeletonPlan, plan_skeleton,
};

/// Stages a program has, by NVN stage bit (vertex 0, fragment 1, geometry 2, tess control 3,
/// tess evaluation 4, compute 5, task 6, mesh 7).
pub(crate) const STAGE_FRAGMENT: u32 = 1;
pub(crate) const STAGE_COMPUTE: u32 = 5;
const STAGES: usize = 8;
/// More records than this in one submission is taken for a broken walk (the IR view itself stops
/// at 2^26); it bounds the memory one submission's lowering can take.
pub(crate) const MAX_LOWERED_OPS: usize = 1 << 22;

/// What the replay knows about a program bound for draws.
#[derive(Copy, Clone, Debug, Default, PartialEq, Eq)]
pub struct ProgramFacts {
    /// The replay's stable identity of the program: its own copy of the program together with
    /// its serial (what `nvn_prog_bound_gone` retires by), never the record's pointer.
    pub key: u64,
    /// NVN stage bits whose shader writes memory: storage or atomic access, and a geometry shader
    /// with transform feedback output (the replay's `draw_writes`).
    pub writing_stages: u32,
    /// The vertex shader has a transform feedback layout, so its draws capture while transform
    /// feedback is on. The replay's side may fold in what it can tell at bind time (buffers
    /// bound with a size); refusals at draw time (full buffers, device limits, staging, mesh
    /// draws) stay runtime and show as mismatches.
    pub tf_capture: bool,
    /// The replay could tell the facts without side effects (its shaders were resolved before);
    /// a draw with an unknown program makes the comparison uncertain.
    pub known: bool,
}

/// The facts only the replay can supply, asked once per record that carries an object reference
/// (never per draw).
pub trait Facts {
    /// The planner's identity of a render-target record: image serials, views, extents, layers,
    /// format channels and depth/stencil aspects, and the pass extent (the smallest attachment).
    fn targets(&mut self, rt: &PSetRt) -> RtSet;
    /// A program bind for NVN `stages`: the stages it really binds (the replay's rule for programs
    /// without a vertex shader) and the program's facts; `None` unbinds those stages.
    fn bind(&mut self, prog: u64, stages: u32) -> (u32, Option<ProgramFacts>);
    /// Whether the replay issues an indirect-count multi-draw of `n` records `stride` bytes apart
    /// as one native multi-draw (`vka_mdi_gpu`); its later records then record nothing.
    fn mdi_gpu(&self, _indexed: bool, _prim: i32, _n: u32, _stride: u32) -> bool {
        false
    }
}

/// What the replay's `vka_mdi_gpu` depends on, per submission.
#[derive(Copy, Clone, Debug, Default, PartialEq, Eq)]
pub struct MdiGpu {
    /// Bit 0: plain multi-draws can, bit 1: indexed ones can (0: never, as with the switch off).
    pub kinds: u32,
    /// The device's `maxDrawIndirectCount`.
    pub max_draws: u32,
}

impl MdiGpu {
    /// `vka_mdi_gpu`: a native topology (no line loop, quads or unknown primitive, which the
    /// replay expands one record at a time), a count the device takes and a usable stride.
    pub fn issues(&self, indexed: bool, prim: i32, n: u32, stride: u32) -> bool {
        let expanded = !(0..=0xe).contains(&prim) || prim == 2 || prim == 7;
        let min_stride = if indexed { 20 } else { 16 };
        self.kinds >> u32::from(indexed) & 1 != 0
            && !expanded
            && n != 0
            && n <= self.max_draws
            && stride >= min_stride
            && stride & 3 == 0
    }
}

/// The render condition (`OP_RENDER_COND`) as far as the stream decides it.
#[derive(Copy, Clone, Debug, Default, PartialEq, Eq)]
pub enum RenderCond {
    /// Draws and clears run (mode 2, or no condition).
    #[default]
    Draw,
    /// Draws and clears are skipped (mode 3): clears do not even run their preparation.
    Skip,
    /// Decided by counters in memory at replay time (modes 0 and 1).
    Unknown,
}

/// The replay's per-queue state that outlives a submission.
#[derive(Copy, Clone, Debug, Default, PartialEq)]
pub struct QueueState {
    pub targets: Option<RtSet>,
    pub scissor: Option<[i32; 4]>,
    pub programs: [Option<ProgramFacts>; STAGES],
    pub rast_discard: bool,
    /// The colour write mask (`OP_BIND_STATE` kind 2: 4 bits per target), `None` until bound
    /// and after a malformed walk.
    pub chmask: Option<u32>,
    /// `rast_discard` may be wrong (a malformed walk) until the next `OP_RAST_DISCARD`.
    pub discard_unsure: bool,
    pub render_cond: RenderCond,
    /// Transform feedback is on (Begin or Resume, until End or Pause).
    pub tf_active: bool,
    /// A draw captured since the last Begin, End or Pause.
    pub tf_captured: bool,
    /// An earlier walk stopped at a malformed record, where the replay may have gone on: the
    /// state is only a prefix of the replay's until the next `OP_SET_RT`.
    pub stale: bool,
    /// How the replay decided the render condition in force, when the submission that set it
    /// reported it (`COND_*` bits).
    pub cond_outcome: Option<u8>,
}

impl QueueState {
    /// The replay drops a finalized program from every queue's bindings (`vka_rp_prog_forget`);
    /// that is not in the record stream, so the replay's side calls this.
    pub fn forget_program(&mut self, key: u64) {
        for p in &mut self.programs {
            if p.is_some_and(|f| f.key == key) {
                *p = None;
            }
        }
    }

    /// The colour slots a draw may write: those its write mask enables, none with rasterizer
    /// discard. A superset: the fragment outputs (program facts, task 1.6) would narrow it.
    /// shortcut: the replay keeps the state of 8 queues (`NQS`) and starts an evicted queue over
    /// (mask all on, discard off) while this keeps 256; mirror its eviction before C1 is on.
    fn colors(&self) -> u8 {
        if self.rast_discard && !self.discard_unsure {
            return 0;
        }
        let Some(m) = self.chmask else {
            return COLORS_UNKNOWN;
        };
        (0..8)
            .filter(|i| m >> (4 * i) & 0xf != 0)
            .fold(0, |c, i| c | 1 << i)
    }

    /// After a malformed walk the replay may have applied records this walk did not see: the
    /// write mask and the discard state are no longer known.
    fn forget_draw_state(&mut self) {
        self.chmask = None;
        self.discard_unsure = true;
    }

    fn draw_writes(&self) -> bool {
        self.programs.iter().enumerate().any(|(st, p)| {
            let st = st as u32;
            p.is_some_and(|p| {
                !(st == STAGE_FRAGMENT && self.rast_discard) && p.writing_stages >> st & 1 != 0
            })
        })
    }
}

/// One submission, lowered.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Lowered {
    pub ops: Vec<PlanOp>,
    /// Distinct target sets; `PlanOp::SetRt` indexes into it.
    pub targets: Vec<RtSet>,
    /// The queue's targets when the submission begins.
    pub initial: Option<u32>,
    /// Records that make the comparison uncertain (`uncertain_why` says why); 0 = it can compare.
    pub uncertain: u32,
    /// Why it is uncertain: `UNCERTAIN_*` bits.
    pub uncertain_why: u32,
    /// Render conditions from memory met in this submission, in record order; the replay reports
    /// how it decided each (`resolve`).
    pub conds: u32,
    /// Clears and draws under such a condition: (op index, condition, is a clear).
    pub cond_ops: Vec<(u32, u32, bool)>,
    /// The condition in force, when this submission set it.
    cur_cond: Option<u32>,
}

/// `OP_BIND_STATE` kind of the colour write mask (vka_draw.c `vka_state_op` case 2).
const BIND_STATE_CHMASK: i32 = 2;

/// How the replay decided one render condition: its draws run, its clears run, and the GPU
/// decides the draws (`DM_VK_RC_GPU`: the replay may still fall back to the record-time answer
/// later in the block, so such a condition cannot be planned).
pub(crate) const COND_DRAWS: u8 = 1 << 0;
pub(crate) const COND_CLEARS: u8 = 1 << 1;
pub(crate) const COND_GPU: u8 = 1 << 2;

/// The queue was stale (a malformed walk or a queue reset before this submission).
pub(crate) const UNCERTAIN_STALE: u32 = 1 << 0;
/// A clear or draw under a render condition only memory decides, whose outcome the replay did not
/// report, could not be paired, or left to the GPU.
pub(crate) const UNCERTAIN_RENDER_COND: u32 = 1 << 1;
/// A draw with a program whose shaders the replay had not resolved (`ProgramFacts::known`).
pub(crate) const UNCERTAIN_PROGRAM: u32 = 1 << 2;
/// More pass ends than the comparison keeps (set by the shadow, not by lowering).
pub(crate) const UNCERTAIN_DROPPED: u32 = 1 << 3;
/// Names of the `UNCERTAIN_*` bits, in bit order.
pub(crate) const UNCERTAIN_NAMES: [&str; 4] = ["stale", "render_cond", "program", "dropped"];
const _: () = assert!(UNCERTAIN_DROPPED == 1 << (UNCERTAIN_NAMES.len() - 1)); // a new bit needs its name

/// Why a submission could not be lowered.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum LowerError {
    Ir(IrError),
    /// More than `MAX_LOWERED_OPS` records.
    TooLong,
}

impl Lowered {
    fn doubt(&mut self, why: u32) {
        self.uncertain += 1;
        self.uncertain_why |= why;
    }

    fn intern(&mut self, rt: RtSet) -> u32 {
        let i = self
            .targets
            .iter()
            .position(|t| *t == rt)
            .unwrap_or_else(|| {
                self.targets.push(rt);
                self.targets.len() - 1
            });
        u32::try_from(i).unwrap_or(u32::MAX)
    }

    /// The clears and draws under conditions the replay skipped become state, as the replay calls
    /// neither path for them. False when the outcomes do not match the conditions met.
    pub fn resolve(&mut self, outcomes: &[u8]) -> bool {
        if outcomes.len() != self.conds as usize {
            return false;
        }
        for &(i, c, clear) in &self.cond_ops {
            let runs = if clear { COND_CLEARS } else { COND_DRAWS };
            if outcomes[c as usize] & runs == 0 {
                self.ops[i as usize] = PlanOp::State;
            }
        }
        true
    }

    /// The condition of this submission still in force at its end, if it set one from memory.
    pub fn cond_in_force(&self) -> Option<u32> {
        self.cur_cond
    }

    /// The pass skeleton of this submission.
    pub fn plan(&self, cfg: SkeletonConfig) -> SkeletonPlan {
        plan_skeleton(&self.ops, &self.targets, self.initial, cfg)
    }
}

/// The replay's `scissored()`: the scissor (if any) clamped to the attachment's level.
fn scissored(att: &AttId, sc: Option<[i32; 4]>) -> Rect {
    let full = Rect {
        x: 0,
        y: 0,
        w: att.width,
        h: att.height,
    };
    let Some([x, y, w, h]) = sc else {
        return full;
    };
    let x0 = i64::from(x.max(0));
    let y0 = i64::from(y.max(0));
    let x1 = (i64::from(x) + i64::from(w)).min(i64::from(att.width));
    let y1 = (i64::from(y) + i64::from(h)).min(i64::from(att.height));
    if x1 <= x0 || y1 <= y0 {
        return Rect::default();
    }
    Rect {
        x: x0 as i32,
        y: y0 as i32,
        w: (x1 - x0) as u32,
        h: (y1 - y0) as u32,
    }
}

/// A clear the replay drops after its preparation step: lowered with an empty rectangle, so the
/// planner still runs the preparation (ending a pass over other targets) and then drops it.
fn dropped(target: ClearTarget) -> PlanOp {
    PlanOp::Clear {
        target,
        rect: Rect::default(),
        layers: 0,
        masked: false,
    }
}

fn clear_color(q: &QueueState, c: &PClearColor) -> PlanOp {
    let slot = if (0..8).contains(&c.index) {
        c.index as u8
    } else {
        8
    };
    let target = ClearTarget::Color(slot);
    let att = q
        .targets
        .filter(|rt| slot < rt.n_colors)
        .and_then(|rt| rt.colors.get(usize::from(slot)).copied().flatten());
    let Some(att) = att else {
        return dropped(target);
    };
    let mask = c.mask as u32;
    if mask == 0 {
        return dropped(target);
    }
    PlanOp::Clear {
        target,
        rect: scissored(&att, q.scissor),
        layers: att.layers,
        masked: mask & att.channels != att.channels,
    }
}

fn clear_ds(q: &QueueState, c: &PClearDs) -> PlanOp {
    let Some((rt, att)) = q.targets.and_then(|rt| rt.depth.map(|d| (rt, d))) else {
        return dropped(ClearTarget::DepthStencil {
            depth: false,
            stencil: false,
        });
    };
    let sm = (c.stencil_mask as u32) & 0xff;
    let masked = sm != 0 && sm != 0xff && rt.stencil_aspect;
    let depth = c.depth_mask != 0 && rt.depth_aspect;
    let stencil = masked || (sm == 0xff && rt.stencil_aspect);
    PlanOp::Clear {
        target: ClearTarget::DepthStencil { depth, stencil },
        rect: scissored(&att, q.scissor),
        layers: att.layers,
        masked,
    }
}

/// Records that never end a pass: the replay's own list (`exec`) and what `vka_state_op` takes.
fn is_state(op: u32) -> bool {
    matches!(
        op,
        OP_BEGIN
            | OP_SIGNAL_EVENT
            | OP_REPORT_COUNTER
            | OP_FENCE_SYNC
            | OP_RENDER_COND
            | OP_RESET_COUNTER
            | OP_WAIT_EVENT
            | OP_WAIT_SYNC
            | OP_COPY_STRIDE
            | OP_ALPHA_REF
            | OP_BIND_IMG
            | OP_BIND_SAMP
            | OP_BIND_SSBO
            | OP_BIND_STATE
            | OP_BIND_TEX
            | OP_BIND_TEX1
            | OP_BIND_UBO
            | OP_BIND_UBO_SMALL
            | OP_BIND_VATTR
            | OP_BIND_VBUF
            | OP_BIND_VBUF1
            | OP_BIND_VSTREAM
            | OP_BLEND_COLOR
            | OP_DEPTH_CLAMP
            | OP_DEPTH_RANGE
            | OP_PATCH_SIZE
            | OP_POLY_OFFSET
            | OP_PRIM_RESTART
            | OP_PUSH_CONST
            | OP_SET_SAMP_POOL
            | OP_SET_TEX_POOL
            | OP_STENCIL
            | OP_TF_BIND
            | OP_VIEWPORTS
            | OP_VP_SWIZZLE
    )
}

fn lower_one(
    r: &Record<'_>,
    q: &mut QueueState,
    facts: &mut impl Facts,
    out: &mut Lowered,
) -> PlanOp {
    if r.op == OP_SET_RT {
        q.stale = false;
    }
    if q.stale {
        out.doubt(UNCERTAIN_STALE);
    }
    // the replay's mdi_rest: a later record of a multi-draw the GPU issues whole is skipped
    // before anything else, so it is no draw at all
    let mdi = match r.op {
        OP_DRAW => {
            let d = r.read::<PDraw>();
            (d.mdi_cnt != 0 && d.mdi_i > 0)
                .then(|| facts.mdi_gpu(false, d.prim, d.mdi_n.into(), d.mdi_stride.into()))
        }
        OP_DRAW_IDX => {
            let d = r.read::<PDrawIdx>();
            (d.mdi_cnt != 0 && d.mdi_i > 0)
                .then(|| facts.mdi_gpu(true, d.prim, d.mdi_n.into(), d.mdi_stride.into()))
        }
        _ => None,
    };
    if mdi == Some(true) {
        return PlanOp::State;
    }
    match r.op {
        OP_SET_RT => {
            let rt = facts.targets(&r.read::<PSetRt>());
            q.targets = Some(rt);
            PlanOp::SetRt(out.intern(rt))
        }
        OP_SCISSOR => {
            let s = r.read::<PScissor>();
            q.scissor = Some([s.x, s.y, s.w, s.h]);
            PlanOp::State
        }
        OP_BIND_PROGRAM => {
            let b = r.read::<PBindProgram>();
            let (mask, prog) = facts.bind(b.prog, b.stages as u32);
            for st in 0..STAGES as u32 {
                if st != STAGE_COMPUTE && mask >> st & 1 != 0 {
                    q.programs[st as usize] = prog;
                }
            }
            PlanOp::State
        }
        OP_RAST_DISCARD => {
            q.rast_discard = r.read::<PRastDiscard>().on != 0;
            q.discard_unsure = false;
            PlanOp::State
        }
        OP_BIND_STATE => {
            let b = r.read::<PBindState>();
            if b.kind == BIND_STATE_CHMASK {
                q.chmask = Some(u32::from_le_bytes([
                    b.bytes[0], b.bytes[1], b.bytes[2], b.bytes[3],
                ]));
            }
            PlanOp::State
        }
        OP_RENDER_COND => {
            let c = r.read::<PRenderCond>();
            q.render_cond = match c.mode {
                3 => RenderCond::Skip,
                m if m >= 2 => RenderCond::Draw,
                _ => RenderCond::Unknown,
            };
            q.cond_outcome = None;
            out.cur_cond = (q.render_cond == RenderCond::Unknown).then(|| {
                out.conds += 1;
                out.conds - 1
            });
            PlanOp::State
        }
        OP_TF_STATE => {
            let what = r.read::<PTfState>().what;
            match what {
                0 => {
                    q.tf_active = true;
                    q.tf_captured = false;
                    PlanOp::State
                }
                3 => {
                    q.tf_active = true;
                    PlanOp::State
                }
                _ => {
                    q.tf_active = false;
                    if std::mem::take(&mut q.tf_captured) {
                        PlanOp::TfEnd
                    } else {
                        PlanOp::State
                    }
                }
            }
        }
        OP_CLEAR_COLOR | OP_CLEAR_DS | OP_DRAW | OP_DRAW_IDX => match q.render_cond {
            // The replay calls neither the clear nor the draw path: no preparation, no pass.
            RenderCond::Skip => PlanOp::State,
            cond => {
                if cond == RenderCond::Unknown {
                    let clear = r.op != OP_DRAW && r.op != OP_DRAW_IDX;
                    let runs = if clear { COND_CLEARS } else { COND_DRAWS };
                    match out.cur_cond {
                        // shortcut: what a skipped draw would have done to the queue state (TF
                        // capture) stays applied; resolve this when TF games show mismatches
                        Some(c) => {
                            let i = u32::try_from(out.ops.len()).unwrap_or(u32::MAX);
                            out.cond_ops.push((i, c, clear));
                        }
                        // set by an earlier submission: its outcome was reported there
                        None => match q.cond_outcome {
                            Some(o) if o & COND_GPU != 0 => out.doubt(UNCERTAIN_RENDER_COND),
                            Some(o) if o & runs == 0 => return PlanOp::State,
                            Some(_) => {}
                            None => out.doubt(UNCERTAIN_RENDER_COND),
                        },
                    }
                }
                match r.op {
                    OP_CLEAR_COLOR => clear_color(q, &r.read::<PClearColor>()),
                    OP_CLEAR_DS => clear_ds(q, &r.read::<PClearDs>()),
                    _ => {
                        if q.programs.iter().flatten().any(|p| !p.known) {
                            out.doubt(UNCERTAIN_PROGRAM);
                        }
                        let vertex = q.programs[0];
                        if q.tf_active && vertex.is_some_and(|p| p.tf_capture) {
                            q.tf_captured = true;
                        }
                        PlanOp::Draw {
                            storage_writes: q.draw_writes(),
                            colors: q.colors(),
                            // shortcut: L6 candidates need blend, depth/stencil, scissor/viewport
                            // and the program's discard / sample mask (program facts, task 1.6)
                            overwrites: 0,
                        }
                    }
                }
            }
        },
        OP_BARRIER => PlanOp::Barrier,
        OP_UPDATE_UB => PlanOp::UpdateUb {
            len: u32::try_from(r.read::<PUpdateUb>().size).unwrap_or(u32::MAX),
        },
        OP_DISCARD => {
            let d = r.read::<PDiscard>();
            let target = if d.kind == DISCARD_DS {
                DiscardTarget::DepthStencil
            } else if (0..8).contains(&d.index) {
                DiscardTarget::Color(d.index as u8)
            } else {
                DiscardTarget::None
            };
            PlanOp::Discard(target)
        }
        OP_TILED_CACHE => PlanOp::TiledCache,
        op if is_state(op) => PlanOp::State,
        // What `vka_state_op` refuses ends the pass: dispatch, DLSS, clear_tex, clear_buf, the
        // B2B/B2T/T2B/T2T copies, draw_tex, and any op it does not know.
        _ => PlanOp::Work,
    }
}

/// Lowers one submission's records. On a malformed walk the records before it stay applied to the
/// queue state, as the replay applies them; the replay may also go on where this walk stops (a
/// CALL to an unknown segment, a short record), so the queue is marked `stale` and its later
/// submissions count as uncertain until the next `OP_SET_RT`.
pub fn lower<'a>(
    records: impl IntoIterator<Item = Result<Record<'a>, IrError>>,
    facts: &mut impl Facts,
    q: &mut QueueState,
) -> Result<Lowered, LowerError> {
    lower_capped(records, facts, q, MAX_LOWERED_OPS)
}

fn lower_capped<'a>(
    records: impl IntoIterator<Item = Result<Record<'a>, IrError>>,
    facts: &mut impl Facts,
    q: &mut QueueState,
    cap: usize,
) -> Result<Lowered, LowerError> {
    let mut out = Lowered::default();
    if let Some(rt) = q.targets {
        out.initial = Some(out.intern(rt));
    }
    for r in records {
        if out.ops.len() >= cap {
            q.stale = true;
            q.forget_draw_state();
            return Err(LowerError::TooLong);
        }
        let r = r.map_err(|e| {
            q.stale = true;
            q.forget_draw_state();
            LowerError::Ir(e)
        })?;
        let op = lower_one(&r, q, facts, &mut out);
        out.ops.push(op);
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::plan::{EndCause, Load, SLOT_DEPTH, SLOT_STENCIL};
    use rt_ir::{OP_DISPATCH, OP_END, Payload, SubmissionView};
    use std::collections::HashMap;

    const W: u32 = 1280;
    const H: u32 = 720;
    const STORE_PROG: u64 = 0x5000;
    const FS_STORE_PROG: u64 = 0x6000;
    const TF_PROG: u64 = 0x7000;
    const UNKNOWN_PROG: u64 = 0x8000;

    struct Mock;

    impl Facts for Mock {
        fn targets(&mut self, rt: &PSetRt) -> RtSet {
            let mut r = RtSet {
                n_colors: rt.n.clamp(0, 8) as u8,
                width: W,
                height: H,
                layers: 1,
                ..Default::default()
            };
            for i in 0..usize::from(r.n_colors) {
                if rt.color[i] != 0 {
                    r.colors[i] = Some(AttId {
                        serial: rt.color[i],
                        view: 1,
                        width: W,
                        height: H,
                        layers: 1,
                        channels: 0xf,
                    });
                }
            }
            if rt.depth != 0 {
                r.depth = Some(AttId {
                    serial: rt.depth,
                    view: 2,
                    width: W,
                    height: H,
                    layers: 1,
                    channels: 0,
                });
                r.depth_aspect = true;
                r.stencil_aspect = true;
            }
            r
        }

        fn bind(&mut self, prog: u64, stages: u32) -> (u32, Option<ProgramFacts>) {
            let writing_stages = match prog {
                STORE_PROG => 1 << 0,
                FS_STORE_PROG => 1 << STAGE_FRAGMENT,
                _ => 0,
            };
            let facts = ProgramFacts {
                key: prog,
                writing_stages,
                tf_capture: prog == TF_PROG,
                known: prog != UNKNOWN_PROG,
            };
            (stages, (prog != 0).then_some(facts))
        }
    }

    fn bytes<T: Payload>(p: &T) -> Vec<u8> {
        // SAFETY: payload types are plain data without padding the schema does not name.
        unsafe { std::slice::from_raw_parts((p as *const T).cast::<u8>(), size_of::<T>()) }.to_vec()
    }

    fn rec(op: u32, payload: &[u8]) -> Vec<u8> {
        let size = (8 + payload.len()).div_ceil(8) * 8;
        let mut v = Vec::with_capacity(size);
        v.extend_from_slice(&op.to_le_bytes());
        v.extend_from_slice(&(size as u32).to_le_bytes());
        v.extend_from_slice(payload);
        v.resize(size, 0);
        v
    }

    fn zeroed<T: Payload>() -> T {
        // SAFETY: payload types are plain data; all-zero is a valid value.
        unsafe { std::mem::zeroed() }
    }

    fn set_rt(color: u64, depth: u64) -> Vec<u8> {
        let mut p: PSetRt = zeroed();
        p.n = 1;
        p.color[0] = color;
        p.depth = depth;
        rec(OP_SET_RT, &bytes(&p))
    }

    fn clear_color(mask: i32) -> Vec<u8> {
        let mut p: PClearColor = zeroed();
        p.mask = mask;
        rec(OP_CLEAR_COLOR, &bytes(&p))
    }

    fn clear_ds(depth_mask: i32, stencil_mask: i32) -> Vec<u8> {
        let mut p: PClearDs = zeroed();
        p.depth_mask = depth_mask;
        p.stencil_mask = stencil_mask;
        rec(OP_CLEAR_DS, &bytes(&p))
    }

    fn scissor(x: i32, y: i32, w: i32, h: i32) -> Vec<u8> {
        let p = PScissor { x, y, w, h };
        rec(OP_SCISSOR, &bytes(&p))
    }

    fn bind(prog: u64, stages: i32) -> Vec<u8> {
        let mut p: PBindProgram = zeroed();
        p.prog = prog;
        p.stages = stages;
        rec(OP_BIND_PROGRAM, &bytes(&p))
    }

    fn draw() -> Vec<u8> {
        rec(OP_DRAW, &[0u8; 64])
    }

    fn simple(op: u32) -> Vec<u8> {
        rec(op, &[0u8; 64])
    }

    fn lower_seg(parts: &[Vec<u8>], q: &mut QueueState) -> Result<Lowered, LowerError> {
        let mut seg: Vec<u8> = parts.concat();
        seg.extend(rec(OP_END, &[]));
        let segs: HashMap<u64, &[u8]> = HashMap::from([(0x1000u64, seg.as_slice())]);
        let handles = [0x1000u64];
        let view = SubmissionView::new(&handles, &segs);
        lower(view.ops(), &mut Mock, q)
    }

    fn turnip() -> SkeletonConfig {
        SkeletonConfig::default()
    }

    #[test]
    fn a_whole_clear_folds_into_the_load_op() {
        let mut q = QueueState::default();
        let l = lower_seg(&[set_rt(7, 0), clear_color(0xf), draw()], &mut q).unwrap();
        assert_eq!(l.ops.len(), 3, "one planner op per record");
        let p = l.plan(turnip());
        assert_eq!(p.passes.len(), 1);
        assert_eq!(p.passes[0].load[0], Load::Clear);
    }

    #[test]
    fn a_scissored_clear_is_late_and_a_scissor_outside_drops_it() {
        let mut q = QueueState::default();
        let ops = [
            set_rt(7, 0),
            scissor(10, 10, 100, 100),
            clear_color(0xf),
            draw(),
        ];
        let p = lower_seg(&ops, &mut q).unwrap().plan(turnip());
        assert_eq!(p.passes[0].late_clears, 1);
        let mut q = QueueState::default();
        let ops = [
            set_rt(7, 0),
            scissor(2000, 0, 10, 10),
            clear_color(0xf),
            draw(),
        ];
        let p = lower_seg(&ops, &mut q).unwrap().plan(turnip());
        assert_eq!((p.passes[0].late_clears, p.clears_outside), (0, 0));
    }

    #[test]
    fn a_channel_masked_clear_goes_outside() {
        let mut q = QueueState::default();
        let p = lower_seg(&[set_rt(7, 0), draw(), clear_color(0x7), draw()], &mut q)
            .unwrap()
            .plan(turnip());
        assert_eq!(p.passes.len(), 2);
        assert_eq!(p.passes[0].end, EndCause::Clear);
        assert_eq!(p.clears_outside, 1);
    }

    #[test]
    fn a_clear_of_an_unbound_slot_or_with_no_mask_is_dropped() {
        let mut q = QueueState::default();
        let p = lower_seg(&[set_rt(7, 0), clear_color(0), draw()], &mut q)
            .unwrap()
            .plan(turnip());
        assert_eq!(p.passes[0].load[0], Load::Load);
        let mut q = QueueState::default();
        let mut c: PClearColor = zeroed();
        c.index = 3;
        c.mask = 0xf;
        let ops = [set_rt(7, 0), rec(OP_CLEAR_COLOR, &bytes(&c)), draw()];
        let p = lower_seg(&ops, &mut q).unwrap().plan(turnip());
        assert_eq!((p.passes[0].late_clears, p.clears_outside), (0, 0));
    }

    #[test]
    fn depth_and_stencil_clears_follow_the_replay() {
        let mut q = QueueState::default();
        let p = lower_seg(&[set_rt(7, 9), clear_ds(1, 0xff), draw()], &mut q)
            .unwrap()
            .plan(turnip());
        assert_eq!(p.passes[0].load[SLOT_DEPTH], Load::Clear);
        assert_eq!(p.passes[0].load[SLOT_STENCIL], Load::Clear);
        let mut q = QueueState::default();
        let p = lower_seg(&[set_rt(7, 9), draw(), clear_ds(1, 0x0f), draw()], &mut q)
            .unwrap()
            .plan(turnip());
        assert_eq!(p.clears_outside, 2, "stencil drawn, depth cleared outside");
        let mut q = QueueState::default();
        let p = lower_seg(&[set_rt(7, 0), draw(), clear_ds(1, 0xff), draw()], &mut q)
            .unwrap()
            .plan(turnip());
        assert_eq!(p.passes.len(), 1, "no depth attachment: dropped");
    }

    #[test]
    fn storage_writes_of_the_bound_program_end_the_pass_at_a_barrier() {
        let mut q = QueueState::default();
        let ops = [
            set_rt(7, 0),
            bind(STORE_PROG, 0x1f),
            draw(),
            simple(OP_BARRIER),
            draw(),
        ];
        let p = lower_seg(&ops, &mut q).unwrap().plan(turnip());
        assert_eq!(p.passes.len(), 2);
        assert_eq!(p.passes[0].end, EndCause::Barrier);
        // A fragment-only writer does not write while rasterization is discarded.
        let mut q = QueueState::default();
        let discard = rec(OP_RAST_DISCARD, &bytes(&PRastDiscard { on: 1 }));
        let ops = [
            set_rt(7, 0),
            bind(FS_STORE_PROG, 0x1f),
            discard,
            draw(),
            simple(OP_BARRIER),
            draw(),
        ];
        let p = lower_seg(&ops, &mut q).unwrap().plan(turnip());
        assert_eq!(p.passes.len(), 1);
    }

    #[test]
    fn work_ops_end_the_pass_and_state_ops_do_not() {
        let mut q = QueueState::default();
        let ops = [
            set_rt(7, 0),
            draw(),
            simple(OP_TF_STATE),
            simple(OP_WAIT_SYNC),
            draw(),
            simple(OP_DISPATCH),
            draw(),
        ];
        let p = lower_seg(&ops, &mut q).unwrap().plan(turnip());
        assert_eq!(p.passes.len(), 2);
        assert_eq!(p.passes[0].end, EndCause::Work);
        assert_eq!(p.passes[0].draws, 2);
    }

    #[test]
    fn a_large_inline_update_ends_the_pass() {
        let mut q = QueueState::default();
        let mut u: PUpdateUb = zeroed();
        u.size = 70_000;
        let ops = [set_rt(7, 0), draw(), rec(OP_UPDATE_UB, &bytes(&u)), draw()];
        let p = lower_seg(&ops, &mut q).unwrap().plan(turnip());
        assert_eq!(p.passes[0].end, EndCause::Ub);
    }

    #[test]
    fn targets_scissor_and_programs_carry_into_the_next_submission() {
        let mut q = QueueState::default();
        lower_seg(
            &[
                set_rt(7, 0),
                scissor(10, 10, 100, 100),
                bind(STORE_PROG, 0x1f),
            ],
            &mut q,
        )
        .unwrap();
        let l = lower_seg(
            &[clear_color(0xf), draw(), simple(OP_BARRIER), draw()],
            &mut q,
        )
        .unwrap();
        assert!(l.initial.is_some());
        let p = l.plan(turnip());
        assert_eq!(
            p.passes[0].late_clears, 1,
            "the scissor from the earlier submission"
        );
        assert_eq!(
            p.passes[0].end,
            EndCause::Barrier,
            "the storage-writing program is still bound"
        );
    }

    #[test]
    fn a_malformed_walk_keeps_what_was_applied_before_it() {
        let mut q = QueueState::default();
        let mut bad = set_rt(8, 0);
        bad[4] = 3; // size below 8
        let r = lower_seg(&[set_rt(7, 0), scissor(1, 2, 3, 4), bad], &mut q);
        assert!(matches!(r, Err(LowerError::Ir(_))));
        assert_eq!(
            q.targets.map(|t| t.colors[0].map(|a| a.serial)),
            Some(Some(7))
        );
        assert_eq!(q.scissor, Some([1, 2, 3, 4]));
        assert!(q.stale);
        let l = lower_seg(&[draw(), set_rt(7, 0), draw()], &mut q).unwrap();
        assert_eq!(l.uncertain, 1, "uncertain until the next OP_SET_RT");
        assert_eq!(l.uncertain_why, UNCERTAIN_STALE);
        assert!(!q.stale);
    }

    #[test]
    fn a_draw_with_an_unknown_program_makes_the_submission_uncertain() {
        let mut q = QueueState::default();
        let l = lower_seg(&[set_rt(7, 0), bind(UNKNOWN_PROG, 0x1f), draw()], &mut q).unwrap();
        assert_eq!(l.uncertain, 1);
        assert_eq!(l.uncertain_why, UNCERTAIN_PROGRAM);
        let mut q = QueueState::default();
        let l = lower_seg(&[set_rt(7, 0), bind(STORE_PROG, 0x1f), draw()], &mut q).unwrap();
        assert_eq!(l.uncertain, 0);
    }

    fn tf(what: i32) -> Vec<u8> {
        let mut p: PTfState = zeroed();
        p.what = what;
        rec(OP_TF_STATE, &bytes(&p))
    }

    #[test]
    fn a_transform_feedback_end_after_a_capture_ends_the_pass() {
        let mut q = QueueState::default();
        let ops = [
            set_rt(7, 0),
            bind(TF_PROG, 0x1f),
            tf(0),
            draw(),
            tf(1),
            draw(),
        ];
        let p = lower_seg(&ops, &mut q).unwrap().plan(turnip());
        assert_eq!(p.passes.len(), 2);
        assert_eq!(p.passes[0].end, EndCause::Tf);
        // No capture since Begin: End does nothing.
        let mut q = QueueState::default();
        let ops = [
            set_rt(7, 0),
            bind(STORE_PROG, 0x1f),
            tf(0),
            draw(),
            tf(1),
            draw(),
        ];
        assert_eq!(
            lower_seg(&ops, &mut q).unwrap().plan(turnip()).passes.len(),
            1
        );
        // Pause after a capture ends the pass; the capture after Resume ends it again at End.
        let mut q = QueueState::default();
        let ops = [
            set_rt(7, 0),
            bind(TF_PROG, 0x1f),
            tf(0),
            draw(),
            tf(2),
            tf(3),
            draw(),
            tf(1),
        ];
        let p = lower_seg(&ops, &mut q).unwrap().plan(turnip());
        assert_eq!(p.passes.len(), 2);
        assert_eq!(p.passes[0].end, EndCause::Tf);
        assert_eq!(p.passes[1].end, EndCause::Tf);
    }

    fn render_cond(mode: i32) -> Vec<u8> {
        let mut p: PRenderCond = zeroed();
        p.mode = mode;
        rec(OP_RENDER_COND, &bytes(&p))
    }

    #[test]
    fn a_skipping_render_condition_skips_clears_and_draws_without_preparation() {
        let mut q = QueueState::default();
        let ops = [
            set_rt(7, 0),
            draw(),
            set_rt(8, 0),
            render_cond(3),
            clear_color(0xf),
            draw(),
            render_cond(2),
            set_rt(7, 0),
            draw(),
        ];
        let p = lower_seg(&ops, &mut q).unwrap().plan(turnip());
        assert_eq!(
            p.passes.len(),
            1,
            "the skipped clear for other targets did not end the pass"
        );
        assert_eq!(p.passes[0].draws, 2);
        assert_eq!(p.clears_outside, 0);
    }

    #[test]
    fn a_render_condition_from_memory_waits_for_the_replays_outcome() {
        let mut q = QueueState::default();
        let mut l = lower_seg(
            &[set_rt(7, 0), render_cond(0), clear_color(0xf), draw()],
            &mut q,
        )
        .unwrap();
        assert_eq!((l.uncertain, l.conds), (0, 1));
        assert_eq!(l.cond_ops, vec![(2, 0, true), (3, 0, false)]);
        assert_eq!(
            q.render_cond,
            RenderCond::Unknown,
            "it carries into the next submission"
        );
        assert!(!l.resolve(&[]), "one outcome per condition");
        let mut skipped = l.clone();
        assert!(skipped.resolve(&[0]));
        assert_eq!(skipped.ops[2..], [PlanOp::State, PlanOp::State]);
        assert!(
            l.resolve(&[COND_DRAWS]),
            "the clear is skipped, the draw runs"
        );
        assert_eq!(l.ops[2], PlanOp::State);
        assert!(matches!(l.ops[3], PlanOp::Draw { .. }));

        // set by an earlier submission: its outcome was reported there
        let l = lower_seg(&[draw()], &mut q).unwrap();
        assert_eq!((l.uncertain_why, l.conds), (UNCERTAIN_RENDER_COND, 0));
    }

    #[test]
    fn a_draw_writes_the_colour_slots_its_write_mask_enables() {
        let chmask = |m: u32| {
            let mut b: PBindState = zeroed();
            b.kind = BIND_STATE_CHMASK;
            b.bytes[..4].copy_from_slice(&m.to_le_bytes());
            rec(OP_BIND_STATE, &bytes(&b))
        };
        let colors = |l: &Lowered| match l.ops.last() {
            Some(PlanOp::Draw { colors, .. }) => *colors,
            o => panic!("not a draw: {o:?}"),
        };
        let mut q = QueueState::default();
        let l = lower_seg(&[set_rt(7, 0), draw()], &mut q).unwrap();
        assert_eq!(colors(&l), COLORS_UNKNOWN, "no mask bound yet");
        // targets 0 and 2 (one channel of 2 is enough), not 1
        let l = lower_seg(&[chmask(0x0000_010f), draw()], &mut q).unwrap();
        assert_eq!(colors(&l), 0b101);
        let mut r: PRastDiscard = zeroed();
        r.on = 1;
        let l = lower_seg(&[rec(OP_RAST_DISCARD, &bytes(&r)), draw()], &mut q).unwrap();
        assert_eq!(colors(&l), 0, "rasterizer discard writes no colour");
        // after a malformed walk neither the mask nor the discard is known
        q.forget_draw_state();
        let l = lower_seg(&[set_rt(7, 0), draw()], &mut q).unwrap();
        assert_eq!(colors(&l), COLORS_UNKNOWN);
        let l = lower_seg(&[chmask(0), draw()], &mut q).unwrap();
        assert_eq!(colors(&l), 0, "a mask of 0 writes nothing");
    }

    #[test]
    fn mdi_gpu_follows_the_replays_rule() {
        let m = MdiGpu {
            kinds: 1,
            max_draws: 100,
        };
        assert!(m.issues(false, 4, 10, 16));
        assert!(!m.issues(true, 4, 10, 20), "indexed not supported here");
        assert!(!m.issues(false, 7, 10, 16), "quads are expanded");
        assert!(!m.issues(false, 2, 10, 16), "line loops are expanded");
        assert!(
            !m.issues(false, 0x20, 10, 16),
            "an unknown primitive is expanded"
        );
        assert!(!m.issues(false, 4, 0, 16));
        assert!(!m.issues(false, 4, 101, 16));
        assert!(!m.issues(false, 4, 10, 12));
        assert!(!m.issues(false, 4, 10, 18));
        assert!(m.issues(false, 4, 100, 16), "up to the device's count");
        assert!(!m.issues(false, -1, 10, 16));
        let indexed = MdiGpu {
            kinds: 2,
            max_draws: 100,
        };
        assert!(indexed.issues(true, 4, 10, 20) && !indexed.issues(false, 4, 10, 16));
        assert!(MdiGpu::default().kinds == 0 && !MdiGpu::default().issues(false, 4, 1, 16));
    }

    #[test]
    fn later_records_of_a_gpu_multi_draw_are_no_draws() {
        struct Gpu;
        impl Facts for Gpu {
            fn targets(&mut self, rt: &PSetRt) -> RtSet {
                Mock.targets(rt)
            }
            fn bind(&mut self, prog: u64, stages: u32) -> (u32, Option<ProgramFacts>) {
                Mock.bind(prog, stages)
            }
            fn mdi_gpu(&self, indexed: bool, prim: i32, n: u32, stride: u32) -> bool {
                MdiGpu {
                    kinds: 3,
                    max_draws: 64,
                }
                .issues(indexed, prim, n, stride)
            }
        }
        let rec_i = |i: i32| {
            let mut d: PDraw = zeroed();
            d.prim = 4;
            d.mdi_cnt = 0x9000;
            d.mdi_i = i;
            d.mdi_n = 8;
            d.mdi_stride = 16;
            rec(OP_DRAW, &bytes(&d))
        };
        let mut seg: Vec<u8> = [set_rt(7, 0), rec_i(0), rec_i(1), rec_i(2)].concat();
        seg.extend(rec(OP_END, &[]));
        let segs: HashMap<u64, &[u8]> = HashMap::from([(0x1000u64, seg.as_slice())]);
        let handles = [0x1000u64];
        let mut q = QueueState::default();
        let l = lower(SubmissionView::new(&handles, &segs).ops(), &mut Gpu, &mut q).unwrap();
        assert!(
            matches!(l.ops[1], PlanOp::Draw { .. }),
            "the first record draws them all"
        );
        assert_eq!(l.ops[2..], [PlanOp::State, PlanOp::State]);
        // the replay draws each record when the GPU cannot (Mock: never)
        let l = lower(
            SubmissionView::new(&handles, &segs).ops(),
            &mut Mock,
            &mut q,
        )
        .unwrap();
        assert!(l.ops[1..].iter().all(|o| matches!(o, PlanOp::Draw { .. })));
    }

    #[test]
    fn a_carried_render_condition_follows_the_reported_outcome() {
        let mut q = QueueState::default();
        let l = lower_seg(&[set_rt(7, 0), render_cond(0)], &mut q).unwrap();
        assert_eq!(l.cond_in_force(), Some(0));
        // its submission's done carries this; clears run, draws are skipped
        q.cond_outcome = Some(COND_CLEARS);
        let l = lower_seg(&[clear_color(0xf), draw()], &mut q).unwrap();
        assert_eq!(l.uncertain, 0);
        assert!(matches!(l.ops[0], PlanOp::Clear { .. }));
        assert_eq!(l.ops[1], PlanOp::State);
        // the GPU decided it: the replay may still fall back, so it cannot be planned
        q.cond_outcome = Some(COND_DRAWS | COND_GPU);
        let l = lower_seg(&[draw()], &mut q).unwrap();
        assert_eq!(l.uncertain_why, UNCERTAIN_RENDER_COND);
        // a condition the stream decides ends the memory one: nothing to report or carry
        let l = lower_seg(&[render_cond(2), draw()], &mut q).unwrap();
        assert_eq!(
            (l.conds, l.cond_in_force(), q.cond_outcome),
            (0, None, None)
        );
        assert_eq!(l.uncertain, 0);
    }

    #[test]
    fn a_forgotten_program_no_longer_counts_as_bound() {
        let mut q = QueueState::default();
        lower_seg(&[set_rt(7, 0), bind(STORE_PROG, 0x1f)], &mut q).unwrap();
        q.forget_program(STORE_PROG);
        let p = lower_seg(&[draw(), simple(OP_BARRIER), draw()], &mut q)
            .unwrap()
            .plan(turnip());
        assert_eq!(p.passes.len(), 1);
    }

    #[test]
    fn too_many_records_are_refused() {
        let mut q = QueueState::default();
        let mut seg: Vec<u8> = [set_rt(7, 0), draw(), draw(), draw()].concat();
        seg.extend(rec(OP_END, &[]));
        let segs: HashMap<u64, &[u8]> = HashMap::from([(0x1000u64, seg.as_slice())]);
        let handles = [0x1000u64];
        let view = SubmissionView::new(&handles, &segs);
        assert_eq!(
            lower_capped(view.ops(), &mut Mock, &mut q, 3),
            Err(LowerError::TooLong)
        );
    }
}
