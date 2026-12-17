// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// The stall watchdog's decisions (engine/gfx/vk_android/vka_dev.c `wd_main`): when to look, and
// whether a look starts a stall episode that gets one dump. The C side stamps the blocking calls,
// keeps the thread and writes the dump.

/// Sleep between looks while the watchdog is on (a new test period takes effect at once).
pub const PN_WATCHDOG_FAST_SLICE_MS: u32 = 50;
/// Sleep between looks while it is off: an idle game is not woken 20 times a second for nothing.
pub const PN_WATCHDOG_IDLE_SLICE_MS: u32 = 500;
/// The period between checks when no test period is set.
pub const PN_WATCHDOG_DEFAULT_PERIOD_MS: u64 = 1000;

/// The watchdog's state between looks.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PnWatchdog {
    /// When the last check ran (ms, the C side's clock).
    pub last_check_ms: u64,
    /// A stall is going on and was dumped: one dump per stall, until no call is over the threshold and presents come again.
    pub stalled: bool,
}

/// What one look sees.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PnWatchdogInput {
    pub now_ms: u64,
    /// The test period (0: the default).
    pub period_ms: u64,
    /// The stall threshold (0: the watchdog is off).
    pub threshold_ms: u64,
    /// The GPU is already declared hung (its own report covers it).
    pub hung: bool,
    /// The oldest blocking call in progress, its age (0: none).
    pub worst_call_age_ms: u64,
    /// The last present (0: none yet since the watchdog came on).
    pub last_present_ms: u64,
}

/// What the look decides.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PnWatchdogAction {
    /// Not time to check yet.
    Wait,
    /// Checked: nothing new to report (no stall, or the episode was already dumped).
    Quiet,
    /// A new stall: a blocking call is over the threshold; dump once.
    DumpCall,
    /// A new stall: no present for longer than the threshold; dump once.
    DumpNoPresent,
}

/// The sleep before the next look.
pub fn watchdog_slice_ms(on: bool, test_period_set: bool) -> u32 {
    if on || test_period_set {
        PN_WATCHDOG_FAST_SLICE_MS
    } else {
        PN_WATCHDOG_IDLE_SLICE_MS
    }
}

impl PnWatchdog {
    pub fn look(&mut self, i: &PnWatchdogInput) -> PnWatchdogAction {
        let period = if i.period_ms == 0 {
            PN_WATCHDOG_DEFAULT_PERIOD_MS
        } else {
            i.period_ms
        };
        if i.now_ms.saturating_sub(self.last_check_ms) < period {
            return PnWatchdogAction::Wait;
        }
        self.last_check_ms = i.now_ms;
        if i.threshold_ms == 0 || i.hung {
            self.stalled = false;
            return PnWatchdogAction::Quiet;
        }
        let action = if i.worst_call_age_ms > i.threshold_ms {
            PnWatchdogAction::DumpCall
        // (wd_main reads its clock before the last present: a present stamped in between leaves the
        // present after `now` and its unsigned difference wraps into a spurious "no present" dump;
        // here a present after `now` counts as just presented)
        } else if i.last_present_ms != 0
            && i.now_ms.saturating_sub(i.last_present_ms) > i.threshold_ms
        {
            PnWatchdogAction::DumpNoPresent
        } else {
            self.stalled = false;
            return PnWatchdogAction::Quiet;
        };
        if self.stalled {
            return PnWatchdogAction::Quiet;
        }
        self.stalled = true;
        action
    }
}

/// # Safety
/// Each pointer is null or points to a valid, initialized value of its type (for a buffer: as many samples as the call names).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_sched_watchdog_look(
    w: *mut PnWatchdog,
    input: *const PnWatchdogInput,
) -> PnWatchdogAction {
    let (Some(w), Some(i)) = (unsafe { w.as_mut() }, unsafe { input.as_ref() }) else {
        return PnWatchdogAction::Quiet;
    };
    w.look(i)
}

#[unsafe(no_mangle)]
pub extern "C" fn pn_sched_watchdog_slice_ms(on: bool, test_period_set: bool) -> u32 {
    watchdog_slice_ms(on, test_period_set)
}
