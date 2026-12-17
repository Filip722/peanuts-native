// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! The preparing step's guard (`vka_pso.c` `pp_prepare`). One program's compile in the driver can take the process from
//! 1 GB to 8 GB in seconds (Super Mario Odyssey's program 5641 on 12 GB Adreno 740 phones), and nothing in the process
//! can end a compile once it has started: the low-memory killer ends the game first, and the next start resumes at the
//! same program. So before a thread compiles a program it writes the program's hash in its slot of a small file
//! (`<parts cache>.inflight`) and clears the slot when the compile is done. A slot still set at the next start is a
//! program the last run was in when it ended: it goes into a list of programs the step leaves out (`<parts cache>.skip`,
//! per driver as the parts cache is), and the step goes on without it (the game compiles it at its first draw).
//!
//! The files keep the layout the C guard wrote: `.inflight` = magic, then one hash per slot; `.skip` = magic, count,
//! hashes; native-endian 64-bit words.

use std::ffi::{CStr, c_char, c_int};
use std::fs::{File, OpenOptions};
use std::io::Read;
use std::sync::Mutex;
use std::sync::atomic::{AtomicBool, Ordering};

/// The step's threads at most (`PP_MAXT`).
pub const PN_PREP_SLOTS: usize = 8;
/// Programs left out at most (more would hide a step that fails for another reason).
pub const PN_PREP_SKIP_MAX: usize = 256;
const MAGIC: u64 = 0x3147_5050_5350_4e50;
const INFLIGHT_BYTES: usize = 8 * (1 + PN_PREP_SLOTS);

fn words(b: &[u8]) -> impl Iterator<Item = u64> + '_ {
    b.chunks_exact(8)
        .map(|c| u64::from_ne_bytes(c.try_into().unwrap_or([0; 8])))
}

/// Adds the slots still set in an `.inflight` file's bytes to `list` (each once, at most `PN_PREP_SKIP_MAX`); returns
/// how many were new. A file of another kind or a short one holds nothing.
pub fn absorb(inflight: &[u8], list: &mut Vec<u64>) -> usize {
    let mut w = words(inflight);
    if inflight.len() < INFLIGHT_BYTES || w.next() != Some(MAGIC) {
        return 0;
    }
    let mut added = 0;
    for h in w.take(PN_PREP_SLOTS) {
        if h != 0 && !list.contains(&h) && list.len() < PN_PREP_SKIP_MAX {
            list.push(h);
            added += 1;
        }
    }
    added
}

/// Reads a `.skip` file's bytes: its hashes, or none for a file of another kind.
pub fn read_skip(b: &[u8]) -> Vec<u64> {
    let mut w = words(b);
    if w.next() != Some(MAGIC) {
        return Vec::new();
    }
    let n = w.next().unwrap_or(0).min(PN_PREP_SKIP_MAX as u64) as usize;
    w.take(n).collect()
}

fn bytes(ws: &[u64]) -> Vec<u8> {
    ws.iter().flat_map(|w| w.to_ne_bytes()).collect()
}

#[cfg(unix)]
fn put(f: &File, b: &[u8], off: u64) {
    use std::os::unix::fs::FileExt;
    let _ = f.write_at(b, off);
}
#[cfg(windows)]
fn put(f: &File, b: &[u8], off: u64) {
    use std::os::windows::fs::FileExt;
    let _ = f.seek_write(b, off);
}

static INFLIGHT: Mutex<Option<File>> = Mutex::new(None);
static SKIP: Mutex<Vec<u64>> = Mutex::new(Vec::new());
static ANY_SKIP: AtomicBool = AtomicBool::new(false);

fn open_rw(p: &str) -> Option<File> {
    let mut o = OpenOptions::new();
    o.read(true).write(true).create(true).truncate(false);
    #[cfg(unix)]
    std::os::unix::fs::OpenOptionsExt::mode(&mut o, 0o600);
    o.open(p).ok()
}

/// Opens the guard beside the parts cache `base` (`on` = `DM_VK_PSO_PREP_GUARD`): reads the programs left out, adds those
/// the last run ended inside, and clears the slots. Returns true when the last run ended inside any, its log line in
/// `pn_guard_line`.
///
/// # Safety
/// `base` must be null or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_prep_open(base: *const c_char, on: bool) -> bool {
    if !on || base.is_null() {
        return false;
    }
    // SAFETY: NUL-terminated per contract.
    let base = unsafe { CStr::from_ptr(base) }
        .to_string_lossy()
        .into_owned();
    let skip_path = format!("{base}.skip");
    let mut list = read_skip(&std::fs::read(&skip_path).unwrap_or_default());
    let Some(mut f) = open_rw(&format!("{base}.inflight")) else {
        set_skip(list);
        return false;
    };
    let mut cur = Vec::new();
    let _ = (&mut f).take(INFLIGHT_BYTES as u64).read_to_end(&mut cur);
    let added = absorb(&cur, &mut list);
    let mut line = None;
    if added > 0 {
        line = Some(format!(
            "preparing shaders: the last run ended inside {added} program(s) (killed while compiling: the phone ran out of memory?): left out of this step, compiled when the game draws with them ({} left out in all)",
            list.len()
        ));
        let mut out = vec![MAGIC, list.len() as u64];
        out.extend_from_slice(&list);
        if let Some(o) = open_rw(&skip_path) {
            let _ = o.set_len(0);
            put(&o, &bytes(&out), 0);
        }
    }
    let mut clean = vec![0u64; 1 + PN_PREP_SLOTS];
    clean[0] = MAGIC;
    put(&f, &bytes(&clean), 0);
    set_skip(list);
    if let Ok(mut g) = INFLIGHT.lock() {
        *g = Some(f);
    }
    line.is_some_and(|l| crate::guard::set_line(&l))
}

fn set_skip(list: Vec<u64>) {
    ANY_SKIP.store(!list.is_empty(), Ordering::Relaxed);
    if let Ok(mut s) = SKIP.lock() {
        *s = list;
    }
}

/// Thread `me` is inside program `h` (0: inside none).
#[unsafe(no_mangle)]
pub extern "C" fn pn_prep_slot(me: c_int, h: u64) {
    if !(0..PN_PREP_SLOTS as c_int).contains(&me) {
        return;
    }
    if let Ok(g) = INFLIGHT.lock()
        && let Some(f) = g.as_ref()
    {
        put(f, &h.to_ne_bytes(), 8 * (1 + me as u64));
    }
}

/// Whether the step leaves program `h` out (a run ended inside it).
#[unsafe(no_mangle)]
pub extern "C" fn pn_prep_skip(h: u64) -> bool {
    ANY_SKIP.load(Ordering::Relaxed) && SKIP.lock().is_ok_and(|s| s.contains(&h))
}
