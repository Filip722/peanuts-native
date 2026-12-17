"""Generate a reviewed A32 force list from PN's native declarations."""
from pathlib import Path
import re
import sys

# Adapted from seedds/nxnative gen_arm32_bridges.py (MIT, LICENSE-nxnative).
# Struct returns, pointers, big-stack entries and callbacks need separate adapters.
FORCE = re.compile(
    r'^\s*HLE_FORCE(?:_BIG)?\s*\(\s*"([A-Za-z0-9_]+)"\s*,\s*(?:WHY\s*)?"(?:[^"\\]|\\.)*"\s*,\s*'
    r'([^,]+?)\s*,\s*(\w+)\s*,\s*([^)]*)\)', re.M)
ALLOWED = {
    'hle_sdkinit.c': {
        'h_nndiagStartup': 'void', 'h_oe_Initialize': 'void', 'h_aoc_Initialize': 'void',
        'h_err_InitCtx': 'void', 'h_fs_InitApp': 'void', 'h_pctl_Initialize': 'void',
        'h_diag_AbortObs': 'void',
    },
    'hle_fs.c': {'h_fs_SetPrio': 'void', 'h_fs_AccessLog': 'unsigned',
                 'h_fs_AccessLogMask': 'unsigned'},
}
PARAMS = {'h_fs_SetPrio': 'int prio', 'h_fs_AccessLogMask': 'unsigned mask'}
ABI = {('void', 'void'): 'A32_VOID', ('unsigned', 'void'): 'A32_U32',
       ('void', 'int prio'): 'A32_VOID_I32', ('unsigned', 'unsigned mask'): 'A32_U32_U32'}


# Only the size_t argument changes its mangling between the two ABIs.
GRAPHICS = (
    ('hle_nv.c', '_ZN2nv18InitializeGraphicsEPvm', '_ZN2nv18InitializeGraphicsEPvj',
     'void', 'h_nv_Init', 'void *mem, unsigned long size', 'A32_NV_INIT'),
    ('nvn/hle_nvn.c', 'nvnBootstrapLoader', 'nvnBootstrapLoader',
     'void *', 'h_nvnBootstrapLoader', 'const char *name', 'A32_NV_BOOT'),
)


DISPLAY = (
    ('gfx/hle_vi.c', '_ZN2nn2vi10InitializeEv', 'void', 'h_vi_Init', 'void', 'A32_VOID'),
    ('gfx/hle_vi.c', '_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE',
     'Result', 'h_vi_OpenDisp', 'void **out', 'A32_VI_DISPLAY'),
    ('gfx/hle_vi.c', '_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE',
     'Result', 'h_vi_CreateLayer', 'void **out, void *disp', 'A32_VI_LAYER'),
    ('gfx/hle_vi.c', '_ZN2nn2vi19SetLayerScalingModeEPNS0_5LayerENS0_11ScalingModeE',
     'Result', 'h_vi_SetScaling', 'void *layer, int mode', 'A32_VI_SCALING'),
    ('gfx/hle_vi.c', '_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE',
     'Result', 'h_vi_GetNative', 'void **out, void *layer', 'A32_VI_WINDOW'),
    ('host/hle_sdk16.c', '_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE',
     'Result', 'h_vi_VsyncEvent', 'void *ev, void *disp', 'A32_VI_VSYNC'),
)


# Reviewed nn::oe bridges in engine/host/hle_oe.c: (fn, ret, params, abi, aux, guest_override_or_None)
OE = (
    ('h_oe_PhotoBegin', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_PhotoEnd', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_DemoExit', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_FinishLogo', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_InactivityExt', 'void', 'unsigned on', 'A32_VOID_I32', 0, None),
    ('h_oe_InactivityExtSafe', 'void', 'unsigned on', 'A32_VOID_I32', 0, None),
    ('h_oe_InactivityMode', 'int', 'void', 'A32_U32', 0, None),
    ('h_oe_EnableRec', 'void', 'void', 'A32_VOID', 0, None),
    ('h_applet_Aruid', 'uint64_t', 'void', 'A32_U64', 0, None),
    ('h_oe_PopLaunchParam', 'unsigned', 'size_t *out, uint8_t *buf, size_t n', 'A32_OE_POP_LAUNCH', 0,
     '_ZN2nn2oe21TryPopLaunchParameterEPjPvj'),
    ('h_oe_PrevProgram', 'int', 'void', 'A32_U32', 0, None),
    ('h_oe_DisableRec', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_MuteRec', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_UnmuteRec', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_EnableShot', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_DisableShot', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_BlockHome', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_UnblockHome', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_ShotOrient', 'void', 'int o', 'A32_VOID_I32', 0, None),
    ('h_oe_NoSleepBegin', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_NoSleepEnd', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_NoSleepQ', 'unsigned', 'void', 'A32_U32', 0, None),
    ('h_oe_InactivityExtQ', 'unsigned', 'void', 'A32_U32', 0, None),
    ('h_oe_CopyrightInit', 'void', 'void *buf, size_t n', 'A32_VOID_BUF_SZ', 0,
     '_ZN2nn2oe30InitializeCopyrightFrameBufferEPvj'),
    ('h_oe_CopyrightVisible', 'void', 'int on', 'A32_VOID_I32', 0, None),
    ('h_oe_GetOpMode', 'int', 'void', 'A32_U32', 0, None),
    ('h_oe_GetPerfMode', 'int', 'void', 'A32_U32', 0, None),
    ('h_oe_CpuOc', 'unsigned', 'void', 'A32_U32', 0, None),
    ('h_oe_SetCpuOc', 'void', 'unsigned on', 'A32_VOID_I32', 0, None),
    ('h_oe_GfxScale', 'int', 'void', 'A32_U32', 0, None),
    ('h_oe_GfxScaleParams', 'unsigned', 'void', 'A32_U32', 0, None),
    ('h_oe_GfxScaleNotify', 'void', 'unsigned on', 'A32_VOID_I32', 0, None),
    ('h_oe_DefRes', 'void', 'int *w, int *h', 'A32_VOID_P32W_P32W', 0, None),
    ('h_oe_GetPerfCfg', 'int', 'int mode', 'A32_U32_U32', 0, None),
    ('h_oe_AlbumOrient', 'void', 'int o', 'A32_VOID_I32', 0, None),
    ('h_oe_AlbumNotifyOff', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_AlbumNotifyOn', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_StoreDemo', 'unsigned', 'void', 'A32_U32', 0, None),
    ('h_oe_SetPerfCfg', 'void', 'int mode, int cfg', 'A32_VOID_I32_I32', 0, None),
    ('h_oe_GetFocus', 'int', 'void', 'A32_U32', 0, None),
    ('h_oe_SetFocusMode', 'void', 'int m', 'A32_VOID_I32', 0, None),
    ('h_oe_TryPopMsg', 'unsigned', 'uint32_t *msg', 'A32_U32_P32W', 0, None),
    ('h_oe_PopMsg', 'uint32_t', 'void', 'A32_U32', 0, None),
    ('h_oe_GetMsgEv', 'void *', 'void', 'A32_OE_MSG_EV', 0, None),
    ('h_oe_SetResumeNtf', 'void', 'unsigned on', 'A32_VOID_I32', 0, None),
    ('h_oe_SetOpModeNtf', 'void', 'unsigned on', 'A32_VOID_I32', 0, None),
    ('h_oe_SetPerfModeNtf', 'void', 'unsigned on', 'A32_VOID_I32', 0, None),
    ('h_oe_GetLang', 'uint64_t', 'void', 'A32_SRET_U64', 0, None),
    ('h_oe_GetRegion', 'int', 'void', 'A32_U32', 0, None),
    ('h_oe_LangLimited', 'unsigned', 'void', 'A32_U32', 0, None),
    ('h_oe_GetDevId', 'void', 'uint8_t *uuid', 'A32_HID_BUF1', 16, None),
)


# Reviewed nn::hid bridges in engine/host/hle_hid.c: (fn, ret, params, abi, aux, guest_override_or_None)
HID = (
    ('h_hid_InitNpad', 'void', 'void', 'A32_VOID', 0, None),
    ('h_hid_SetIds', 'void', 'const uint32_t *ids, uint64_t n', 'A32_HID_SET_IDS', 0,
     '_ZN2nn3hid22SetSupportedNpadIdTypeEPKjj'),
    ('h_hid_SetStyles', 'void', 'uint32_t styles', 'A32_VOID_I32', 0, None),
    ('h_hid_GetStyles', 'uint32_t', 'void', 'A32_U32', 0, None),
    ('h_hid_GetStyle', 'uint32_t', 'const uint32_t *id', 'A32_U32_P32', 0, None),
    ('h_hid_StateFullKey', 'void', 'NpadState *s, const uint32_t *id', 'A32_HID_STATE_ID', 0x28, None),
    ('h_hid_StateHandheld', 'void', 'NpadState *s, const uint32_t *id', 'A32_HID_STATE_ID', 0x28, None),
    ('h_hid_StateJoyDual', 'void', 'NpadState *s, const uint32_t *id', 'A32_HID_STATE_ID', 0x28, None),
    ('h_hid_StateJoyLeft', 'void', 'NpadState *s, const uint32_t *id', 'A32_HID_STATE_ID', 0x28, None),
    ('h_hid_StateJoyRight', 'void', 'NpadState *s, const uint32_t *id', 'A32_HID_STATE_ID', 0x28, None),
    ('h_hid_StatesFullKey', 'int', 'NpadState *s, int n, const uint32_t *id', 'A32_HID_STATES_ID', 0x28, None),
    ('h_hid_StatesHandheld', 'int', 'NpadState *s, int n, const uint32_t *id', 'A32_HID_STATES_ID', 0x28, None),
    ('h_hid_StatesJoyDual', 'int', 'NpadState *s, int n, const uint32_t *id', 'A32_HID_STATES_ID', 0x28, None),
    ('h_hid_StatesJoyLeft', 'int', 'NpadState *s, int n, const uint32_t *id', 'A32_HID_STATES_ID', 0x28, None),
    ('h_hid_StatesJoyRight', 'int', 'NpadState *s, int n, const uint32_t *id', 'A32_HID_STATES_ID', 0x28, None),
    ('h_hid_Disconnect', 'void', 'const uint32_t *id', 'A32_VOID_P32', 0, None),
    ('h_hid_HoldType', 'void', 'int t', 'A32_VOID_I32', 0, None),
    ('h_hid_GetHold', 'int', 'void', 'A32_U32', 0, None),
    ('h_hid_GetComm', 'int', 'void', 'A32_U32', 0, None),
    ('h_hid_SetComm', 'void', 'int m', 'A32_VOID_I32', 0, None),
    ('h_hid_GetHh', 'int', 'void', 'A32_U32', 0, None),
    ('h_hid_SetHh', 'void', 'int m', 'A32_VOID_I32', 0, None),
    ('h_hid_GetJoyAssign', 'int', 'const uint32_t *id', 'A32_U32_P32', 0, None),
    ('h_hid_JoySingle', 'void', 'const uint32_t *id', 'A32_VOID_P32', 0, None),
    ('h_hid_JoyDual', 'void', 'const uint32_t *id', 'A32_VOID_P32', 0, None),
    ('h_hid_JoySingleT', 'void', 'const uint32_t *id, int t', 'A32_VOID_P32_I32', 0, None),
    ('h_hid_JoySingleOut', 'int', 'uint32_t *out, const uint32_t *id, int t', 'A32_HID_JOY_SINGLE_OUT', 0, None),
    ('h_hid_Merge', 'Result', 'const uint32_t *a, const uint32_t *b', 'A32_U32_P32_P32', 0, None),
    ('h_hid_Swap', 'void', 'const uint32_t *a, const uint32_t *b', 'A32_VOID_P32_P32', 0, None),
    ('h_hid_LrStart', 'void', 'void', 'A32_VOID', 0, None),
    ('h_hid_LrStop', 'void', 'void', 'A32_VOID', 0, None),
    ('h_hid_BindStyleEv', 'void', 'const uint32_t *id, void *ev, int clear', 'A32_HID_BIND_STYLE_EV', 0, None),
    ('h_hid_Led', 'uint8_t', 'const uint32_t *id', 'A32_U8_P32', 0, None),
    ('h_hid_Color', 'Result', 'uint32_t *c, const uint32_t *id', 'A32_HID_COLOR1', 0, None),
    ('h_hid_Color2', 'Result', 'uint32_t *l, uint32_t *r, const uint32_t *id', 'A32_HID_COLOR2', 0, None),
    ('h_hid_ShowCtrl', 'Result', 'int32_t *info, const int8_t *arg', 'A32_HID_SHOW_CTRL', 0, None),
    ('h_hid_ShowCtrl0', 'Result', 'const int8_t *arg', 'A32_HID_SHOW_CTRL0', 0, None),
    ('h_hid_Strap', 'Result', 'void', 'A32_U32', 0, None),
    ('h_hid_FwUpd', 'Result', 'const void *arg', 'A32_U32_P32', 0, None),
    ('h_hid_SixHandles', 'int', 'uint32_t *h, int n, const uint32_t *id, uint32_t style', 'A32_HID_HANDLES', 0, None),
    ('h_hid_SixStart', 'void', 'const uint32_t *h', 'A32_VOID_P32', 0, None),
    ('h_hid_SixStop', 'void', 'const uint32_t *h', 'A32_VOID_P32', 0, None),
    ('h_hid_SixState', 'void', 'SixAxisState *s, const uint32_t *h', 'A32_HID_STATE_ID', 0x60, None),
    ('h_hid_SixStates', 'int', 'SixAxisState *out, int n, const uint32_t *h', 'A32_HID_STATES_ID', 0x60, None),
    ('h_hid_SixRest', 'unsigned', 'const uint32_t *h', 'A32_U32_P32', 0, None),
    ('h_hid_FusionFin', 'void', 'void', 'A32_VOID', 0, None),
    ('h_hid_SixFusionOn', 'void', 'const uint32_t *h, uint32_t on', 'A32_VOID_P32_I32', 0, None),
    ('h_hid_SixFusionQ', 'unsigned', 'const uint32_t *h', 'A32_U32_P32', 0, None),
    ('h_hid_GyroGet', 'int', 'const uint32_t *h', 'A32_U32_P32', 0, None),
    ('h_hid_GyroSet', 'void', 'const uint32_t *h, const int *m', 'A32_VOID_P32_P32', 0, None),
    ('h_hid_FusionGet', 'void', 'float *a, float *b, const uint32_t *h', 'A32_HID_FUSION_GET', 0, None),
    ('h_hid_FusionSet', 'void', 'const uint32_t *h, float a, float b', 'A32_HID_FUSION_SET', 0, None),
    ('h_hid_FusionReset', 'void', 'const uint32_t *h', 'A32_VOID_P32', 0, None),
    ('h_hid_SixFw', 'unsigned', 'const uint32_t *h', 'A32_U32_P32', 0, None),
    ('h_hid_SevenInit', 'Result', 'void *buf, size_t n', 'A32_HID_SEVEN_INIT', 0,
     '_ZN2nn3hid28InitializeSevenSixAxisSensorEPvj'),
    ('h_hid_SevenFini', 'Result', 'void', 'A32_U32', 0, None),
    ('h_hid_SevenStart', 'Result', 'void', 'A32_U32', 0, None),
    ('h_hid_SevenStop', 'Result', 'void', 'A32_U32', 0, None),
    ('h_hid_SevenReset', 'void', 'void', 'A32_VOID', 0, None),
    ('h_hid_SevenStates', 'int', 'void *out, int n', 'A32_HID_BUFN', 0x60, None),
    ('h_hid_SevenRest', 'unsigned', 'void', 'A32_U32', 0, None),
    ('h_hid_VibPermit', 'unsigned', 'void', 'A32_U32', 0, None),
    ('h_hid_VibHandles', 'int', 'uint32_t *h, int n, const uint32_t *id, uint32_t style', 'A32_HID_HANDLES', 0, None),
    ('h_hid_InitVib', 'void', 'const uint32_t *h', 'A32_VOID_P32', 0, None),
    ('h_hid_SendVib', 'void', 'const uint32_t *h, const dm_vibration *v', 'A32_HID_VIB_SEND', 0, None),
    ('h_hid_SendVibs', 'Result', 'const uint32_t *h, const dm_vibration *v, int n', 'A32_HID_VIB_SENDS', 0, None),
    ('h_hid_VibInfo', 'void', 'uint32_t *info, const uint32_t *h', 'A32_HID_STATE_ID', 8, None),
    ('h_hid_VibMounted', 'unsigned', 'const uint32_t *h', 'A32_U32_P32', 0, None),
    ('h_hid_VibMountedOunce', 'unsigned', 'const uint32_t *h', 'A32_U32_P32', 0, None),
    ('h_hid_VibActual', 'void', 'dm_vibration *v, const uint32_t *h', 'A32_HID_STATE_ID', 16, None),
    ('h_hid_InitTouch', 'void', 'void', 'A32_VOID', 0, None),
    ('h_hid_InitTouch2', 'void', 'int a, int b', 'A32_VOID_I32_I32', 0, None),
    ('h_hid_InitGesture', 'void', 'void', 'A32_VOID', 0, None),
    ('h_hid_InitGesture2', 'void', 'int width, int height', 'A32_VOID_I32_I32', 0, None),
    ('h_hid_Gestures', 'int', 'void *out, int n', 'A32_HID_BUFN', 0x60, None),
    ('h_hid_DbgPadInit', 'void', 'void', 'A32_VOID', 0, None),
    ('h_hid_DbgPadState', 'void', 'void *st', 'A32_HID_BUF1', 0x20, None),
    ('h_hid_DbgPadStates', 'int', 'uint8_t *s, int n', 'A32_HID_BUFN', 0x20, None),
    ('h_hid_InitMouse', 'void', 'void', 'A32_VOID', 0, None),
    ('h_hid_MouseState', 'void', 'void *s', 'A32_HID_BUF1', 0x28, None),
    ('h_hid_MouseStates', 'int', 'void *out, int n', 'A32_HID_BUFN', 0x28, None),
    ('h_hid_InitKbd', 'void', 'void', 'A32_VOID', 0, None),
    ('h_hid_KbdState', 'void', 'void *s', 'A32_HID_BUF1', 0x30, None),
    ('h_hid_KbdStates', 'int', 'uint8_t *s, int n', 'A32_HID_BUFN', 0x30, None),
    ('h_kpr_Map', 'void', 'void *map', 'A32_HID_BUF1', 0x1000, None),
)


# Reviewed nn::oe / nn::settings / nn::time / nn::nfc / nn::pl / nn::diag in engine/host/hle_sdk16.c.
SDK16 = (
    ('h_oe_CpuBoost', 'void', 'int m', 'A32_VOID_I32', 0, None),
    ('h_oe_DispVer', 'void', 'char *v', 'A32_HID_BUF1', 16, None),
    ('h_oe_GetVolBal', 'void', 'float *sys, float *app', 'A32_VOID_P32W_P32W', 0, None),
    ('h_oe_SetVolBal', 'void', 'float sys, float app', 'A32_VOID_F32_F32', 0, None),
    ('h_oe_ActiveTime', 'int64_t', 'void', 'A32_SRET_U64', 0, None),
    ('h_oe_EnterExit', 'void', 'void', 'A32_VOID', 0, None),
    ('h_oe_LeaveExit', 'void', 'void', 'A32_VOID', 0, None),
    ('h_set_LangEq', 'unsigned', 'const int32_t *lang, const char *code', 'A32_U32_P32_P64', 0, None),
    ('h_set_LangEq2', 'unsigned', 'const char *code, const int32_t *lang', 'A32_U32_P64_P32', 0, None),
    ('h_set_LangMake', 'uint64_t', 'int lang', 'A32_SRET_U64_I32', 0, None),
    ('h_set_AvailLang', 'int', 'char *out, int count', 'A32_HID_BUFN', 8, None),
    ('h_set_AvailLangN', 'int', 'void', 'A32_U32', 0, None),
    ('h_time_ToCalUtc', 'uint64_t', 'const int64_t *t', 'A32_SRET_U64_P64', 0, None),
    ('h_time_LocName', 'Result', 'char *out', 'A32_RES_BUF1', 0x24, None),
    ('h_time_NetNow', 'Result', 'int64_t *out', 'A32_RES_BUF1', 8, None),
    ('h_time_Finalize', 'Result', 'void', 'A32_U32', 0, None),
    ('h_time_NcCtor', 'void', 'void *self', 'A32_VOID_OBJ', 0, None),
    ('h_time_NcDtor', 'void', 'void *self', 'A32_VOID_OBJ', 0, None),
    ('h_time_NcInit', 'Result', 'void *self, int mode', 'A32_U32_OBJ_I32', 0, None),
    ('h_time_NcResult', 'Result', 'void *self', 'A32_U32_OBJ', 0, None),
    ('h_nfc_Init', 'void', 'void', 'A32_VOID', 0, None),
    ('h_nfc_Fini', 'void', 'void', 'A32_VOID', 0, None),
    ('h_nfc_State', 'int', 'void', 'A32_U32', 0, None),
    ('h_nfc_Enabled', 'unsigned', 'void', 'A32_U32', 0, None),
    ('h_pl_IsOunce', 'unsigned', 'void', 'A32_U32', 0, None),
    ('h_pl_ReqLoad', 'void', 'int type', 'A32_VOID_I32', 0, None),
    ('h_pl_IsVr', 'unsigned', 'void', 'A32_U32', 0, None),
    ('h_pl_BeginVr', 'Result', 'void', 'A32_U32', 0, None),
    ('h_pl_EndVr', 'void', 'void', 'A32_VOID', 0, None),
    ('h_diag_Put', 'void', 'const void *meta, const char *s, size_t n', 'A32_DIAG_PUT', 0,
     '_ZN2nn4diag6detail7PutImplERKNS0_11LogMetaDataEPKcj'),
    ('h_diag_Bt', 'int', 'uint64_t *out, int n', 'A32_DIAG_BT', 0,
     '_ZN2nn4diag12GetBacktraceEPji'),
    ('h_diag_SymName', 'uint64_t', 'char *buf, size_t n, uint64_t addr', 'A32_DIAG_SYM', 0,
     '_ZN2nn4diag13GetSymbolNameEPcjj'),
)


# Reviewed nn::time bridges in engine/host/hle_time.c.
TIME = (
    ('h_time_Initialize', 'Result', 'void', 'A32_U32', 0, None),
    ('h_time_IsInitialized', 'int', 'void', 'A32_U32', 0, None),
    ('h_time_SteadyNow', 'Result', 'uint8_t *out', 'A32_RES_BUF1', 24, None),
    ('h_time_SteadyNowFn', 'Result', 'uint8_t *out', 'A32_RES_BUF1', 24, None),
    ('h_time_GetCurrentTime', 'Result', 'int64_t *out', 'A32_RES_BUF1', 8, None),
    ('h_time_AdjGetCurrentTime', 'Result', 'int64_t *out', 'A32_RES_BUF1', 8, None),
    ('h_time_GetContext', 'Result', 'uint8_t *out', 'A32_RES_BUF1', 32, None),
    ('h_time_now', 'int64_t', 'void', 'A32_SRET_U64', 0, None),
    ('h_time_ToCalendarTime', 'Result', 'CalendarTime *ct, CalendarAdditionalInfo *ai, const int64_t *pt',
     'A32_TIME_TO_CAL', 0, None),
    ('h_time_LoadRule', 'Result', 'void *rule, const char *name', 'A32_TIME_LOAD_RULE', 0, None),
    ('h_time_ToCalendarTimeRule', 'Result',
     'CalendarTime *ct, CalendarAdditionalInfo *ai, const int64_t *pt, const void *rule',
     'A32_TIME_TO_CAL_RULE', 0, None),
    ('h_time_NetAccurate', 'unsigned', 'void', 'A32_U32', 0, None),
    ('h_time_Snapshot', 'Result', 'uint8_t *s', 'A32_RES_BUF1', 0xd0, None),
    ('h_time_AdjSnapshot', 'Result', 'uint8_t *s', 'A32_RES_BUF1', 0xd0, None),
    ('h_time_SpanBetween', 'unsigned', 'int64_t *out, const uint8_t *a, const uint8_t *b',
     'A32_TIME_SPAN_BETWEEN', 0, None),
    ('h_time_UserDiff', 'int64_t', 'const uint8_t *a, const uint8_t *b', 'A32_TIME_USER_DIFF', 0, None),
    ('h_time_ToPosixTime', 'Result', 'int *count, int64_t *out, int n, const CalendarTime *ct',
     'A32_TIME_TO_POSIX', 0, None),
    ('h_time_ToPosixTimeRule', 'Result',
     'int *count, int64_t *out, int n, const CalendarTime *ct, const void *rule',
     'A32_TIME_TO_POSIX_RULE', 0, None),
    ('h_time_ToPosixUtc', 'int64_t', 'const CalendarTime *ct', 'A32_SRET_U64_P64', 0, None),
    ('h_time_ClaimBenefit', 'int',
     'void *ctx, const void *snapshot, const void *max_error, int64_t interval, const void *check',
     'A32_TIME_CLAIM_BENEFIT', 0, None),
)


MII = (
    ('h_mii_Init', 'Result', 'void *self', 'A32_U32_OBJ', 0, None),
    ('h_mii_GetE', 'Result', 'void *self, int *out, void *buf, int n, int src',
     'A32_MII_GET', 0x5c, None),  # CharInfo and its source
)


# Reviewed nn::account bridges in engine/host/hle_account.c.
ACCOUNT = (
    ('h_acc_Init', 'void', 'void', 'A32_VOID', 0, None),
    ('h_acc_ListOpen', 'Result', 'int *n, Uid *out, int max', 'A32_ACC_LIST', 16, None),
    ('h_acc_ListAll', 'Result', 'int *n, Uid *out, int max', 'A32_ACC_LIST', 16, None),
    ('h_acc_ListQual', 'Result', 'int *n, Uid *out, int max', 'A32_ACC_LIST', 16, None),
    ('h_acc_ShowSel', 'Result', 'Uid *out, const void *settings', 'A32_ACC_SHOW_SEL', 0, None),
    ('h_acc_PopOpen', 'void', 'int *n, UserHandle *out, int max', 'A32_ACC_POP', 24, None),
    ('h_acc_PushOpen', 'void', 'void', 'A32_VOID', 0, None),
    ('h_acc_TryOpenPre', 'unsigned', 'UserHandle *h', 'A32_RES_BUF1', 24, None),
    ('h_acc_OpenPre', 'Result', 'UserHandle *h', 'A32_RES_BUF1', 24, None),
    ('h_acc_LastOpened', 'Result', 'Uid *out', 'A32_RES_BUF1', 16, None),
    ('h_acc_OpenUser', 'Result', 'UserHandle *h, const Uid *uid', 'A32_RES_OUT24_IN16', 0, None),
    ('h_acc_GetUserId', 'Result', 'Uid *out, const UserHandle *h', 'A32_RES_OUT16_IN24', 0, None),
    ('h_acc_GetNick', 'Result', 'char *nick, const Uid *uid', 'A32_RES_OUT33_IN16', 0, None),
    ('h_acc_EnsureNsa', 'Result', 'const UserHandle *h', 'A32_U32_OBJ', 0, None),
    ('h_acc_GetNsaId', 'Result', 'void *id, const UserHandle *h', 'A32_U32_OBJ2', 0, None),
    ('h_acc_LoadTok', 'Result', 'uint64_t *n, char *buf, uint64_t sz, const UserHandle *h',
     'A32_ACC_LOAD_TOK', 0,
     '_ZN2nn7account37LoadNetworkServiceAccountIdTokenCacheEPjPcjRKNS0_10UserHandleE'),
    ('h_acc_ShowLic', 'Result', 'const UserHandle *h', 'A32_U32_OBJ', 0, None),
    ('h_acc_LoadNaInfo', 'Result', 'void *info, const UserHandle *h, void *buf, uint64_t sz',
     'A32_U32_OBJ4_U64', 0,
     '_ZN2nn7account29LoadCachedNintendoAccountInfoEPNS0_25CachedNintendoAccountInfoERKNS0_10UserHandleEPvj'),
    ('h_acc_AcCtor', 'void', 'void *self', 'A32_VOID_OBJ', 0, None),
    ('h_acc_EnsureTokAsync', 'Result', 'void *ctx, const UserHandle *h', 'A32_U32_OBJ2', 0, None),
    ('h_acc_AcGetEv', 'Result', 'void *self, void *ev', 'A32_SYS_EVENT_R1_SIG', 0, None),
    ('h_acc_AcGetRes', 'Result', 'void *self', 'A32_U32_OBJ', 0, None),
    ('h_acc_NaCtor', 'void', 'void *self', 'A32_VOID_OBJ', 0, None),
    ('h_acc_NaDtor', 'void', 'void *self', 'A32_VOID_OBJ', 0, None),
    ('h_acc_NaCreate', 'Result',
     'void *ctx, const UserHandle *h, const void *prm, void *buf, uint64_t sz',
     'A32_U32_OBJ5_U64', 0,
     '_ZN2nn7account41CreateNintendoAccountAuthorizationRequestEPNS0_42NintendoAccountAuthorizationRequestContextERKNS0_10UserHandleERKNS0_45NintendoAccountAuthorizationRequestParametersEPvj'),
    ('h_acc_NaGetEv', 'Result', 'void *self, void *ev', 'A32_SYS_EVENT_R1_SIG', 0, None),
    ('h_acc_NaGetRes', 'Result', 'void *self', 'A32_U32_OBJ', 0, None),
    ('h_acc_NaGetTok', 'Result', 'void *self, uint64_t *n, char *buf, uint64_t sz',
     'A32_ACC_NA_GET_STR', 0,
     '_ZN2nn7account42NintendoAccountAuthorizationRequestContext10GetIdTokenEPjPcj'),
    ('h_acc_NaGetCode', 'Result', 'void *self, uint64_t *n, char *buf, uint64_t sz',
     'A32_ACC_NA_GET_STR', 0,
     '_ZN2nn7account42NintendoAccountAuthorizationRequestContext20GetAuthorizationCodeEPjPcj'),
    ('h_acc_NaGetState', 'Result', 'void *self, uint64_t *n, char *buf, uint64_t sz',
     'A32_ACC_NA_GET_STR', 0,
     '_ZN2nn7account42NintendoAccountAuthorizationRequestContext8GetStateEPjPcj'),
    ('h_acc_UserCount', 'Result', 'int *n', 'A32_RES_BUF1', 4, None),
    ('h_acc_Exists', 'Result', 'uint8_t *out, const Uid *uid', 'A32_RES_OUT1_IN16', 0, None),
    ('h_acc_ShowCreator', 'Result', 'void', 'A32_U32', 0, None),
    ('h_acc_LoadImage', 'Result', 'uint64_t *n, void *buf, uint64_t sz, const Uid *uid',
     'A32_ACC_LOAD_IMAGE', 0, '_ZN2nn7account16LoadProfileImageEPjPvjRKNS0_3UidE'),
    ('h_acc_StoreThumb', 'Result', 'const Uid *uid, const void *img, uint64_t n',
     'A32_U32_OBJ3_U64', 0, '_ZN2nn7account27StoreSaveDataThumbnailImageERKNS0_3UidEPKvj'),
    ('h_acc_DeleteThumb', 'Result', 'const Uid *uid', 'A32_U32_OBJ', 0, None),
    ('h_acc_NsaAvail', 'Result', 'uint8_t *out, const UserHandle *h', 'A32_RES_OUT1_IN24', 0, None),
    ('h_acc_CloseUser', 'void', 'const UserHandle *h', 'A32_VOID_OBJ', 0, None),
    ('h_acc_AcCancel', 'Result', 'void *self', 'A32_U32_OBJ', 0, None),
    ('h_acc_AcHasDone', 'Result', 'void *self, uint8_t *done', 'A32_ACC_AC_HAS_DONE', 0, None),
    ('h_acc_AcDtor', 'void', 'void *self', 'A32_VOID_OBJ', 0, None),
    ('h_acc_AcMove', 'void *', 'void *self, void *other', 'A32_ACC_AC_MOVE', 0, None),
)


# Reviewed appletOE-backed save/cache metadata bridges in engine/host/hle_fs.c.
# These do not touch hle_fs.c's mount table and interoperate cleanly with fsp-srv IPC.
FS_SAVE = (
    ('h_fs_EnsureSave', 'Result', 'const void *uid', 'A32_RES_IN16', 0, None),
    ('h_fs_SaveExists', 'unsigned', 'const void *uid', 'A32_RES_IN16', 0, None),
    ('h_fs_SaveExisting', 'int', 'uint64_t app, const void *uid', 'A32_RES_U64_IN16', 0, None),
    ('h_fs_SaveSize', 'Result', 'int64_t *size, int64_t *journal, const void *uid',
     'A32_RES_OUT64_OUT64_IN16', 0, '_ZN2nn2fs15GetSaveDataSizeEPxS1_RKNS_7account3UidE'),
    ('h_fs_SaveSizeMax', 'Result', 'int64_t *size, int64_t *journal',
     'A32_RES_OUT64_OUT64', 0, '_ZN2nn2fs18GetSaveDataSizeMaxEPxS1_'),
    ('h_fs_DeviceSaveSize', 'Result', 'int64_t *size, int64_t *journal',
     'A32_RES_OUT64_OUT64', 0, '_ZN2nn2fs21GetDeviceSaveDataSizeEPxS1_'),
    ('h_fs_ExtendSave', 'Result', 'const void *uid, int64_t size, int64_t journal',
     'A32_RES_IN16_I64_I64', 0, '_ZN2nn2fs14ExtendSaveDataERKNS_7account3UidExx'),
    ('h_fs_ExtendDeviceSave', 'Result', 'int64_t size, int64_t journal',
     'A32_RES_I64_I64', 0, '_ZN2nn2fs20ExtendDeviceSaveDataExx'),
    ('h_fs_CreateCache', 'Result', 'int index, int64_t size, int64_t journal',
     'A32_RES_I32_I64_I64', 0, '_ZN2nn2fs18CreateCacheStorageEixx'),
    ('h_fs_DeleteCache', 'Result', 'int index', 'A32_U32_U32', 0, None),
    ('h_fs_CacheMax', 'Result', 'int *index_max, int64_t *size_max',
     'A32_RES_OUT32_OUT64', 0, '_ZN2nn2fs18GetCacheStorageMaxEPiPx'),
    ('h_fs_CacheSize', 'Result', 'int64_t *size, int64_t *journal, int index',
     'A32_RES_OUT64_OUT64_I32', 0, '_ZN2nn2fs19GetCacheStorageSizeEPxS1_i'),
    ('h_fs_RestoreFlag', 'Result', 'uint8_t *out, const char *name', 'A32_RES_OUT1_STR', 0, None),
)


# Reviewed nn::aoc / nn::pctl / nn::err / nn::nsd bridges in engine/host/hle_misc.c.
MISC = (
    ('h_aoc_Count', 'int', 'void', 'A32_U32', 0, None),
    ('h_aoc_List', 'int', 'int *out, int off, int n', 'A32_AOC_LIST', 0, None),
    ('h_aoc_GetEv', 'void', 'void *ev', 'A32_SYS_EVENT_R0_UNSIG', 0, None),
    ('h_aoc_LostErr', 'void', 'const int *idx, int n', 'A32_VOID_OBJ_I32', 0, None),
    ('h_err_ShowError', 'void', 'Result r', 'A32_VOID_I32', 0, None),
    ('h_nsd_Resolve', 'Result', 'void *out, const void *in', 'A32_U32_OBJ2', 0, None),
    ('h_nsd_ResolveEx', 'Result', 'void *out, const void *in', 'A32_U32_OBJ2', 0, None),
    ('h_pctl_CheckFree', 'unsigned', 'unsigned show_ui', 'A32_U32_U32', 0, None),
    ('h_pctl_TryBegin', 'unsigned', 'unsigned show_ui', 'A32_U32_U32', 0, None),
    ('h_pctl_GetStereo', 'unsigned', 'void', 'A32_U32', 0, None),
    ('h_pctl_SetStereo', 'void', 'unsigned on', 'A32_VOID_I32', 0, None),
    ('h_pctl_ConfStereo', 'Result', 'void', 'A32_U32', 0, None),
    ('h_pctl_ReqStereo', 'Result', 'void', 'A32_U32', 0, None),
    ('h_pctl_End', 'void', 'void', 'A32_VOID', 0, None),
    ('h_pctl_IsFree', 'unsigned', 'void', 'A32_U32', 0, None),
    ('h_pctl_CheckAgc', 'unsigned', 'const void *uid', 'A32_U32_OBJ', 0, None),
    ('h_pctl_Stereo', 'unsigned', 'unsigned show_ui', 'A32_U32_U32', 0, None),
)


# Reviewed nn::nifm / nn::socket init bridges in engine/host/hle_net.c.
NET = (
    ('h_socket_Initialize', 'Result', 'const void *cfg', 'A32_U32_OBJ', 0, None),
    ('h_socket_InitializeInternal', 'Result', 'int n', 'A32_U32_U32', 0, None),
    ('h_nifm_Initialize', 'Result', 'void', 'A32_U32', 0, None),
    ('h_nifm_Submit', 'void', 'void', 'A32_VOID', 0, None),
    ('h_nifm_Cancel', 'void', 'void', 'A32_VOID', 0, None),
    ('h_nifm_OnHold', 'int', 'void', 'A32_U32', 0, None),
    ('h_nifm_Available', 'int', 'void', 'A32_U32', 0, None),
    ('h_nifm_HandleErr', 'unsigned', 'void', 'A32_U32', 0, None),
    ('h_nifm_GetIp', 'Result', 'uint32_t *a', 'A32_U32_P32W_OPT', 0, None),
    ('h_nifm_GetProxy', 'Result', 'void *p', 'A32_U32_OBJ', 0, None),
)


# Reviewed nn::prepo / nn::nifm / nn::nsd / nn::err / nn::bcat / nn::album in engine/host/hle_offline.c.
OFFLINE = (
    ('h_prepo_SaveU', 'Result', 'void *self, const void *uid', 'A32_U32_OBJ2', 0, None),
    ('h_prepo_Save', 'Result', 'void *self', 'A32_U32_OBJ', 0, None),
    ('h_prepo_Init', 'Result', 'void', 'A32_U32', 0, None),
    ('h_prepo_AddSess', 'Result', 'void *rep, const char *key', 'A32_U32_OBJ2', 0, None),
    ('h_prepo_AddNet', 'Result', 'void *rep, const char *a, const char *b, const char *c',
     'A32_U32_OBJ4', 0, None),
    ('h_prepo_Tx', 'Result', 'void', 'A32_U32', 0, None),
    ('h_sk_Init4', 'Result', 'void *mem, uint64_t sz, uint64_t alloc, int conc', 'A32_SK_INIT4', 0,
     '_ZN2nn6socket10InitializeEPvjji'),
    ('h_sk_Fini', 'Result', 'void', 'A32_U32', 0, None),
    ('h_nifm_LocalMode', 'void', 'unsigned on', 'A32_VOID_I32', 0, None),
    ('h_nifm_SubmitWait', 'void', 'void', 'A32_VOID', 0, None),
    ('h_nifm_IpCfg', 'Result', 'uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d, uint32_t *e',
     'A32_NIFM_IP_CFG', 0, None),
    ('h_nifm_IpCfg10', 'Result', 'uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d, uint32_t *e',
     'A32_NIFM_IP_CFG', 0, None),
    ('h_nifm_GetIp10', 'Result', 'uint32_t *a', 'A32_U32_P32W_OPT', 0, None),
    ('h_nsd_EnvId', 'void', 'char *out', 'A32_HID_BUF1', 8, None),
    ('h_nsd_EnvType', 'uint32_t', 'void', 'A32_U32', 0, None),
    ('h_err_ShowCode', 'void', 'uint64_t code', 'A32_VOID_U64', 0, None),
    ('h_err_ShowVar', 'void', 'const void *v', 'A32_VOID_OBJ', 0, None),
    ('h_err_AocVer', 'void', 'void', 'A32_VOID', 0, None),
    ('h_err_AppVer', 'void', 'void', 'A32_VOID', 0, None),
    ('h_err_ShowApp', 'void', 'const void *arg', 'A32_VOID_OBJ', 0, None),
    ('h_err_ShowNet', 'void', 'uint64_t code', 'A32_VOID_U64', 0, None),
    ('h_bcat_Init', 'void', 'void', 'A32_VOID', 0, None),
    ('h_bcat_Mount', 'Result', 'void', 'A32_U32', 0, None),
    ('h_bcat_Unmount', 'void', 'void', 'A32_VOID', 0, None),
    ('h_album_Init', 'void', 'void', 'A32_VOID', 0, None),
    ('h_album_Fini', 'void', 'void', 'A32_VOID', 0, None),
    ('h_album_Show', 'Result', 'void', 'A32_U32', 0, None),
    ('h_album_SaveCur', 'Result', 'int report', 'A32_U32_U32', 0, None),
    # SaveScreenshot takes a size_t, so its ARM32 name has j where the native one has m.
    ('h_album_Save', 'Result', 'const void *p, size_t n, int size, int orient, int report',
     'A32_ALBUM_SAVE5', 0,
     '_ZN2nn5album14SaveScreenshotEPKvjNS0_9ImageSizeENS0_16ImageOrientationENS0_17AlbumReportOptionE'),
    ('h_album_Save7', 'Result', 'const void *p, size_t n, int size, int report',
     'A32_ALBUM_SAVE4', 0, '_ZN2nn5album14SaveScreenshotEPKvjNS0_9ImageSizeENS0_17AlbumReportOptionE'),
)


def emit_reviewed(host, filename, entries, label, result, seen):
    text = (host / filename).read_text()
    found = {fn: (name, ret.strip(), ' '.join(params.split()))
             for name, ret, fn, params in FORCE.findall(text)}
    for fn, ret, params, abi, aux, guest_override in entries:
        if fn not in found:
            raise ValueError(f'missing {label} host binding: {fn}')
        native, got_ret, got_params = found[fn]
        if got_ret != ret or got_params != ' '.join(params.split()):
            raise ValueError(f'{label} host signature changed: {fn}: {got_ret} ({got_params})')
        guest = guest_override or native
        if guest in seen:
            raise ValueError(f'duplicate ARM32 guest binding: {guest}')
        seen.add(guest)
        result.append(f'{{"{guest}", "{native}", {abi}, {aux}}},')
    return text, found


def generate(host):
    rows = {}
    for file, wanted in ALLOWED.items():
        for name, result, fn, params in FORCE.findall((host / file).read_text()):
            if fn not in wanted:
                continue
            if result != wanted[fn] or params.strip() != PARAMS.get(fn, 'void') or name in rows:
                raise ValueError(f'unsupported or duplicate ARM32 binding: {fn}')
            rows[name] = (fn, ABI[result, params.strip()])
    if sorted(fn for fn, _ in rows.values()) != sorted(fn for group in ALLOWED.values() for fn in group):
        raise ValueError('ARM32 host bindings changed, review the signatures')
    result = []
    seen = set()
    for file, native, guest, ret, fn, args, abi in GRAPHICS:
        matches = [row for row in FORCE.findall((host.parent / 'gfx' / file).read_text())
                   if row[0] == native]
        if matches != [(native, ret, fn, args)] or guest in rows or guest in seen:
            raise ValueError(f'graphics host signature changed: {native}')
        seen.add(guest)
        result.append(f'{{"{guest}", "{native}", {abi}, 0}},')
    for name, (_, abi) in sorted(rows.items()):
        if name in seen:
            raise ValueError(f'duplicate ARM32 guest binding: {name}')
        seen.add(name)
        result.append(f'{{"{name}", "{name}", {abi}, 0}},')
    for file, name, ret, fn, args, abi in DISPLAY:
        matches = [row for row in FORCE.findall((host.parent / file).read_text()) if row[0] == name]
        if matches != [(name, ret, fn, args)] or name in rows or name in seen:
            raise ValueError(f'display host signature changed: {name}')
        seen.add(name)
        result.append(f'{{"{name}", "{name}", {abi}, 0}},')
    hid_text, hid_found = emit_reviewed(host, 'hle_hid.c', HID, 'HID', result, seen)
    if 'TOUCH(1) TOUCH(2)' not in hid_text or 'TOUCH(16)' not in hid_text:
        raise ValueError('HID TouchScreenState macro changed')
    for n in range(1, 17):
        sz = 0x10 + 0x28 * n
        for guest, native, abi in (
            (f'_ZN2nn3hid19GetTouchScreenStateILj{n}EEEvPNS0_16TouchScreenStateIXT_EEE',
             f'_ZN2nn3hid19GetTouchScreenStateILm{n}EEEvPNS0_16TouchScreenStateIXT_EEE', 'A32_HID_BUF1'),
            (f'_ZN2nn3hid20GetTouchScreenStatesILj{n}EEEiPNS0_16TouchScreenStateIXT_EEEi',
             f'_ZN2nn3hid20GetTouchScreenStatesILm{n}EEEiPNS0_16TouchScreenStateIXT_EEEi', 'A32_HID_BUFN'),
            (f'_ZN2nn3hid6detail19GetTouchScreenStateILj{n}EEENS_6ResultEPNS0_16TouchScreenStateIXT_EEE',
             f'_ZN2nn3hid19GetTouchScreenStateILm{n}EEEvPNS0_16TouchScreenStateIXT_EEE', 'A32_HID_DETAIL_BUF1'),
            (f'_ZN2nn3hid6detail20GetTouchScreenStatesILj{n}EEENS_6ResultEPiPNS0_16TouchScreenStateIXT_EEEi',
             f'_ZN2nn3hid20GetTouchScreenStatesILm{n}EEEiPNS0_16TouchScreenStateIXT_EEEi', 'A32_HID_DETAIL_BUFN'),
        ):
            if guest in seen:
                raise ValueError(f'duplicate ARM32 guest binding: {guest}')
            seen.add(guest)
            result.append(f'{{"{guest}", "{native}", {abi}, {sz}}},')
    # SDK 8 inlines several nn::hid wrappers directly to nn::hid::detail::*.
    hid_detail = (
        ('_ZN2nn3hid6detail13GetMouseStateEPNS0_10MouseStateE', 'h_hid_MouseState', 'A32_HID_DETAIL_BUF1', 0x28),
        ('_ZN2nn3hid6detail14GetMouseStatesEPiPNS0_10MouseStateEi', 'h_hid_MouseStates', 'A32_HID_DETAIL_BUFN', 0x28),
        ('_ZN2nn3hid6detail16GetKeyboardStateEPNS0_13KeyboardStateE', 'h_hid_KbdState', 'A32_HID_DETAIL_BUF1', 0x30),
        ('_ZN2nn3hid6detail17GetKeyboardStatesEPiPNS0_13KeyboardStateEi', 'h_hid_KbdStates', 'A32_HID_DETAIL_BUFN', 0x30),
        ('_ZN2nn3hid6detail16GetDebugPadStateEPNS0_13DebugPadStateE', 'h_hid_DbgPadState', 'A32_HID_DETAIL_BUF1', 0x20),
        ('_ZN2nn3hid6detail17GetDebugPadStatesEPiPNS0_13DebugPadStateEi', 'h_hid_DbgPadStates', 'A32_HID_DETAIL_BUFN', 0x20),
        ('_ZN2nn3hid6detail16GetGestureStatesEPiPNS0_12GestureStateEi', 'h_hid_Gestures', 'A32_HID_DETAIL_BUFN', 0x60),
        ('_ZN2nn3hid6detail13GetNpadStatesEPiPNS0_16NpadFullKeyStateEiRKj', 'h_hid_StatesFullKey', 'A32_HID_DETAIL_STATES_ID', 0x28),
        ('_ZN2nn3hid6detail13GetNpadStatesEPiPNS0_17NpadHandheldStateEiRKj', 'h_hid_StatesHandheld', 'A32_HID_DETAIL_STATES_ID', 0x28),
        ('_ZN2nn3hid6detail13GetNpadStatesEPiPNS0_16NpadJoyDualStateEiRKj', 'h_hid_StatesJoyDual', 'A32_HID_DETAIL_STATES_ID', 0x28),
        ('_ZN2nn3hid6detail13GetNpadStatesEPiPNS0_16NpadJoyLeftStateEiRKj', 'h_hid_StatesJoyLeft', 'A32_HID_DETAIL_STATES_ID', 0x28),
        ('_ZN2nn3hid6detail13GetNpadStatesEPiPNS0_17NpadJoyRightStateEiRKj', 'h_hid_StatesJoyRight', 'A32_HID_DETAIL_STATES_ID', 0x28),
        ('_ZN2nn3hid6detail15GetNpadStyleSetEPNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEERKj', 'h_hid_GetStyle', 'A32_HID_DETAIL_OUT32_ID', 0),
        ('_ZN2nn3hid6detail20GetNpadJoyAssignmentEPNS0_21NpadJoyAssignmentModeERKj', 'h_hid_GetJoyAssign', 'A32_HID_DETAIL_OUT32_ID', 0),
        ('_ZN2nn3hid6detail24GetSupportedNpadStyleSetEPNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE', 'h_hid_GetStyles', 'A32_HID_DETAIL_OUT32', 0),
        ('_ZN2nn3hid6detail18GetNpadJoyHoldTypeEPNS0_15NpadJoyHoldTypeE', 'h_hid_GetHold', 'A32_HID_DETAIL_OUT32', 0),
        ('_ZN2nn3hid6detail24GetNpadCommunicationModeEPNS0_21NpadCommunicationModeE', 'h_hid_GetComm', 'A32_HID_DETAIL_OUT32', 0),
        ('_ZN2nn3hid6detail21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE', 'h_hid_SixState', 'A32_HID_DETAIL_STATE_ID', 0x60),
        ('_ZN2nn3hid6detail22GetSixAxisSensorStatesEPiPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE', 'h_hid_SixStates', 'A32_HID_DETAIL_STATES_ID', 0x60),
        ('_ZN2nn3hid6detail21IsSixAxisSensorAtRestEPbRKNS0_19SixAxisSensorHandleE', 'h_hid_SixRest', 'A32_HID_DETAIL_OUT8_ID', 0),
        ('_ZN2nn3hid6detail20IsVibrationPermittedEPb', 'h_hid_VibPermit', 'A32_HID_DETAIL_OUT8', 0),
        ('_ZN2nn3hid6detail26IsSevenSixAxisSensorAtRestEPb', 'h_hid_SevenRest', 'A32_HID_DETAIL_OUT8', 0),
        ('_ZN2nn3hid6detail24IsVibrationDeviceMountedEPbRKNS0_21VibrationDeviceHandleE', 'h_hid_VibMounted', 'A32_HID_DETAIL_OUT8_ID', 0),
        ('_ZN2nn3hid6detail19GetPlayerLedPatternEPhRKj', 'h_hid_Led', 'A32_HID_DETAIL_OUT8_ID_U8', 0),
        ('_ZN2nn3hid6detail22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE', 'h_hid_VibInfo', 'A32_HID_DETAIL_STATE_ID', 8),
        ('_ZN2nn3hid6detail23GetActualVibrationValueEPNS0_14VibrationValueERKNS0_21VibrationDeviceHandleE', 'h_hid_VibActual', 'A32_HID_DETAIL_STATE_ID', 16),
        ('_ZN2nn3hid6detail22GetNpadControllerColorEPNS0_19NpadControllerColorERKj', 'h_hid_Color', 'A32_HID_COLOR1', 0),
        ('_ZN2nn3hid6detail22GetNpadControllerColorEPNS0_19NpadControllerColorES3_RKj', 'h_hid_Color2', 'A32_HID_COLOR2', 0),
        ('_ZN2nn3hid6detail18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE', 'h_hid_SendVib', 'A32_HID_DETAIL_VIB_SEND', 0),
        ('_ZN2nn3hid6detail14InitializeNpadEv', 'h_hid_InitNpad', 'A32_HID_DETAIL_OK', 0),
        ('_ZN2nn3hid6detail12FinalizeNpadEv', 'h_hid_InitNpad', 'A32_HID_DETAIL_OK', 0),
        ('_ZN2nn3hid6detail15InitializeMouseEv', 'h_hid_InitMouse', 'A32_HID_DETAIL_OK', 0),
        ('_ZN2nn3hid6detail13FinalizeMouseEv', 'h_hid_InitMouse', 'A32_HID_DETAIL_OK', 0),
        ('_ZN2nn3hid6detail18InitializeKeyboardEv', 'h_hid_InitKbd', 'A32_HID_DETAIL_OK', 0),
        ('_ZN2nn3hid6detail16FinalizeKeyboardEv', 'h_hid_InitKbd', 'A32_HID_DETAIL_OK', 0),
        ('_ZN2nn3hid6detail18InitializeDebugPadEv', 'h_hid_DbgPadInit', 'A32_HID_DETAIL_OK', 0),
        ('_ZN2nn3hid6detail16FinalizeDebugPadEv', 'h_hid_DbgPadInit', 'A32_HID_DETAIL_OK', 0),
        ('_ZN2nn3hid6detail21InitializeTouchScreenEv', 'h_hid_InitTouch', 'A32_HID_DETAIL_OK', 0),
        ('_ZN2nn3hid6detail19FinalizeTouchScreenEv', 'h_hid_InitTouch', 'A32_HID_DETAIL_OK', 0),
        ('_ZN2nn3hid6detail17InitializeGestureEv', 'h_hid_InitGesture', 'A32_HID_DETAIL_OK', 0),
        ('_ZN2nn3hid6detail15FinalizeGestureEv', 'h_hid_InitGesture', 'A32_HID_DETAIL_OK', 0),
        ('_ZN2nn3hid6detail18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE', 'h_hid_SixStart', 'A32_HID_DETAIL_OK', 0),
        ('_ZN2nn3hid6detail17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE', 'h_hid_SixStop', 'A32_HID_DETAIL_OK', 0),
        ('_ZN2nn3hid6detail25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE', 'h_hid_InitVib', 'A32_HID_DETAIL_OK', 0),
    )
    for guest, fn, abi, aux in hid_detail:
        if guest in seen:
            raise ValueError(f'duplicate ARM32 guest binding: {guest}')
        seen.add(guest)
        native = hid_found[fn][0]
        result.append(f'{{"{guest}", "{native}", {abi}, {aux}}},')
    for filename, entries, label in (
        ('hle_oe.c', OE, 'OE'),
        ('hle_mii.c', MII, 'MII'),
        ('hle_sdk16.c', SDK16, 'SDK16'),
        ('hle_time.c', TIME, 'TIME'),
        ('hle_account.c', ACCOUNT, 'ACCOUNT'),
        ('hle_fs.c', FS_SAVE, 'FS_SAVE'),
        ('hle_misc.c', MISC, 'MISC'),
        ('hle_net.c', NET, 'NET'),
        ('hle_offline.c', OFFLINE, 'OFFLINE'),
    ):
        emit_reviewed(host, filename, entries, label, result, seen)
    return '\n'.join(result) + '\n'


def graphics_names(host):
    names = (host.parent / 'gfx/nvn/names.txt').read_text().splitlines()
    if not names or len(set(names)) != len(names) or any(
            not re.fullmatch(r'nvn[A-Za-z0-9_]{1,92}', name) for name in names):
        raise ValueError('invalid NVN name table')
    return ''.join(f'A32_NVN({name})\n' for name in names)


if __name__ == '__main__':
    host = Path(__file__).resolve().parents[1]
    output = Path(sys.argv[1])
    output.write_text(generate(host))
    output.with_name('a32_nvn.inc').write_text(graphics_names(host))
