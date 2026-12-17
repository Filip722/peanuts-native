// The texture cache's shadow: the events of a well-behaved cache count no difference, and each
// kind of lifetime or eviction mistake is counted where it happens.

use rt_memory::shadow::MemShadow;
use rt_memory::texlimit::{self, PnEvictCand, PnTexLimitCfg, PnTexLimitIn};
use rt_memory::*;

const IMG_A: u64 = 0x1000;
const IMG_B: u64 = 0x2000;
const VIEW_1: u64 = 0xa1;
const VIEW_2: u64 = 0xa2;

#[test]
fn a_well_behaved_cache_counts_nothing() {
    let mut s = MemShadow::new();
    s.view(VIEW_1, IMG_A);
    s.view(VIEW_2, IMG_A);
    assert!(s.use_view(VIEW_1, 5));
    assert!(s.use_view(VIEW_2, 7));
    s.release(IMG_A, 6, 7);
    s.destroyed(IMG_A, 7);
    assert_eq!(s.stats.differences(), 0, "{}", s.line());
    assert_eq!(
        (
            s.stats.views,
            s.stats.uses,
            s.stats.releases,
            s.stats.destroys
        ),
        (2, 2, 1, 1)
    );
    // the driver gives the handle out again for another image's view: that is a new view
    s.view(VIEW_1, IMG_B);
    assert!(s.use_view(VIEW_1, 9));
    assert_eq!(s.stats.stale_uses, 0);
}

#[test]
fn a_view_handed_out_after_its_image_was_released_is_a_stale_use() {
    let mut s = MemShadow::new();
    s.view(VIEW_1, IMG_A);
    s.use_view(VIEW_1, 3);
    s.release(IMG_A, 4, 4);
    assert!(
        s.use_view(VIEW_1, 4),
        "a use the cache's retire fence covers is not stale"
    );
    assert!(
        !s.use_view(VIEW_1, 5),
        "the field crash's class: a released image's view reaches a later submission"
    );
    assert_eq!(s.stats.stale_uses, 1);
    assert!(s.line().contains("1 of a released image"), "{}", s.line());
}

#[test]
fn a_short_retire_and_an_early_destroy_are_counted() {
    let mut s = MemShadow::new();
    s.view(VIEW_1, IMG_A);
    s.use_view(VIEW_1, 10);
    s.release(IMG_A, 6, 8);
    assert_eq!(
        s.stats.retire_short, 1,
        "the cache retires at 8, the newest use is 10"
    );
    s.destroyed(IMG_A, 9);
    assert_eq!(s.stats.destroy_early, 1);
    assert_eq!(s.stats.differences(), 2);
}

#[test]
fn an_image_destroyed_without_a_release_is_judged_by_its_newest_use() {
    let mut s = MemShadow::new();
    s.view(VIEW_1, IMG_A);
    s.use_view(VIEW_1, 12);
    s.destroyed(IMG_A, 12);
    assert_eq!(s.stats.differences(), 0);
    assert_eq!(s.stats.releases, 0, "a swap is not counted as a release");
    s.view(VIEW_2, IMG_B);
    s.use_view(VIEW_2, 20);
    s.destroyed(IMG_B, 19);
    assert_eq!(s.stats.destroy_early, 1);
    // its views are gone with it: a later use of the handle is a use of a destroyed view
    assert!(!s.use_view(VIEW_2, 21));
    assert_eq!(s.stats.stale_uses, 1);
}

#[test]
fn a_view_key_taken_over_by_another_image_stays_with_it() {
    let mut s = MemShadow::new();
    s.view(VIEW_1, IMG_A);
    s.view(VIEW_1, IMG_B); // the handle now belongs to B (A's view went without the shadow seeing it)
    s.release(IMG_A, 1, 1);
    assert!(
        s.use_view(VIEW_1, 2),
        "B's view is not stale because A went"
    );
    assert_eq!(s.stats.stale_uses, 0);
}

#[test]
fn unknown_images_and_views_are_not_differences() {
    let mut s = MemShadow::new();
    assert!(s.use_view(0x77, 1));
    s.release(0x99, 1, 1);
    s.destroyed(0x99, 1);
    assert_eq!(s.stats.unknown_uses, 1);
    assert_eq!(s.stats.differences(), 0);
}

#[test]
fn eviction_limit_and_order_are_compared() {
    let mut s = MemShadow::new();
    let c = PnTexLimitCfg::default();
    let i = PnTexLimitIn {
        mem_total: 8 << 30,
        mem_avail: 2 << 30,
        img_bytes: 1 << 30,
        ..Default::default()
    };
    let lim = texlimit::limit(&i, &c, false);
    s.limit(&i, &c, false, lim);
    s.limit(&i, &c, false, lim + 1);
    assert_eq!((s.stats.limit_checks, s.stats.limit_diffs), (2, 1));

    let cands: Vec<PnEvictCand> = [(10, false), (95, false), (1, false), (3, false)]
        .iter()
        .map(|&(last_frame, gpu_owned)| PnEvictCand {
            last_frame,
            bytes: 1,
            gpu_owned,
            ..Default::default()
        })
        .collect();
    s.order(&cands, 100, 0, &c, false, &[2, 3, 0]);
    assert_eq!(s.stats.order_diffs, 0);
    s.order(&cands, 100, 0, &c, false, &[3, 2, 0]);
    s.order(&cands, 100, 0, &c, false, &[2, 3]);
    s.order(&cands, 100, 0, &c, false, &[2, 3, 1]);
    assert_eq!(
        s.stats.order_diffs, 3,
        "wrong order, a missing and a wrong candidate"
    );
    // two candidates with the same keys may come in either order (the cache's qsort is unstable)
    let tie: Vec<PnEvictCand> = (0..2)
        .map(|_| PnEvictCand {
            last_frame: 4,
            bytes: 1,
            ..Default::default()
        })
        .collect();
    s.order(&tie, 100, 0, &c, false, &[1, 0]);
    assert_eq!(s.stats.order_diffs, 3);
}

#[test]
fn the_process_shadow_through_the_abi() {
    pn_mem_sh_reset();
    pn_mem_sh_view(VIEW_1, IMG_A);
    assert!(pn_mem_sh_use(VIEW_1, 3));
    pn_mem_sh_release(IMG_A, 3, 3);
    assert!(!pn_mem_sh_use(VIEW_1, 4));
    assert!(!pn_mem_sh_tick(true));
    pn_mem_sh_destroyed(IMG_A, 4);
    let mut st = PnMemShadowStats::default();
    assert_eq!(unsafe { pn_mem_sh_stats(&mut st) }, 1);
    assert_eq!(st.stale_uses, 1);
    let mut buf = [0x55 as core::ffi::c_char; 48];
    assert_eq!(unsafe { pn_mem_sh_line(buf.as_mut_ptr(), buf.len()) }, 1);
    let text = unsafe { core::ffi::CStr::from_ptr(buf.as_ptr()) }
        .to_str()
        .unwrap();
    assert!(
        text.starts_with("memory shadow") && text.len() == 47,
        "cut to the buffer: {text}"
    );
    unsafe {
        pn_mem_sh_limit(core::ptr::null(), core::ptr::null(), false, 0);
        pn_mem_sh_order(
            core::ptr::null(),
            4,
            0,
            0,
            core::ptr::null(),
            false,
            core::ptr::null(),
            0,
        );
        assert_eq!(pn_mem_sh_line(core::ptr::null_mut(), 0), 1);
        assert_eq!(pn_mem_sh_stats(core::ptr::null_mut()), 1);
    }
    assert!(!pn_mem_sh_tick(false));
    assert_eq!(
        unsafe { pn_mem_sh_stats(core::ptr::null_mut()) },
        0,
        "off forgot the counts"
    );
    pn_mem_sh_reset();
    assert_eq!(unsafe { pn_mem_sh_stats(core::ptr::null_mut()) }, 0);
}

#[test]
fn a_covered_use_after_the_release_still_holds_the_destroy() {
    let mut s = MemShadow::new();
    s.view(VIEW_1, IMG_A);
    s.use_view(VIEW_1, 3);
    s.release(IMG_A, 3, 6);
    assert!(s.use_view(VIEW_1, 6));
    s.destroyed(IMG_A, 5);
    assert_eq!(
        s.stats.destroy_early, 1,
        "destroyed before the covered use at 6 was done"
    );
    assert_eq!(s.stats.stale_uses, 0);
}

#[test]
fn any_use_of_a_destroyed_view_is_stale() {
    let mut s = MemShadow::new();
    s.view(VIEW_1, IMG_A);
    s.release(IMG_A, 2, 9);
    s.destroyed(IMG_A, 9);
    assert!(
        !s.use_view(VIEW_1, 3),
        "destroyed: even an old fence is a use of a dead object"
    );
    assert_eq!(s.stats.stale_uses, 1);
    s.view(VIEW_1, IMG_B); // the driver gives the handle out again
    assert!(s.use_view(VIEW_1, 10));
    assert_eq!(s.stats.stale_uses, 1);
}

#[test]
fn a_swap_moves_the_views_to_the_old_storage() {
    let mut s = MemShadow::new();
    s.view(VIEW_1, IMG_A);
    s.use_view(VIEW_1, 7);
    s.move_views(IMG_A, IMG_B); // IMG_B now holds A's old image and its views
    s.view(VIEW_2, IMG_A); // A's new image gets a new view
    s.destroyed(IMG_B, 7);
    assert_eq!(s.stats.differences(), 0, "{}", s.line());
    assert!(
        !s.use_view(VIEW_1, 8),
        "the old image's view, destroyed with it"
    );
    assert!(s.use_view(VIEW_2, 8));
    s.release(IMG_A, 8, 8);
    assert!(!s.use_view(VIEW_2, 9));
    assert_eq!(s.stats.stale_uses, 2);
    assert_eq!(s.stats.views, 2, "a move is not a new view");
}

#[test]
fn ticks_log_every_thirtieth_and_off_forgets() {
    let mut s = MemShadow::new();
    s.view(VIEW_1, IMG_A);
    s.release(IMG_A, 1, 1);
    s.use_view(VIEW_1, 2);
    assert_eq!(s.stats.stale_uses, 1);
    assert_eq!((1..=60).filter(|_| s.tick(true)).count(), 2);
    assert!(!s.tick(false));
    assert_eq!(s.stats, PnMemShadowStats::default());
    assert!(
        s.use_view(VIEW_1, 3),
        "after a reset the old release is forgotten"
    );
}
