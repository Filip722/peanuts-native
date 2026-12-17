// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// The fix table: its reader (the problem texts are scripts/check_compat.py's), matching, review dates, and the
// process-wide state through its C ABI (one test, since the state is process-wide).

use rt_gpu_hal::compat::{
    COLUMNS, CompatRow, Effect, Facts, applicable, days_overdue, log_line, parse,
    pn_compat_draw_skip, pn_compat_enable, pn_compat_facts, pn_compat_line, pn_compat_load,
    pn_compat_spv_replace, pn_compat_switch, today,
};
use std::ffi::{CStr, CString, c_char};

const SAMPLE: &str = include_str!("../../../tests/fixtures/compat/sample/compat.tsv");
const TAIL: &str = "\t20261217-152744-2126636-x\t2026-12-17\t2099-12-31\tA test row.";
const NOISE: u64 = 0xbff3_59bd_a0d1_59d1;
const NOISE_SHA: &str = "cfd984ef19bad67637a80b7f5661adce0b5177b060c93f495ee209156eec6012";

fn header() -> String {
    COLUMNS.join("\t")
}

fn row(id: &str, when: &str, effect: &str, value: &str) -> String {
    format!("{id}\t{when}\t{effect}\t{value}{TAIL}")
}

/// The problems of a table with a comment, the header and `rows`.
fn problems(rows: &[&str]) -> Vec<String> {
    parse(&format!("# comment\n{}\n{}\n", header(), rows.join("\n"))).1
}

fn one(when: &str) -> CompatRow {
    let (rows, p) = parse(&format!(
        "{}\n{}\n",
        header(),
        row("a", when, "switch", "DM_VK_PREWARM=0")
    ));
    assert_eq!(p, Vec::<String>::new());
    rows.into_iter().next().unwrap()
}

fn arm() -> Facts {
    Facts {
        vendor: 0x13b5,
        device: 0x1234,
        driver_id: 9,
        driver_version: 0x0a10_0000,
        driver_tag: None,
        title: None,
    }
}

fn sha(hex: &str) -> [u8; 32] {
    std::array::from_fn(|i| u8::from_str_radix(&hex[i * 2..i * 2 + 2], 16).unwrap())
}

#[test]
fn the_sample_table_reads_whole() {
    let (rows, p) = parse(SAMPLE);
    assert_eq!(p, Vec::<String>::new());
    let ids: Vec<&str> = rows.iter().map(|r| r.id.as_str()).collect();
    assert_eq!(
        ids,
        [
            "arm-r40-noise",
            "turnip-one-slot",
            "qcom-title-skip",
            "arm-system-adapt",
            "arm-device-prewarm",
            "every-device-chunk"
        ]
    );
    let r = &rows[0];
    assert_eq!(r.line, 3);
    assert_eq!(r.when.vendor, Some(0x13b5));
    assert_eq!(r.when.driver, Some((0x0a00_0000, 0x0a3f_ffff)));
    assert_eq!(r.when.shader, Some(NOISE));
    assert_eq!(r.when.spv_hash, Some(sha(NOISE_SHA)));
    assert_eq!(r.effect, Effect::SpvReplace("noise.spv".into()));
    assert_eq!((r.added, r.review), ((2026, 12, 17), (2099, 12, 31)));
    assert_eq!(rows[1].when.driver_id, Some(18));
    assert_eq!(
        rows[1].effect,
        Effect::Switch("DM_VK_PSO_SLOTS".into(), "1".into())
    );
    assert_eq!(rows[2].when.title, Some(0x0100_0000_0001_0000));
    assert_eq!(rows[2].effect, Effect::DrawSkip(0x14a8_aaf3_e0a9_edbd));
    assert_eq!(rows[3].when.driver_tag.as_deref(), Some("-"));
    assert_eq!(
        rows[4].effect,
        Effect::Switch("DM_VK_PREWARM".into(), "1".into())
    );
    assert_eq!(rows[5].when, Default::default(), "an empty match");
}

#[test]
fn a_wrong_header_skips_the_file() {
    let (rows, p) = parse(&format!(
        "# c\n\nid\tmatch\teffect\n{}\n",
        row("a", "", "switch", "DM_VK_PREWARM=0")
    ));
    assert!(rows.is_empty());
    assert_eq!(
        p,
        ["line 3: the header must be: id, match, effect, value, evidence, added, review, why"]
    );
    assert_eq!(parse("# only comments\n\n"), (Vec::new(), Vec::new()));
}

#[test]
fn each_bad_row_is_skipped_with_its_problem() {
    let s = "ab".repeat(32);
    let ok = "14a8aaf3e0a9edbd";
    let tail = |t: &str| format!("a\t\tdraw_skip\t{ok}{t}");
    let cases: Vec<(String, &str)> = vec![
        ("a\tb".into(), "2 columns, 8 expected"),
        (
            row("A", "", "switch", "DM_VK_PREWARM=0"),
            "id 'A' is not [a-z0-9-]+",
        ),
        (
            row("a", "vendor", "switch", "DM_VK_PREWARM=0"),
            "match part 'vendor' is not key=value",
        ),
        (
            row("a", "gpu=1", "switch", "DM_VK_PREWARM=0"),
            "unknown match key 'gpu'",
        ),
        (
            row("a", "vendor=1;vendor=2", "switch", "DM_VK_PREWARM=0"),
            "match key 'vendor' given twice",
        ),
        (
            row("a", "vendor=xyz", "switch", "DM_VK_PREWARM=0"),
            "match vendor=xyz is not hex",
        ),
        (
            row("a", "device=123456789", "switch", "DM_VK_PREWARM=0"),
            "match device=123456789 is not hex",
        ),
        (
            row("a", "driver_id=0x12", "switch", "DM_VK_PREWARM=0"),
            "match driver_id=0x12 is not decimal",
        ),
        (
            row("a", "driver=0x20..0x10", "switch", "DM_VK_PREWARM=0"),
            "match driver=0x20..0x10 is not hex or a hex range lo..hi with lo <= hi",
        ),
        (
            row("a", "driver_tag=", "switch", "DM_VK_PREWARM=0"),
            "match driver_tag= is not a tag or -",
        ),
        (
            row("a", "title=0100", "switch", "DM_VK_PREWARM=0"),
            "match title=0100 is not 16 hex digits, not all 0",
        ),
        (
            row("a", "title=0000000000000000", "switch", "DM_VK_PREWARM=0"),
            "match title=0000000000000000 is not 16 hex digits, not all 0",
        ),
        (
            row("a", "driver_id=4294967296", "switch", "DM_VK_PREWARM=0"),
            "match driver_id=4294967296 is not decimal",
        ),
        (
            row("a", "shader=xyz", "switch", "DM_VK_PREWARM=0"),
            "match shader=xyz is not 16 hex digits",
        ),
        (
            row("a", "spv_hash=ab", "switch", "DM_VK_PREWARM=0"),
            "match spv_hash=ab is not 64 hex digits",
        ),
        (row("a", "", "patch", "x"), "unknown effect 'patch'"),
        (
            row("a", "", "switch", "VK_PREWARM=0"),
            "switch value 'VK_PREWARM=0' is not DM_NAME=value",
        ),
        (
            row("a", "", "switch", "DM_VK_PREWARM="),
            "switch value 'DM_VK_PREWARM=' is not DM_NAME=value",
        ),
        (
            row("a", "", "switch", "DM_GPU_ACCURACY=2"),
            "switch DM_GPU_ACCURACY is not in compat_switches.txt",
        ),
        (
            row("a", "shader=bff359bda0d159d1", "spv_replace", "../x.spv"),
            "spv_replace value '../x.spv' is not a .spv file name",
        ),
        (
            row("a", &format!("spv_hash={s}"), "spv_replace", "x.spv"),
            "spv_replace needs shader in match",
        ),
        (
            row("a", "", "draw_skip", "0x14a8aaf3e0a9edbd"),
            "draw_skip value '0x14a8aaf3e0a9edbd' is not 16 hex digits",
        ),
        (
            row("a", "", "pipeline_variant", "late_depth"),
            "effect pipeline_variant is not available yet",
        ),
        (
            row("a", "", "hal_fact", "prewarm_step=1"),
            "effect hal_fact is not available yet",
        ),
        (
            row("a", "shader=bff359bda0d159d1", "draw_skip", ok),
            "match key 'shader' is only for spv_replace",
        ),
        (
            row("a", &format!("spv_hash={s}"), "switch", "DM_VK_PREWARM=0"),
            "match key 'spv_hash' is only for spv_replace",
        ),
        (
            tail("\tjob\r\t2026-12-17\t2027-06-17\tWhy."),
            "carriage return without a line feed",
        ),
        (tail("\tjob\0\t2026-12-17\t2027-06-17\tWhy."), "NUL byte"),
        (
            tail("\t \t2026-12-17\t2027-06-17\tWhy."),
            "evidence is empty",
        ),
        (
            tail("\tjob\t2026-13-01\t2027-06-17\tWhy."),
            "added '2026-13-01' is not a date YYYY-MM-DD",
        ),
        (
            tail("\tjob\t2026-12-17\t2027-02-29\tWhy."),
            "review '2027-02-29' is not a date YYYY-MM-DD",
        ),
        (
            tail("\tjob\t2026-12-17\t2026-12-17\tWhy."),
            "review 2026-12-17 is not after added 2026-12-17",
        ),
        (tail("\tjob\t2026-12-17\t2027-06-17\t "), "why is empty"),
    ];
    for (line, want) in cases {
        assert_eq!(problems(&[&line]), [format!("line 3: {want}")], "{line}");
    }
    let good = row("a", "", "switch", "DM_VK_PREWARM=0");
    let again = row("a", "", "switch", "DM_VK_ADAPT=1");
    assert_eq!(
        problems(&[&good, &again]),
        ["line 4: id 'a' already used on line 3"]
    );
    let (rows, _) = parse(&format!("{}\nbad\n{good}\n", header()));
    assert_eq!(rows.len(), 1, "a bad row is skipped, the rest kept");
    let (rows, p) = parse(&format!("{}\r\n{good}\r\n", header()));
    assert_eq!((rows.len(), p), (1, Vec::<String>::new()), "CRLF is fine");
}

#[test]
fn each_match_key_holds_or_not() {
    let f = arm();
    let holds = |when: &str, f: &Facts| one(when).when.holds(f);
    assert!(holds("", &f), "empty: every device");
    assert!(holds("vendor=13b5", &f) && !holds("vendor=0x5143", &f));
    assert!(holds("device=0x1234", &f) && !holds("device=0x1235", &f));
    assert!(holds("driver_id=9", &f) && !holds("driver_id=18", &f));
    assert!(holds("driver=0xa100000", &f) && !holds("driver=0xa100001", &f));
    assert!(holds("driver=0xa000000..0xa3fffff", &f));
    assert!(
        holds("driver=0xa100000..0xa3fffff", &f),
        "low end inclusive"
    );
    assert!(
        holds("driver=0xa000000..0xa100000", &f),
        "high end inclusive"
    );
    assert!(!holds("driver=0xa100001..0xa3fffff", &f));
    assert!(holds(
        "title=0100000000010000",
        &Facts {
            title: Some(0x0100_0000_0001_0000),
            ..arm()
        }
    ));
    assert!(
        !holds("title=0100000000010000", &f),
        "no title: a title row does not hold"
    );
    assert!(holds("vendor=0x13b5;device=0x1234;driver_id=9", &f));
    assert!(
        !holds("vendor=0x13b5;device=0x9999", &f),
        "every part must hold"
    );
    let own = Facts {
        driver_tag: Some("mesa-25".into()),
        ..arm()
    };
    assert!(
        holds("driver_tag=-", &f) && !holds("driver_tag=-", &own),
        "- = the system driver"
    );
    assert!(holds("driver_tag=mesa-25", &own) && !holds("driver_tag=mesa-25", &f));
    let (r, p) = parse(&format!(
        "{}\n{}\n",
        header(),
        row("a", "shader=bff359bda0d159d1", "spv_replace", "a.spv")
    ));
    assert_eq!(p, Vec::<String>::new());
    assert!(r[0].when.holds(&f), "shader keys hold device-wise");
}

#[test]
fn review_dates_skip_lists_and_log_lines() {
    let (rows, _) = parse(SAMPLE);
    let f = arm();
    let ids = |v: Vec<&CompatRow>| v.iter().map(|r| r.id.clone()).collect::<Vec<_>>();
    let all = ids(applicable(&rows, &f, (2026, 12, 17), &[]));
    assert_eq!(
        all,
        [
            "arm-r40-noise",
            "arm-system-adapt",
            "arm-device-prewarm",
            "every-device-chunk"
        ]
    );
    assert_eq!(
        ids(applicable(
            &rows,
            &f,
            (2026, 12, 17),
            &["arm-r40-noise", "x"]
        )),
        [
            "arm-system-adapt",
            "arm-device-prewarm",
            "every-device-chunk"
        ]
    );

    let (late, _) = parse(&format!(
        "{}\na\t\tswitch\tDM_VK_PREWARM=0\tjob-1\t2026-01-01\t2027-01-01\tWhy.\n",
        header()
    ));
    let on = |day| applicable(&late, &f, day, &[]).len();
    assert_eq!(days_overdue(&late[0], (2027, 1, 1)), 0);
    assert_eq!((on((2026, 12, 31)), on((2027, 1, 1))), (1, 1));
    assert_eq!(days_overdue(&late[0], (2027, 4, 1)), 90);
    assert_eq!(on((2027, 4, 1)), 1, "90 days past review: still applied");
    assert_eq!(on((2027, 4, 2)), 0, "91 days: no longer");
    assert_eq!(
        log_line(&late[0], "fixes", (2027, 1, 1)),
        "compat a matches: switch DM_VK_PREWARM=0 (fixes; evidence job-1)"
    );
    assert_eq!(
        log_line(&late[0], "fixes", (2027, 1, 2)),
        "compat a matches: switch DM_VK_PREWARM=0 (fixes; evidence job-1); review overdue since 2027-01-01"
    );
    let (y, m, d) = today();
    assert!((y, m, d) >= (2026, 12, 17) && (1..=12).contains(&m) && (1..=31).contains(&d));
}

fn cs(s: &str) -> CString {
    CString::new(s).unwrap()
}

fn switch(name: &str, n: usize) -> Option<String> {
    let mut out = vec![0 as c_char; n];
    let name = cs(name);
    // SAFETY: NUL-terminated name, `out` writable for `n` bytes.
    let ok = unsafe { pn_compat_switch(name.as_ptr(), out.as_mut_ptr(), n) };
    // SAFETY: written NUL-terminated when true.
    ok.then(|| {
        unsafe { CStr::from_ptr(out.as_ptr()) }
            .to_string_lossy()
            .into_owned()
    })
}

fn spv(shader: u64, hash: Option<[u8; 32]>) -> Option<String> {
    let p = hash.as_ref().map_or(std::ptr::null(), |h| h.as_ptr());
    // SAFETY: null or 32 readable bytes.
    let r = unsafe { pn_compat_spv_replace(shader, p) };
    // SAFETY: a returned name is NUL-terminated and lives as long as the process.
    (!r.is_null()).then(|| unsafe { CStr::from_ptr(r) }.to_string_lossy().into_owned())
}

fn line() -> Option<String> {
    let mut out = vec![0 as c_char; 256];
    // SAFETY: `out` writable for 256 bytes.
    let n = unsafe { pn_compat_line(out.as_mut_ptr(), out.len()) };
    // SAFETY: written NUL-terminated when n > 0.
    (n > 0).then(|| {
        unsafe { CStr::from_ptr(out.as_ptr()) }
            .to_string_lossy()
            .into_owned()
    })
}

fn load(text: &[u8], from: &str, dir: Option<&str>) -> u32 {
    let (t, f, d) = (CString::new(text).unwrap(), cs(from), dir.map(cs));
    // SAFETY: NUL-terminated strings or null.
    unsafe {
        pn_compat_load(
            t.as_ptr(),
            f.as_ptr(),
            d.as_ref().map_or(std::ptr::null(), |d| d.as_ptr()),
        )
    }
}

fn enable(on: bool, skip: Option<&str>) {
    let s = skip.map(cs);
    // SAFETY: null or NUL-terminated.
    unsafe { pn_compat_enable(on, s.as_ref().map_or(std::ptr::null(), |s| s.as_ptr())) }
}

#[test]
fn the_state_through_the_c_abi() {
    // SAFETY: null strings are allowed.
    let none = unsafe { pn_compat_load(std::ptr::null(), std::ptr::null(), std::ptr::null()) };
    assert_eq!(none, 0);
    assert_eq!(load(SAMPLE.as_bytes(), "fixes", Some("/kits/fixes/")), 6);
    assert_eq!(
        switch("DM_VK_CHUNK_PASS", 16),
        None,
        "no facts yet: nothing applies"
    );
    assert_eq!(
        load(SAMPLE.as_bytes(), "fixes", Some("/kits/fixes")),
        0,
        "loaded already"
    );
    assert_eq!(load(b"\xff", "latin", None), 0);

    let game = format!(
        "{}\n{}\n{}\nbad\tx\n{}\n{}\n",
        header(),
        row("skip-one", "", "draw_skip", "00000000000000aa"),
        row("no-hash", "shader=00000000000000bb", "spv_replace", "b.spv"),
        row("pso-two", "", "switch", "DM_VK_PSO_SLOTS=2"),
        row("every-device-chunk", "", "switch", "DM_VK_SPV_RT=1"),
    );
    assert_eq!(
        load(game.as_bytes(), "game 0100000000010000", Some("/kits/game")),
        4
    );
    let nodir = format!(
        "{}\n{}\n",
        header(),
        row("no-dir", "shader=00000000000000dd", "spv_replace", "d.spv")
    );
    assert_eq!(load(nodir.as_bytes(), "nodir", None), 1);
    // SAFETY: null tag = the system driver.
    unsafe { pn_compat_facts(0x13b5, 0x1234, 9, 0x0a10_0000, std::ptr::null(), 0) };

    assert_eq!(switch("DM_VK_CHUNK_PASS", 16).as_deref(), Some("100"));
    assert_eq!(switch("DM_VK_CHUNK_PASS", 3), None, "does not fit");
    assert_eq!(
        switch("DM_VK_PSO_SLOTS", 16).as_deref(),
        Some("2"),
        "the Turnip row does not hold"
    );
    assert_eq!(switch("DM_VK_PREWARM", 16).as_deref(), Some("1"));
    assert_eq!(switch("DM_VK_POOL_RELAY", 16), None);
    // SAFETY: a null name and a null out are allowed.
    assert!(!unsafe { pn_compat_switch(std::ptr::null(), std::ptr::null_mut(), 0) });

    assert_eq!(
        spv(NOISE, Some(sha(NOISE_SHA))).as_deref(),
        Some("/kits/fixes/noise.spv")
    );
    assert_eq!(
        spv(NOISE, None),
        None,
        "the row has a hash: an unknown one does not match"
    );
    assert_eq!(
        spv(NOISE, Some([0; 32])),
        None,
        "another build of the shader"
    );
    assert_eq!(
        spv(0xbb, None).as_deref(),
        Some("/kits/game/b.spv"),
        "no hash in the row"
    );
    assert_eq!(
        spv(0xbb, Some([7; 32])).as_deref(),
        Some("/kits/game/b.spv")
    );
    assert_eq!(spv(0xdd, None), None, "its kit has no folder");
    assert_eq!(spv(0xcc, None), None);

    assert!(pn_compat_draw_skip(0xaa));
    assert!(!pn_compat_draw_skip(0xab));
    assert!(
        !pn_compat_draw_skip(0x14a8_aaf3_e0a9_edbd),
        "the title row does not hold"
    );

    let game_from = "compat game 0100000000010000";
    let want = [
        "compat fixes: already loaded; skipped".to_string(),
        "compat latin: not UTF-8 (byte 0); skipped".to_string(),
        format!("{game_from}: line 4: 2 columns, 8 expected; skipped"),
        format!("{game_from}: line 6: id 'every-device-chunk' is also in fixes"),
        "compat arm-r40-noise matches: spv_replace noise.spv (fixes; evidence 20261217-223721-2345710-hal-smo-hdr)"
            .to_string(),
    ];
    for w in want {
        assert_eq!(line(), Some(w));
    }
    let mut rest = Vec::new();
    while let Some(l) = line() {
        rest.push(l.split(':').next().unwrap().to_string());
    }
    assert_eq!(
        rest,
        [
            "compat arm-system-adapt matches",
            "compat arm-device-prewarm matches",
            "compat every-device-chunk matches",
            "compat skip-one matches",
            "compat no-hash matches",
            "compat pso-two matches",
            "compat every-device-chunk matches",
            "compat no-dir matches",
        ]
    );

    enable(true, Some("skip-one, pso-two,nope"));
    assert!(!pn_compat_draw_skip(0xaa), "skipped by id");
    assert_eq!(switch("DM_VK_PSO_SLOTS", 16), None);
    assert_eq!(switch("DM_VK_CHUNK_PASS", 16).as_deref(), Some("100"));
    assert_eq!(
        line().as_deref(),
        Some("compat skip-one: turned off by DM_COMPAT_SKIP (game 0100000000010000)")
    );
    assert_eq!(
        line().as_deref(),
        Some("compat pso-two: turned off by DM_COMPAT_SKIP (game 0100000000010000)")
    );
    assert_eq!(
        line().as_deref(),
        Some("compat: DM_COMPAT_SKIP names nope, which no loaded row has")
    );
    assert_eq!(line(), None);

    enable(false, None);
    assert_eq!(
        switch("DM_VK_CHUNK_PASS", 16),
        None,
        "DM_COMPAT=0: nothing applies"
    );
    assert_eq!(spv(0xbb, None), None);
    assert!(!pn_compat_draw_skip(0xaa));

    enable(true, None);
    assert!(pn_compat_draw_skip(0xaa));
    assert_eq!(line(), None, "each row is logged once");
}
