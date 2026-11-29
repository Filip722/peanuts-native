# PEANUTS begin: keep the opening crowd on its authored texture rows (issue #947).
import struct

# Sword 1.3.2 samples a float vector at main+0x599650. At +0x59968c, x8 points at
# the samples, w9 holds the current index, and the original fsub calculates the
# interpolation weight. This stub keeps that weight except on four sampled
# TranslateV0 tracks from Rose's opening. At zero weight the sampler returns
# the authored value at w9. x10-x14 are unused by the rest of the sampler.
# The stub fits between TEXT_END (0x1900f30) and RO_OFF (0x1901000) on the final
# executable page. CUTS checks both the branch site and the zero padding.
_SAMPLER = (
    0x1e213801,  # fsub s1, s0, s1
    0x1e202028,  # fcmp s1, #0.0
    0x540002e9,  # b.ls 0x1900f94 <sampler_return>
    0xb85fc10a,  # ldur w10, [x8, #-0x4]
    0x7100855f,  # cmp w10, #0x21
    0x54000281,  # b.ne 0x1900f94 <sampler_return>
    0xd28464ab,  # mov x11, #0x2325            // =8997
    0xf2b0844b,  # movk x11, #0x8422, lsl #16
    0xf2d39c8b,  # movk x11, #0x9ce4, lsl #32
    0xf2f97e4b,  # movk x11, #0xcbf2, lsl #48
    0xd280366c,  # mov x12, #0x1b3             // =435
    0xf2c0200c,  # movk x12, #0x100, lsl #32
    0xaa0803ed,  # mov x13, x8
    0xb84045ae,  # ldr w14, [x13], #0x4
    0xca0e016b,  # eor x11, x11, x14
    0x9b0c7d6b,  # mul x11, x11, x12
    0x7100054a,  # subs w10, w10, #0x1
    0x54ffff81,  # b.ne 0x1900f64 <sample_hash>
    0x1000014c,  # adr x12, 0x1900fa0 <fingerprints>
    0x5280008d,  # mov w13, #0x4               // =4
    0xf840858e,  # ldr x14, [x12], #0x8
    0xeb0e017f,  # cmp x11, x14
    0x54000080,  # b.eq 0x1900f98 <hold_sample>
    0x710005ad,  # subs w13, w13, #0x1
    0x54ffff81,  # b.ne 0x1900f80 <next_fingerprint>
    0x17b261bf,  # b 0x599690 <return_to_sampler>
    0x1e2703e1,  # fmov s1, wzr
    0x17b261bd,  # b 0x599690 <return_to_sampler>
)

# FNV-1a over the 33 little-endian sample words in each affected track.
_TRACKS = (
    0x1ce994fc433f675f,
    0x75a382ba78eee76b,
    0x7e6be74bef692a55,
    0x9369458b9b27675f,
)
_STUB = struct.pack(f'<{len(_SAMPLER)}I{len(_TRACKS)}Q', *_SAMPLER, *_TRACKS)

CUTS = {
    "a3b75bcd3311385aeed67fbeeb79cbb7": [
        (0x59968c, "0138211e", "299e4d14", "sample the opening crowd without blending atlas rows"),
        (0x1900f30, "00" * len(_STUB), _STUB.hex(), "guard the opening tracks and keep the original float interpolation for other tracks"),
    ],
}
BINDING = [
    {"what": "step four opening stadium crowd texture tracks",
     "now": "build", "goal": "game", "purpose": "rendering",
     "why": "the opening uses discrete atlas rows, and its float sampler blends between them at 60 fps",
     "checked": "Sword 1.3.2 main on AYN Thor, Turnip 27.0.0-R2 at 60 fps and Game owned 30",
     "blocked": "one build checked. Other stadium scenes use other tracks"},
]
# PEANUTS end
