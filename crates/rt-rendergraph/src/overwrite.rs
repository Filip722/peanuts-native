// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// Rule L6, the proof: a colour attachment whose first draw in a pass covers every pixel (the
// stream shows only a candidate) may be loaded with DONT_CARE once a precise occlusion query on
// that draw has counted every sample of the render area for K frames in a row. The proof is
// checked again every RECHECK-th frame; the first frame that counts another number turns the rule
// off for that signature for the rest of the session. A precise query counts every passing
// fragment, overlaps included, so only an exact count is a proof, and only for a draw whose
// primitives do not overlap: the stream's candidate conditions must rule out the others.

use std::collections::HashMap;

/// Frames in a row a candidate must cover the whole render area before it is proved.
pub(crate) const PROOF_FRAMES: u32 = 8;
/// A proved candidate is measured again every this many frames.
pub(crate) const RECHECK_FRAMES: u32 = 64;
/// Signatures tracked at once; past this, new ones are not learned (they stay unproved).
pub(crate) const MAX_SIGNATURES: usize = 4096;

#[derive(Copy, Clone, Debug, PartialEq, Eq)]
enum State {
    /// Covered the area this many frames in a row.
    Learning(u32),
    /// Proved; frames since the last measurement.
    Proved(u32),
    /// A frame counted another number of samples: never again this session.
    Refused,
}

/// What the replay does with a candidate this frame.
#[derive(Copy, Clone, Debug, PartialEq, Eq)]
pub enum Verdict {
    /// Load the attachment (LOAD) and run the query on the first draw.
    Measure,
    /// Proved, not due for a check: DONT_CARE, no query.
    DontCare,
    /// Proved and due: DONT_CARE is not taken this frame, the query runs (LOAD).
    Recheck,
    /// Refused or not learnable: LOAD, no query.
    Load,
}

/// The L6 proofs of one session, by (pass signature, draw signature).
#[derive(Debug, Default)]
pub struct OverwriteProofs {
    states: HashMap<(u64, u64), State>,
}

impl OverwriteProofs {
    /// What to do with a candidate this frame.
    pub fn verdict(&self, pass: u64, draw: u64) -> Verdict {
        match self.states.get(&(pass, draw)) {
            None if self.states.len() >= MAX_SIGNATURES => Verdict::Load,
            None | Some(State::Learning(_)) => Verdict::Measure,
            Some(State::Proved(n)) if n + 1 >= RECHECK_FRAMES => Verdict::Recheck,
            Some(State::Proved(_)) => Verdict::DontCare,
            Some(State::Refused) => Verdict::Load,
        }
    }

    /// Records the frame's outcome for a candidate: `samples` the query counted (`None`: no
    /// query this frame), `expected` = width x height x samples of the render area. The replay
    /// calls `verdict` and then this once per frame for every candidate, DONT_CARE frames
    /// included, so that a proof ages into its recheck.
    pub fn record(&mut self, pass: u64, draw: u64, samples: Option<u64>, expected: u64) {
        let key = (pass, draw);
        if !self.states.contains_key(&key) && self.states.len() >= MAX_SIGNATURES {
            return;
        }
        let covered = samples.map(|s| expected != 0 && s == expected);
        let next = match (self.states.get(&key).copied(), covered) {
            (Some(State::Refused), _) => State::Refused,
            (_, Some(false)) => State::Refused,
            (None, Some(true)) => State::Learning(1),
            (Some(State::Learning(n)), Some(true)) if n + 1 >= PROOF_FRAMES => State::Proved(0),
            (Some(State::Learning(n)), Some(true)) => State::Learning(n + 1),
            (Some(State::Proved(_)), Some(true)) => State::Proved(0),
            (Some(State::Proved(n)), None) => State::Proved(n + 1),
            // no query while learning: the streak breaks
            (Some(State::Learning(_)) | None, None) => State::Learning(0),
        };
        self.states.insert(key, next);
    }

    /// Signatures proved now, for the statistics.
    pub fn proved(&self) -> usize {
        self.states
            .values()
            .filter(|s| matches!(s, State::Proved(_)))
            .count()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const AREA: u64 = 1280 * 720;

    #[test]
    fn eight_covered_frames_prove_a_candidate() {
        let mut p = OverwriteProofs::default();
        for i in 0..PROOF_FRAMES {
            assert_eq!(p.verdict(1, 2), Verdict::Measure, "frame {i}");
            p.record(1, 2, Some(AREA), AREA);
        }
        assert_eq!(p.verdict(1, 2), Verdict::DontCare);
        assert_eq!(p.proved(), 1);
        assert_eq!(
            p.verdict(1, 3),
            Verdict::Measure,
            "another draw is its own signature"
        );
    }

    #[test]
    fn a_proof_is_checked_again_and_one_miss_refuses_it_for_good() {
        let mut p = OverwriteProofs::default();
        for _ in 0..PROOF_FRAMES {
            p.record(1, 2, Some(AREA), AREA);
        }
        for _ in 0..RECHECK_FRAMES - 1 {
            assert_eq!(p.verdict(1, 2), Verdict::DontCare);
            p.record(1, 2, None, AREA);
        }
        assert_eq!(p.verdict(1, 2), Verdict::Recheck);
        p.record(1, 2, Some(AREA), AREA);
        assert_eq!(p.verdict(1, 2), Verdict::DontCare, "the check passed");
        p.record(1, 2, Some(AREA - 1), AREA);
        assert_eq!(p.verdict(1, 2), Verdict::Load);
        for _ in 0..2 * PROOF_FRAMES {
            p.record(1, 2, Some(AREA), AREA);
        }
        assert_eq!(p.verdict(1, 2), Verdict::Load, "refused for the session");
    }

    #[test]
    fn a_gap_or_an_empty_area_restarts_the_streak() {
        let mut p = OverwriteProofs::default();
        for _ in 0..PROOF_FRAMES - 1 {
            p.record(1, 2, Some(AREA), AREA);
        }
        p.record(1, 2, None, AREA);
        p.record(1, 2, Some(AREA), AREA);
        assert_eq!(p.verdict(1, 2), Verdict::Measure);
        p.record(4, 5, Some(0), 0);
        assert_eq!(
            p.verdict(4, 5),
            Verdict::Load,
            "nothing to cover is no proof"
        );
        p.record(6, 7, Some(AREA + 1), AREA);
        assert_eq!(
            p.verdict(6, 7),
            Verdict::Load,
            "more fragments than pixels: overlap"
        );
    }

    #[test]
    fn signatures_past_the_cap_are_not_learned() {
        let mut p = OverwriteProofs::default();
        for k in 0..MAX_SIGNATURES as u64 {
            p.record(k, 0, Some(AREA), AREA);
        }
        assert_eq!(p.verdict(u64::MAX, 0), Verdict::Load);
        p.record(u64::MAX, 0, Some(AREA), AREA);
        assert_eq!(p.verdict(u64::MAX, 0), Verdict::Load);
        assert_eq!(
            p.verdict(0, 0),
            Verdict::Measure,
            "known ones keep learning"
        );
    }
}
