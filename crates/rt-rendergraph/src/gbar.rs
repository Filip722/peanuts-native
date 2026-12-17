// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// The game's barriers outside draw passes, as the narrowest Vulkan barrier that keeps NVN's
// ordering. The replay's hook (vka_gbar.c) runs it through the `pn_rg_gbar_*` functions on a
// `PnRgGbar` it keeps. It was the C of vka_gbar.h with its host test (t_android_gbar.c), which
// the exhaustive test below replaces.
//
// NVN orders the work before a barrier against the work after it. A full barrier (every stage,
// every write to every read) drains a tiler's whole GPU; between two small compute dispatches
// that costs about 8 us on Adreno. A game barrier taken outside a draw pass is therefore left
// pending while everything recorded since the last full barrier is a dispatch or a state
// command, and the next command decides it:
// - a dispatch: compute writes to compute reads and writes (`Barrier::Narrow`), with indirect
//   reads when the barrier asked for indirect data or the dispatch is indirect;
// - any other work: compute writes to every later command (`Barrier::Settle`), before that work;
// - a full barrier: covers it.
// After a narrow barrier the compute work before it is still owed to the later non-compute work
// of the same stretch (settle once), and to an indirect dispatch whose indirect reads the narrow
// barrier did not cover (`Barrier::Indirect`, once). A game barrier with nothing recorded since
// the last barrier is merged.

use crate::vk_bits::{
    PN_RG_ACC_MEM_READ, PN_RG_ACC_MEM_WRITE, PN_RG_ACC_SHADER_WRITE, PN_RG_STAGE_ALL_COMMANDS,
    PN_RG_STAGE_COMPUTE_SHADER,
};

/// NVN_BARRIER_ORDER_INDIRECT_DATA_BIT.
pub(crate) const NVN_ORDER_INDIRECT_DATA: u32 = 0x8;

/// What was recorded since the last barrier.
#[derive(Copy, Clone, Debug, PartialEq, Eq)]
enum Since {
    /// Nothing since the last full or narrow barrier.
    Nothing,
    /// Dispatches (and state) only.
    Compute,
    /// Other work, or not known.
    Other,
}

/// A command about to be recorded.
#[derive(Copy, Clone, Debug, PartialEq, Eq)]
pub enum Cmd {
    State,
    Dispatch,
    DispatchIndirect,
    /// Draws, a pass's begin or end, clears, copies, fills, updates, blits, other barriers.
    Work,
    /// A full barrier.
    Full,
}

/// The barrier to record before a command.
#[derive(Copy, Clone, Debug, PartialEq, Eq)]
pub enum Barrier {
    None,
    /// Compute writes to compute reads and writes (and indirect reads when `indirect`).
    Narrow {
        indirect: bool,
    },
    /// Compute writes to indirect-command reads.
    Indirect,
    /// Compute writes to every later command.
    Settle,
}

/// A host pipeline barrier as a command kind (`HostBarrier::classify`).
#[derive(Copy, Clone, Debug, PartialEq, Eq)]
pub enum HostBarrier {
    /// Work of its own: what is pending is recorded before it.
    Work,
    /// Covers what is pending, as a full barrier.
    Full,
    /// Leaves nothing since unordered: the caller records it and starts over from nothing.
    SinceNone,
}

/// Counters: game barriers recorded full, narrow, merged; settle barriers (pending, owed);
/// indirect ones.
#[derive(Copy, Clone, Debug, Default, PartialEq, Eq)]
pub struct GameBarrierStats {
    pub full: u64,
    pub narrow: u64,
    pub merged: u64,
    pub settled: u64,
    pub owed: u64,
    pub indirect: u64,
}

/// The state of one command buffer. Invariant: something is pending or owed only while every
/// command since the last full barrier is a dispatch or a state command.
#[derive(Copy, Clone, Debug, PartialEq, Eq)]
pub struct GameBarriers {
    since: Since,
    pending: bool,
    /// A narrow barrier was recorded and the non-compute work after it still needs one.
    owed: bool,
    /// ... and it covered indirect reads.
    owed_indirect: bool,
    /// The pending barriers' NVN bits, or-ed.
    bits: u32,
    pub stats: GameBarrierStats,
}

impl Default for GameBarriers {
    /// A new command buffer: what came before it is not known.
    fn default() -> Self {
        Self {
            since: Since::Other,
            pending: false,
            owed: false,
            owed_indirect: false,
            bits: 0,
            stats: GameBarrierStats::default(),
        }
    }
}

impl GameBarriers {
    /// A new command buffer (the counters stay).
    pub fn reset(&mut self) {
        *self = Self {
            stats: self.stats,
            ..Self::default()
        };
    }

    /// A game barrier outside a draw pass. `narrow`: the narrow path is on
    /// (`DM_VK_BAR_NARROW`). true: taken, nothing to record now; false: the caller records a
    /// full barrier now (and then `cmd(Cmd::Full)`).
    pub fn game(&mut self, bits: u32, narrow: bool) -> bool {
        if !narrow || self.since == Since::Other {
            self.stats.full += 1;
            return false;
        }
        if self.pending || self.since == Since::Nothing {
            self.stats.merged += 1;
            if self.pending {
                self.bits |= bits;
            }
            return true;
        }
        self.pending = true;
        self.bits = bits;
        true
    }

    /// A command about to be recorded: the barrier to record before it.
    pub fn cmd(&mut self, cmd: Cmd) -> Barrier {
        match cmd {
            Cmd::State => Barrier::None,
            Cmd::Full => {
                *self = Self {
                    since: Since::Nothing,
                    stats: self.stats,
                    ..Self::default()
                };
                Barrier::None
            }
            Cmd::Dispatch | Cmd::DispatchIndirect => {
                let di = cmd == Cmd::DispatchIndirect;
                let mut r = Barrier::None;
                if self.pending {
                    let indirect = di || self.bits & NVN_ORDER_INDIRECT_DATA != 0;
                    self.pending = false;
                    self.bits = 0;
                    self.owed = true;
                    self.owed_indirect = indirect;
                    self.since = Since::Nothing;
                    self.stats.narrow += 1;
                    r = Barrier::Narrow { indirect };
                } else if di && self.owed && !self.owed_indirect {
                    self.owed_indirect = true;
                    self.stats.indirect += 1;
                    r = Barrier::Indirect;
                }
                if self.since == Since::Nothing {
                    self.since = Since::Compute;
                }
                r
            }
            Cmd::Work => {
                let mut r = Barrier::None;
                if self.pending || self.owed {
                    r = Barrier::Settle;
                    if self.pending {
                        self.stats.settled += 1;
                    } else {
                        self.stats.owed += 1;
                    }
                    self.pending = false;
                    self.owed = false;
                    self.owed_indirect = false;
                    self.bits = 0;
                }
                self.since = Since::Other;
                r
            }
        }
    }

    /// After a host barrier classified `HostBarrier::SinceNone` was recorded.
    pub fn since_nothing(&mut self) {
        self.since = Since::Nothing;
    }
}

const STAGE_COMPUTE: u32 = PN_RG_STAGE_COMPUTE_SHADER;
const STAGE_ALL: u32 = PN_RG_STAGE_ALL_COMMANDS;
const ACC_SHADER_WRITE: u32 = PN_RG_ACC_SHADER_WRITE;
const ACC_MEM_READ: u32 = PN_RG_ACC_MEM_READ;
const ACC_MEM_WRITE: u32 = PN_RG_ACC_MEM_WRITE;

impl HostBarrier {
    /// A host pipeline barrier (stages `src` -> `dst`, accesses, `others`: buffer or image
    /// barriers beside it) as a command kind. `scoped` (`DM_VK_BAR_SCOPED`, default on): one to
    /// ALL_COMMANDS reads and writes is full also from compute shader writes, and any other one
    /// to ALL_COMMANDS reads and writes without other barriers leaves nothing since unordered.
    /// Off: only ALL_COMMANDS to ALL_COMMANDS from every write to every read is full.
    pub fn classify(
        src: u32,
        dst: u32,
        src_acc: u32,
        dst_acc: u32,
        others: bool,
        scoped: bool,
    ) -> Self {
        let rw = ACC_MEM_READ | ACC_MEM_WRITE;
        if !scoped {
            return if src == STAGE_ALL
                && dst == STAGE_ALL
                && src_acc & ACC_MEM_WRITE != 0
                && dst_acc & rw == rw
            {
                HostBarrier::Full
            } else {
                HostBarrier::Work
            };
        }
        if dst != STAGE_ALL || dst_acc & rw != rw || src_acc == 0 {
            return HostBarrier::Work;
        }
        if (src == STAGE_ALL && src_acc & ACC_MEM_WRITE != 0)
            || (src & STAGE_COMPUTE != 0 && src_acc & ACC_SHADER_WRITE != 0)
        {
            return HostBarrier::Full;
        }
        if others {
            HostBarrier::Work
        } else {
            HostBarrier::SinceNone
        }
    }
}

/// A command's kind for `pn_rg_gbar_cmd` (`Cmd`).
pub const PN_RG_GBAR_C_STATE: u32 = 0;
pub const PN_RG_GBAR_C_DISPATCH: u32 = 1;
pub const PN_RG_GBAR_C_DISPATCH_IND: u32 = 2;
pub const PN_RG_GBAR_C_WORK: u32 = 3;
pub const PN_RG_GBAR_C_FULL: u32 = 4;
/// The barrier to record before it (`Barrier`): none, compute to compute (with indirect reads
/// when `pn_rg_gbar_cmd` says so), compute to indirect reads, compute to every later command.
pub const PN_RG_GBAR_B_NONE: u32 = 0;
pub const PN_RG_GBAR_B_NARROW: u32 = 1;
pub const PN_RG_GBAR_B_INDIRECT: u32 = 2;
pub const PN_RG_GBAR_B_SETTLE: u32 = 3;
/// A host barrier's kind (`HostBarrier`).
pub const PN_RG_GBAR_H_WORK: u32 = 0;
pub const PN_RG_GBAR_H_FULL: u32 = 1;
pub const PN_RG_GBAR_H_SINCE_NONE: u32 = 2;

/// `GameBarrierStats` as the replay keeps them.
#[repr(C)]
#[derive(Copy, Clone, Debug, Default, PartialEq, Eq)]
pub struct PnRgGbarStats {
    pub full: u64,
    pub narrow: u64,
    pub merged: u64,
    pub settled: u64,
    pub owed: u64,
    pub indirect: u64,
}

/// `GameBarriers` as the replay keeps it (one, for the command buffer it records). All zero is
/// a valid state (nothing recorded since a barrier); `pn_rg_gbar_reset` starts a command buffer.
#[repr(C)]
#[derive(Copy, Clone, Debug, Default, PartialEq, Eq)]
pub struct PnRgGbar {
    /// 0 nothing, 1 dispatches only, 2 other work or not known.
    pub since: u8,
    pub pending: bool,
    pub owed: bool,
    pub owed_indirect: bool,
    pub bits: u32,
    pub stats: PnRgGbarStats,
}

impl From<&PnRgGbar> for GameBarriers {
    fn from(g: &PnRgGbar) -> Self {
        let s = g.stats;
        Self {
            since: match g.since {
                0 => Since::Nothing,
                1 => Since::Compute,
                _ => Since::Other,
            },
            pending: g.pending,
            owed: g.owed,
            owed_indirect: g.owed_indirect,
            bits: g.bits,
            stats: GameBarrierStats {
                full: s.full,
                narrow: s.narrow,
                merged: s.merged,
                settled: s.settled,
                owed: s.owed,
                indirect: s.indirect,
            },
        }
    }
}

impl From<&GameBarriers> for PnRgGbar {
    fn from(g: &GameBarriers) -> Self {
        let s = g.stats;
        Self {
            since: match g.since {
                Since::Nothing => 0,
                Since::Compute => 1,
                Since::Other => 2,
            },
            pending: g.pending,
            owed: g.owed,
            owed_indirect: g.owed_indirect,
            bits: g.bits,
            stats: PnRgGbarStats {
                full: s.full,
                narrow: s.narrow,
                merged: s.merged,
                settled: s.settled,
                owed: s.owed,
                indirect: s.indirect,
            },
        }
    }
}

/// Runs `f` on the replay's state at `g` (nothing when null).
fn with_gbar<R: Default>(g: *mut PnRgGbar, f: impl FnOnce(&mut GameBarriers) -> R) -> R {
    // SAFETY: the callers' contract: `g` null or a valid, exclusively used `PnRgGbar`.
    let Some(g) = (unsafe { g.as_mut() }) else {
        return R::default();
    };
    let mut s = GameBarriers::from(&*g);
    let r = f(&mut s);
    *g = PnRgGbar::from(&s);
    r
}

/// A new command buffer: what came before it is not known (the counters stay).
///
/// # Safety
/// `g` null or a valid `PnRgGbar` no other call uses meanwhile.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_rg_gbar_reset(g: *mut PnRgGbar) {
    with_gbar(g, |s| s.reset());
}

/// A game barrier outside a draw pass (`GameBarriers::game`). true: taken; false: the caller
/// records a full barrier now (also its answer when `narrow` is off, which counts it full).
///
/// # Safety
/// As `pn_rg_gbar_reset`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_rg_gbar_game(g: *mut PnRgGbar, bits: u32, narrow: bool) -> bool {
    with_gbar(g, |s| s.game(bits, narrow))
}

/// A command of kind `PN_RG_GBAR_C_*` about to be recorded: the `PN_RG_GBAR_B_*` barrier to
/// record before it; `*indirect` (when not null): a narrow one also covers indirect reads.
///
/// # Safety
/// As `pn_rg_gbar_reset`; `indirect` null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_rg_gbar_cmd(g: *mut PnRgGbar, kind: u32, indirect: *mut bool) -> u32 {
    let cmd = match kind {
        PN_RG_GBAR_C_STATE => Cmd::State,
        PN_RG_GBAR_C_DISPATCH => Cmd::Dispatch,
        PN_RG_GBAR_C_DISPATCH_IND => Cmd::DispatchIndirect,
        PN_RG_GBAR_C_FULL => Cmd::Full,
        _ => Cmd::Work,
    };
    let (b, ind) = with_gbar(g, |s| match s.cmd(cmd) {
        Barrier::None => (PN_RG_GBAR_B_NONE, false),
        Barrier::Narrow { indirect } => (PN_RG_GBAR_B_NARROW, indirect),
        Barrier::Indirect => (PN_RG_GBAR_B_INDIRECT, true),
        Barrier::Settle => (PN_RG_GBAR_B_SETTLE, false),
    });
    // SAFETY: null or writable per this function's contract.
    if let Some(i) = unsafe { indirect.as_mut() } {
        *i = ind;
    }
    b
}

/// After a host barrier classified `PN_RG_GBAR_H_SINCE_NONE` was recorded.
///
/// # Safety
/// As `pn_rg_gbar_reset`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_rg_gbar_since_nothing(g: *mut PnRgGbar) {
    with_gbar(g, |s| s.since_nothing());
}

/// A host pipeline barrier's kind (`HostBarrier::classify`): `PN_RG_GBAR_H_*`.
#[unsafe(no_mangle)]
pub extern "C" fn pn_rg_gbar_host(
    src: u32,
    dst: u32,
    src_acc: u32,
    dst_acc: u32,
    others: bool,
    scoped: bool,
) -> u32 {
    match HostBarrier::classify(src, dst, src_acc, dst_acc, others, scoped) {
        HostBarrier::Work => PN_RG_GBAR_H_WORK,
        HostBarrier::Full => PN_RG_GBAR_H_FULL,
        HostBarrier::SinceNone => PN_RG_GBAR_H_SINCE_NONE,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A command buffer after its first full barrier.
    fn fresh() -> GameBarriers {
        let mut g = GameBarriers::default();
        g.cmd(Cmd::Full);
        g
    }

    const NARROW: Barrier = Barrier::Narrow { indirect: false };
    const NARROW_IND: Barrier = Barrier::Narrow { indirect: true };

    #[test]
    fn a_barrier_between_dispatches_is_compute_to_compute_at_the_next() {
        let mut g = fresh();
        g.cmd(Cmd::Dispatch);
        assert!(g.game(0, true));
        assert_eq!(g.cmd(Cmd::State), Barrier::None);
        assert_eq!(g.cmd(Cmd::Dispatch), NARROW);
        assert_eq!((g.stats.narrow, g.stats.full), (1, 0));
    }

    #[test]
    fn indirect_data_or_an_indirect_dispatch_covers_indirect_reads() {
        let mut g = fresh();
        g.cmd(Cmd::Dispatch);
        g.game(NVN_ORDER_INDIRECT_DATA, true);
        assert_eq!(g.cmd(Cmd::Dispatch), NARROW_IND);
        let mut g = fresh();
        g.cmd(Cmd::Dispatch);
        g.game(0, true);
        assert_eq!(g.cmd(Cmd::DispatchIndirect), NARROW_IND);
        // an indirect dispatch after a narrow barrier without them: indirect reads, once
        let mut g = fresh();
        g.cmd(Cmd::Dispatch);
        g.game(0, true);
        g.cmd(Cmd::Dispatch);
        assert_eq!(g.cmd(Cmd::DispatchIndirect), Barrier::Indirect);
        assert_eq!(g.cmd(Cmd::DispatchIndirect), Barrier::None);
    }

    #[test]
    fn other_work_settles_what_is_pending_or_owed_once() {
        let mut g = fresh();
        g.cmd(Cmd::Dispatch);
        g.game(0, true);
        assert_eq!(g.cmd(Cmd::Work), Barrier::Settle);
        assert_eq!(g.stats.settled, 1);
        let mut g = fresh();
        g.cmd(Cmd::Dispatch);
        g.game(0, true);
        g.cmd(Cmd::Dispatch);
        assert_eq!(g.cmd(Cmd::Work), Barrier::Settle);
        assert_eq!(g.stats.owed, 1);
        assert_eq!(g.cmd(Cmd::Work), Barrier::None);
        // a game barrier after other work is full
        assert!(!g.game(0, true));
        assert_eq!(g.stats.full, 1);
    }

    #[test]
    fn a_full_barrier_covers_what_is_pending_or_owed() {
        let mut g = fresh();
        g.cmd(Cmd::Dispatch);
        g.game(0, true);
        g.cmd(Cmd::Full);
        assert_eq!(g.cmd(Cmd::Work), Barrier::None);
        let mut g = fresh();
        g.cmd(Cmd::Dispatch);
        g.game(0, true);
        g.cmd(Cmd::Dispatch);
        g.cmd(Cmd::Full);
        assert_eq!(g.cmd(Cmd::Work), Barrier::None);
    }

    #[test]
    fn barriers_with_nothing_between_them_merge() {
        let mut g = fresh();
        g.cmd(Cmd::Dispatch);
        g.game(0, true);
        g.game(NVN_ORDER_INDIRECT_DATA, true);
        assert_eq!(g.cmd(Cmd::Dispatch), NARROW_IND);
        assert_eq!(g.stats.merged, 1);
        let mut g = fresh();
        assert!(g.game(0, true));
        assert_eq!(g.stats.merged, 1, "right after a full barrier");
        assert_eq!(g.cmd(Cmd::Dispatch), Barrier::None);
    }

    #[test]
    fn a_run_of_emitters_gets_one_narrow_barrier_each() {
        let mut g = fresh();
        for _ in 0..100 {
            g.cmd(Cmd::Dispatch);
            g.game(0, true);
        }
        assert_eq!((g.stats.narrow, g.stats.full, g.stats.merged), (99, 0, 0));
        assert_eq!(g.cmd(Cmd::Work), Barrier::Settle);
    }

    #[test]
    fn unknown_history_or_the_switch_off_is_full() {
        let mut g = GameBarriers::default();
        assert!(
            !g.game(0, true),
            "a new command buffer before its first full barrier"
        );
        let mut g = fresh();
        g.cmd(Cmd::Dispatch);
        assert!(!g.game(0, false));
        assert_eq!(g.stats.full, 1);
        g.reset();
        assert_eq!(g.stats.full, 1, "the counters stay");
        assert!(!g.game(0, true));
    }

    #[test]
    fn host_barriers_scoped_and_as_before() {
        use HostBarrier as H;
        let (all, cs, xfer, color) = (STAGE_ALL, STAGE_COMPUTE, 0x1000, 0x400);
        let (rw, xw, cw) = (ACC_MEM_READ | ACC_MEM_WRITE, 0x1000, 0x100);
        for scoped in [true, false] {
            assert_eq!(
                H::classify(all, all, ACC_MEM_WRITE, rw, false, scoped),
                H::Full
            );
        }
        assert_eq!(
            H::classify(cs, all, ACC_SHADER_WRITE, rw, false, true),
            H::Full
        );
        assert_eq!(
            H::classify(cs, all, ACC_SHADER_WRITE, rw, false, false),
            H::Work
        );
        assert_eq!(
            H::classify(cs, all, ACC_SHADER_WRITE, rw, true, true),
            H::Full
        );
        assert_eq!(H::classify(xfer, all, xw, rw, false, true), H::SinceNone);
        assert_eq!(H::classify(color, all, cw, rw, false, true), H::SinceNone);
        assert_eq!(H::classify(xfer, all, xw, rw, false, false), H::Work);
        assert_eq!(H::classify(color, all, cw, rw, false, false), H::Work);
        assert_eq!(H::classify(xfer, all, xw, rw, true, true), H::Work);
        assert_eq!(H::classify(all, xfer, rw, xw, false, true), H::Work);
        assert_eq!(H::classify(xfer, xfer, xw, xw, false, true), H::Work);
        assert_eq!(H::classify(xfer, all, 0, rw, false, true), H::Work);
        assert_eq!(
            H::classify(xfer, all, xw, ACC_MEM_READ, false, true),
            H::Work
        );
        // as the replay applies it: scoped COMPUTE->ALL settles a pending barrier; off, the
        // pending one is recorded before it, then it is other work
        let apply = |scoped| {
            let mut g = fresh();
            g.cmd(Cmd::Dispatch);
            assert!(g.game(0, true), "pending before COMPUTE->ALL");
            let kind = match H::classify(cs, all, ACC_SHADER_WRITE, rw, false, scoped) {
                H::Full => Cmd::Full,
                _ => Cmd::Work,
            };
            (g.cmd(kind), g.stats.settled, g.since)
        };
        assert_eq!(apply(true), (Barrier::None, 0, Since::Nothing));
        assert_eq!(apply(false), (Barrier::Settle, 1, Since::Other));
        // a scoped barrier to ALL leaves nothing since: the next game barrier is taken
        let mut g = fresh();
        g.cmd(Cmd::Dispatch);
        g.cmd(Cmd::Work);
        g.since_nothing();
        g.cmd(Cmd::Dispatch);
        assert!(g.game(0, true));
        assert_eq!(g.stats.full, 0);
    }

    // ---------- The exhaustive check: NVN's ordering holds for every short sequence ----------

    const ST_C: u8 = 1; // compute
    const ST_I: u8 = 2; // indirect-command read
    const ST_ALL: u8 = 7; // anything

    #[derive(Copy, Clone, PartialEq)]
    enum Ev {
        State,
        Disp,
        DispInd,
        Work,
        Full,
        Game,
        GameInd,
    }
    const EVS: [Ev; 7] = [
        Ev::State,
        Ev::Disp,
        Ev::DispInd,
        Ev::Work,
        Ev::Full,
        Ev::Game,
        Ev::GameInd,
    ];

    #[derive(Copy, Clone)]
    enum Item {
        Bar(u8, u8),
        Cmd(Ev),
        Mark,
    }

    fn src_of(e: Ev) -> u8 {
        if e == Ev::Work { ST_ALL } else { ST_C }
    }
    fn need_of(e: Ev) -> u8 {
        match e {
            Ev::Work => ST_ALL,
            Ev::DispInd => ST_C | ST_I,
            _ => ST_C,
        }
    }

    /// Replays `seq` and checks that two commands with an NVN barrier between them have
    /// recorded barriers between them whose source covers the first's stages and whose
    /// destinations cover what the second needs.
    fn check(seq: &[Ev], narrow: bool) -> Result<(), String> {
        let mut g = GameBarriers::default();
        let mut rec = vec![Item::Cmd(Ev::Work)]; // what came before the command buffer
        let put = |rec: &mut Vec<Item>, b: Barrier| match b {
            Barrier::Narrow { indirect } => {
                rec.push(Item::Bar(ST_C, ST_C | if indirect { ST_I } else { 0 }))
            }
            Barrier::Indirect => rec.push(Item::Bar(ST_C, ST_I)),
            Barrier::Settle => rec.push(Item::Bar(ST_C, ST_ALL)),
            Barrier::None => {}
        };
        for &e in seq {
            match e {
                Ev::State => {
                    g.cmd(Cmd::State);
                }
                Ev::Disp | Ev::DispInd | Ev::Work => {
                    let c = match e {
                        Ev::Disp => Cmd::Dispatch,
                        Ev::DispInd => Cmd::DispatchIndirect,
                        _ => Cmd::Work,
                    };
                    let b = g.cmd(c);
                    put(&mut rec, b);
                    rec.push(Item::Cmd(e));
                }
                Ev::Full => {
                    g.cmd(Cmd::Full);
                    rec.push(Item::Bar(ST_ALL, ST_ALL));
                    rec.push(Item::Mark);
                }
                Ev::Game | Ev::GameInd => {
                    rec.push(Item::Mark);
                    let bits = if e == Ev::GameInd {
                        NVN_ORDER_INDIRECT_DATA
                    } else {
                        0
                    };
                    if !g.game(bits, narrow) {
                        g.cmd(Cmd::Full);
                        rec.push(Item::Bar(ST_ALL, ST_ALL));
                    }
                }
            }
        }
        for i in 0..rec.len() {
            let Item::Cmd(a) = rec[i] else { continue };
            let mut marked = false;
            for j in i + 1..rec.len() {
                match rec[j] {
                    Item::Mark => marked = true,
                    Item::Cmd(b) if marked => {
                        let got = rec[i + 1..j].iter().fold(0, |m, it| match *it {
                            Item::Bar(s, d) if s & src_of(a) == src_of(a) => m | d,
                            _ => m,
                        });
                        let need = need_of(b);
                        if got & need != need {
                            return Err(format!("command {i} before {j}: {got:#x} of {need:#x}"));
                        }
                    }
                    _ => {}
                }
            }
        }
        Ok(())
    }

    #[test]
    fn every_sequence_of_up_to_seven_commands_keeps_nvns_order() {
        // the C test went to 8; 7 keeps this test quick in a debug build (960,799 sequences,
        // each with the narrow path on and off)
        let mut seq = Vec::with_capacity(7);
        let mut total = 0;
        for n in 1..=7u32 {
            for c in 0..7usize.pow(n) {
                seq.clear();
                let mut x = c;
                for _ in 0..n {
                    seq.push(EVS[x % 7]);
                    x /= 7;
                }
                for narrow in [false, true] {
                    total += 1;
                    if let Err(why) = check(&seq, narrow) {
                        let names: Vec<usize> = seq
                            .iter()
                            .map(|e| EVS.iter().position(|x| x == e).unwrap_or(9))
                            .collect();
                        panic!("sequence {names:?} (narrow {narrow}): {why}");
                    }
                }
            }
        }
        assert_eq!(total, 2 * (1..=7).map(|n| 7usize.pow(n)).sum::<usize>());
    }

    #[test]
    fn the_replays_state_runs_the_same_rule() {
        // a command buffer's sequence through the C entry points against the methods
        let mut g = PnRgGbar::default();
        let mut m = GameBarriers::default();
        unsafe { pn_rg_gbar_reset(&mut g) };
        m.reset();
        let mut ind = false;
        let seq = [
            PN_RG_GBAR_C_FULL,
            PN_RG_GBAR_C_DISPATCH,
            PN_RG_GBAR_C_DISPATCH_IND,
            PN_RG_GBAR_C_WORK,
        ];
        for (k, &c) in seq.iter().enumerate() {
            if k == 2 {
                assert!(unsafe { pn_rg_gbar_game(&mut g, NVN_ORDER_INDIRECT_DATA, true) });
                assert!(m.game(NVN_ORDER_INDIRECT_DATA, true));
            }
            let b = unsafe { pn_rg_gbar_cmd(&mut g, c, &mut ind) };
            let want = match m.cmd(match c {
                PN_RG_GBAR_C_FULL => Cmd::Full,
                PN_RG_GBAR_C_DISPATCH => Cmd::Dispatch,
                PN_RG_GBAR_C_DISPATCH_IND => Cmd::DispatchIndirect,
                _ => Cmd::Work,
            }) {
                Barrier::None => (PN_RG_GBAR_B_NONE, false),
                Barrier::Narrow { indirect } => (PN_RG_GBAR_B_NARROW, indirect),
                Barrier::Indirect => (PN_RG_GBAR_B_INDIRECT, true),
                Barrier::Settle => (PN_RG_GBAR_B_SETTLE, false),
            };
            assert_eq!((b, ind), want, "step {k}");
            assert_eq!(GameBarriers::from(&g), m);
        }
        assert_eq!((g.stats.narrow, g.stats.owed), (1, 1));
        // narrow off: counted full, the state untouched
        let before = g;
        assert!(!unsafe { pn_rg_gbar_game(&mut g, 0, false) });
        assert_eq!(
            (g.stats.full, g.since),
            (before.stats.full + 1, before.since)
        );
        // all zero is nothing since a barrier; null is no state
        assert_eq!(
            GameBarriers::from(&PnRgGbar::default()).since,
            Since::Nothing
        );
        assert_eq!(
            unsafe { pn_rg_gbar_cmd(std::ptr::null_mut(), PN_RG_GBAR_C_WORK, &mut ind) },
            0
        );
        assert_eq!(
            pn_rg_gbar_host(
                STAGE_ALL,
                STAGE_ALL,
                ACC_MEM_WRITE,
                ACC_MEM_READ | ACC_MEM_WRITE,
                false,
                true
            ),
            PN_RG_GBAR_H_FULL
        );
    }
}
