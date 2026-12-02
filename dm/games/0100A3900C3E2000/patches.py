# Origami King 1.0.1: adapt the existing TTYD frame-step stub.
# The original store is the last instruction before clock updates; x16/x17 are dead.
from nso_asm import ADRP, B

def frame_step(ctx):
    here, emit, fs_site, fs_put, FS_STATE_OFF = ctx.here, ctx.emit, ctx.site, ctx.put, ctx.state
    fs_site(0x43eb04, '604600bd')
    start = here(); emit(ADRP(16, here(), FS_STATE_OFF))
    for w in (0xb9400211,   # ldr w17,[x16]          target fps (float bits; 0 = off)
              0x34000111,   # cbz w17,orig (+8)
              0xb9402211,   # ldr w17,[x16,#0x20]    step in vsyncs
              0x340000d1,   # cbz w17,orig (+6)      not decided yet
              0x1e230220,   # ucvtf s0,w17           the base clock's step
              0xf9401a10):  # ldr x16,[x16,#0x30]
        emit(w)
    emit(0x8b110210)                                                 # add x16,x16,x17
    emit(ADRP(17, here(), FS_STATE_OFF)); emit(0xf9001a30)           # str x16,[x17,#0x30]    vsyncs stepped
    emit(0xbd004660); emit(B(here(), 0x43eb08))                      # orig: str s0,[x19,#0x44]; back
    fs_put(0x43eb04, [B(0x43eb04, start)], 'frame step: the base clock steps by the host\'s vsyncs (state page target fps; 0 = the game\'s measured step)')

FRAME_STEP = {'e74395f066fd8ccb51ec17b39b3da2c8': frame_step}

BINDING = [{
    "what": "the base clock uses the host frame step",
    "now": "build", "goal": "game", "purpose": "frame rate",
    "why": "the native clock clamps the step to at least two vsyncs",
    "blocked": "no function-matched form of the frame step",
}]
