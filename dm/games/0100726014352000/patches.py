# Diablo II: Resurrected (0100726014352000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's NSO build ID;
# CUTS, OBS and FRAME_STEP as described there ("Registered patches"). Patches of Nintendo SDK module builds are in dm/tools/sdk_patches.py
CUTS = {
  # 1.0.34.0 (v2228224) main: offline play is allowed only within 30 days of the last Battle.net login. main+0x1978ac reads the saved setting "User Last Online" (key at main+0x1d53e80,
  # through main+0xdf5fe0) and sets the offline-allowed flag [x20+0x2c] when it exists and now − it < 0x9356907420000 ns (30 days); with no such setting (a save that was never online)
  # the flag is 0. Without it the title's login (main+0x2d0710 → the account request state machine main+0xe114b0) fails, as the host is offline, and the game shows "Failed to
  # authenticate" and stays on the title; no answer of the host's nifm or account services passes it. Both stores now set 1: the game behaves as a console that was online within 30 days,
  # and the title goes to the main menu. (The check was first described in d2r-mobile's notes on a community offline fix; this cut is its own)
  'db0507f36b84200ac05f75d76ed5026f': [
    (0x1979bc, 'e8a79f1a', '28008052', 'offline allowed (last online within 30 days): cset w8,lt → mov w8,#1'),
    (0x1979c4, 'e8031f2a', '28008052', 'offline allowed (no "User Last Online" setting): mov w8,wzr → mov w8,#1'),
  ],
}

BINDING = [
    {'what': 'offline play without a recent Battle.net login', 'now': 'build', 'goal': 'game', 'purpose': 'runtime',
     'checked': '1.0.34.0 only',
     'why': 'the game reads a saved last-online time before allowing its offline mode',
     'blocked': 'other game builds are not verified'},
]
