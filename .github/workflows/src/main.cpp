
/*
 * Far Cry 3 (PS3 HEN) - Crash-Free USB Keyboard & Mouse SPRX Plugin
 * Target SDK: PSL1GHT / nyirsh/vitals-ps3-sdk:latest (GitHub Actions)
 *
 * Crash-prevention fixes for Far Cry 3 (Dunia 2) on PS3 HEN:
 *  1. Proper PPC64 TOC (r2) entry trampoline so PRX globals never corrupt game r2.
 *  2. Full PowerPC dcbst + sync + icbi + isync cache flush on hook & trampoline.
 *  3. Safe ioKbGetInfo / ioMouseGetInfo checks before reading USB devices.
 *  4. 3-second startup delay + clean unhook in module_stop.
 *
 * Far Cry 3 Controls:
 *   W/A/S/D          : Move (Left Stick)
 *   Mouse Move       : Look / Aim (Right Stick, Dunia 2 deadzone-compensated)
 *   Left Click       : Shoot (R1)
 *   Right Click      : Aim Down Sights (L1)
 *   Q                : Weapon Wheel (L2)
 *   G / Middle Click : Grenade / Molotov (R2)
 *   Space            : Jump / Climb (Cross)
 *   C / Left Ctrl    : Crouch / Slide (Circle)
 *   R / E            : Reload / Interact / Loot (Square)
 *   H / 1            : Heal / Syringe (Triangle)
 *   Left Shift       : Sprint (L3)
 *   F / V            : Melee / Takedown (R3)
 *   T                : Camera / Tag (D-Pad Up)
 *   X                : Throw Rock (D-Pad Right)
 *   Z / 2            : D-Pad Left
 *   B / 3            : D-Pad Down
 *   Tab / M          : Map / Menu (Select)
 *   Esc / Enter      : Pause (Start)
 *   F1 / F2          : Mouse Sensitivity Down / Up
 *   F12              : Toggle KBM On/Off
 */

#include <ppu-lv2.h>
#include <ppu-types.h>
#include <sys/thread.h>
#include <sys/process.h>
#include <sys/systime.h>
#include <sysmodule/sysmodule.h>
#include <io/pad.h>
#include <io/kb.h>
#include <io/mouse.h>
#include <stdint.h>
#include <string.h>

/* --- Far Cry 3 (Dunia 2) Mouse Tuning --- */
static float g_sens_x = 3.0f;
static float g_sens_y = 2.6f;
static const int   FC3_DEADZONE = 26;
static const float STICK_DECAY  = 0.30f;

static int g_kbm_enabled = 1;
static int g_f1_prev = 0, g_f2_prev = 0, g_f12_prev = 0;

enum {
    HID_A = 0x04, HID_B = 0x05, HID_C = 0x06, HID_D = 0x07,
    HID_E = 0x08, HID_F = 0x09, HID_G = 0x0A, HID_H = 0x0B,
    HID_M = 0x10, HID_Q = 0x14, HID_R = 0x15, HID_S = 0x16,
    HID_T = 0x17, HID_V = 0x19, HID_W = 0x1A, HID_X = 0x1B,
    HID_Z = 0x1D, HID_1 = 0x1E, HID_2 = 0x1F, HID_3 = 0x20,
    HID_ENTER = 0x28, HID_ESC = 0x29, HID_TAB = 0x2B, HID_SPACE = 0x2C,
    HID_F1 = 0x3A, HID_F2 = 0x3B, HID_F12 = 0x45
};

typedef struct {
    int32_t  len;
    uint16_t button[128];
} RawPadData;

static float g_rx = 0.0f, g_ry = 0.0f;
static int   g_hook_installed = 0;
static uint32_t g_target_addr = 0;
static uint32_t g_saved_bytes[4];

/* Executable trampolines (aligned, icache-flushed) */
static uint32_t g_orig_stub[8]  __attribute__((aligned(32)));
static uint32_t g_enter_stub[8] __attribute__((aligned(32)));
typedef int (*pad_get_data_t)(uint32_t port_no, RawPadData *data);
static uint32_t g_orig_opd[2];

static void flush_icache(void *addr, size_t size) {
    uintptr_t p   = (uintptr_t)addr & ~(uintptr_t)31;
    uintptr_t end = (uintptr_t)addr + size;
    for (; p < end; p += 32) {
        __asm__ __volatile__("dcbst 0, %0" :: "r"(p) : "memory");
    }
    __asm__ __volatile__("sync" ::: "memory");
    p = (uintptr_t)addr & ~(uintptr_t)31;
    for (; p < end; p += 32) {
        __asm__ __volatile__("icbi 0, %0" :: "r"(p) : "memory");
    }
    __asm__ __volatile__("isync" ::: "memory");
}

/* HEN-safe memory write via PS3MAPI syscall 8 */
static int hen_write_mem(uint64_t addr, const void *data, size_t size) {
    lv2syscall6(8, 0x7777, 0x0032, (uint64_t)sysProcessGetPid(),
                addr, (uint64_t)(uintptr_t)data, (uint64_t)size);
    return_to_user_prog(int);
}

static inline uint8_t clamp_u8(int v) {
    return (v < 0) ? 0 : (v > 255 ? 255 : (uint8_t)v);
}

static int apply_deadzone(float delta) {
    if (delta > 0.4f)  return 128 + FC3_DEADZONE + (int)delta;
    if (delta < -0.4f) return 128 - FC3_DEADZONE + (int)delta;
    return 128;
}

static int hooked_padGetData(uint32_t port_no, RawPadData *data) {
    pad_get_data_t orig_fn = (pad_get_data_t)g_orig_opd;
    int ret = orig_fn(port_no, data);

    if (port_no != 0 || !data) return ret;

    /* 1. Safe USB Keyboard poll */
    bool k[256];
    memset(k, 0, sizeof(k));
    uint32_t mkey = 0;
    KbInfo kb_info;
    if (ioKbGetInfo(&kb_info) == 0 && kb_info.status[0] == 1) {
        KbData kb;
        if (ioKbRead(0, &kb) == 0 && kb.nb_keycode > 0) {
            mkey = kb.mkey._KbMkeyU.mkeys;
            for (int i = 0; i < kb.nb_keycode && i < 64; i++) {
                uint16_t code = kb.keycode[i] & 0xFF;
                if (code > 0 && code < 256) k[code] = true;
            }
        }
    }

    /* Live hotkeys: F1/F2 sensitivity, F12 toggle */
    int f1 = k[HID_F1], f2 = k[HID_F2], f12 = k[HID_F12];
    if (f1 && !g_f1_prev) {
        g_sens_x -= 0.3f; g_sens_y -= 0.25f;
        if (g_sens_x < 0.8f) g_sens_x = 0.8f;
        if (g_sens_y < 0.7f) g_sens_y = 0.7f;
    }
    if (f2 && !g_f2_prev) {
        g_sens_x += 0.3f; g_sens_y += 0.25f;
        if (g_sens_x > 10.0f) g_sens_x = 10.0f;
        if (g_sens_y > 9.0f)  g_sens_y = 9.0f;
    }
    if (f12 && !g_f12_prev) g_kbm_enabled = !g_kbm_enabled;
    g_f1_prev = f1; g_f2_prev = f2; g_f12_prev = f12;

    if (!g_kbm_enabled) return ret;

    if (ret != 0 || data->len < 8) {
        memset(data, 0, sizeof(RawPadData));
        data->len = 8;
        data->button[4] = 128; /* RX */
        data->button[5] = 128; /* RY */
        data->button[6] = 128; /* LX */
        data->button[7] = 128; /* LY */
        ret = 0;
    }

    /* 2. Safe USB Mouse poll */
    int mx = 0, my = 0;
    uint8_t mbtn = 0;
    mouseInfo m_info;
    if (ioMouseGetInfo(&m_info) == 0 && m_info.status[0] == 1) {
        mouseData mouse;
        if (ioMouseGetData(0, &mouse) == 0) {
            if (mouse.update == 1) {
                mx = (int)mouse.x_axis;
                my = (int)mouse.y_axis;
            }
            mbtn = mouse.buttons;
        }
    }

    /* 3. WASD -> Left Stick */
    int lx = 128, ly = 128;
    if (k[HID_A]) lx -= 127;
    if (k[HID_D]) lx += 127;
    if (k[HID_W]) ly -= 127;
    if (k[HID_S]) ly += 127;
    if (lx != 128 || ly != 128) {
        data->button[6] = clamp_u8(lx);
        data->button[7] = clamp_u8(ly);
    }

    /* 4. Mouse -> Right Stick */
    g_rx = g_rx * STICK_DECAY + (float)mx * g_sens_x;
    g_ry = g_ry * STICK_DECAY + (float)my * g_sens_y;
    if (g_rx > 100.0f) g_rx = 100.0f; else if (g_rx < -100.0f) g_rx = -100.0f;
    if (g_ry > 100.0f) g_ry = 100.0f; else if (g_ry < -100.0f) g_ry = -100.0f;

    if (mx != 0 || my != 0 || g_rx > 0.4f || g_rx < -0.4f || g_ry > 0.4f || g_ry < -0.4f) {
        data->button[4] = clamp_u8(apply_deadzone(g_rx));
        data->button[5] = clamp_u8(apply_deadzone(g_ry));
    }

    /* 5. Far Cry 3 Buttons (Digital1 = button[2], Digital2 = button[3]) */
    uint16_t d1 = data->button[2];
    uint16_t d2 = data->button[3];

    if (mbtn & 0x01)                 d2 |= (1 << 3); /* LMB -> R1 (Shoot) */
    if (mbtn & 0x02)                 d2 |= (1 << 2); /* RMB -> L1 (Aim) */
    if (k[HID_Q])                    d2 |= (1 << 0); /* Q -> L2 (Weapon Wheel) */
    if ((mbtn & 0x04) || k[HID_G])   d2 |= (1 << 1); /* MMB/G -> R2 (Grenade) */

    if (k[HID_SPACE])                d2 |= (1 << 6); /* Space -> Cross (Jump) */
    if (k[HID_C] || (mkey & 0x01))   d2 |= (1 << 5); /* C/LCtrl -> Circle (Crouch) */
    if (k[HID_R] || k[HID_E])        d2 |= (1 << 7); /* R/E -> Square (Reload/Use) */
    if (k[HID_H] || k[HID_1])        d2 |= (1 << 4); /* H/1 -> Triangle (Heal) */

    if (mkey & 0x02)                 d1 |= (1 << 1); /* LShift -> L3 (Sprint) */
    if (k[HID_F] || k[HID_V])        d1 |= (1 << 2); /* F/V -> R3 (Melee/Takedown) */
    if (k[HID_T])                    d1 |= (1 << 4); /* T -> D-Up (Camera) */
    if (k[HID_X])                    d1 |= (1 << 5); /* X -> D-Right (Rock) */
    if (k[HID_Z] || k[HID_2])        d1 |= (1 << 7); /* Z/2 -> D-Left */
    if (k[HID_B] || k[HID_3])        d1 |= (1 << 6); /* B/3 -> D-Down */
    if (k[HID_TAB] || k[HID_M])      d1 |= (1 << 0); /* Tab/M -> Select (Map) */
    if (k[HID_ESC] || k[HID_ENTER])  d1 |= (1 << 3); /* Esc/Enter -> Start (Pause) */

    data->button[2] = d1;
    data->button[3] = d2;
    return ret;
}

static void install_pad_hook(void) {
    uint32_t *target_opd = (uint32_t *)&ioPadGetData;
    uint32_t *hook_opd   = (uint32_t *)&hooked_padGetData;
    uint32_t target_addr = target_opd[0];
    uint32_t hook_addr   = hook_opd[0];
    uint32_t hook_toc    = hook_opd[1];

    if (!target_addr || !hook_addr) return;
    g_target_addr = target_addr;
    memcpy(g_saved_bytes, (void *)(uintptr_t)target_addr, 16);

    /* Original trampoline: run first 4 insns, then jump to target_addr + 16 */
    memcpy(g_orig_stub, g_saved_bytes, 16);
    uint32_t ret_addr = target_addr + 16;
    g_orig_stub[4] = 0x3D600000 | ((ret_addr >> 16) & 0xFFFF); /* lis r11, ret@hi */
    g_orig_stub[5] = 0x616B0000 | (ret_addr & 0xFFFF);         /* ori r11, r11, ret@lo */
    g_orig_stub[6] = 0x7D6903A6;                               /* mtctr r11 */
    g_orig_stub[7] = 0x4E800420;                               /* bctr */
    flush_icache(g_orig_stub, sizeof(g_orig_stub));

    g_orig_opd[0] = (uint32_t)(uintptr_t)g_orig_stub;
    g_orig_opd[1] = target_opd[1];

    /* Entry trampoline: load OUR PRX TOC (r2) before jumping to hooked_padGetData */
    g_enter_stub[0] = 0x3C400000 | ((hook_toc >> 16) & 0xFFFF);  /* lis r2, toc@hi */
    g_enter_stub[1] = 0x60420000 | (hook_toc & 0xFFFF);          /* ori r2, r2, toc@lo */
    g_enter_stub[2] = 0x3D600000 | ((hook_addr >> 16) & 0xFFFF); /* lis r11, fn@hi */
    g_enter_stub[3] = 0x616B0000 | (hook_addr & 0xFFFF);         /* ori r11, r11, fn@lo */
    g_enter_stub[4] = 0x7D6903A6;                                /* mtctr r11 */
    g_enter_stub[5] = 0x4E800420;                                /* bctr */
    flush_icache(g_enter_stub, sizeof(g_enter_stub));

    uint32_t enter_addr = (uint32_t)(uintptr_t)g_enter_stub;
    uint32_t patch[4] = {
        0x3D600000 | ((enter_addr >> 16) & 0xFFFF),
        0x616B0000 | (enter_addr & 0xFFFF),
        0x7D6903A6,
        0x4E800420
    };
    hen_write_mem(target_addr, patch, sizeof(patch));
    flush_icache((void *)(uintptr_t)target_addr, 16);
    g_hook_installed = 1;
}

static void init_thread(void *arg) {
    (void)arg;
    sysUsleep(3000000); /* Wait 3s for Far Cry 3 startup */
    sysModuleLoad(SYSMODULE_IO);
    ioKbInit(1);
    ioKbSetCodeType(0, KB_CODETYPE_RAW);
    ioMouseInit(1);
    install_pad_hook();
    sysThreadExit(0);
}

extern "C" int module_start(size_t args, void *argp) {
    (void)args; (void)argp;
    sys_ppu_thread_t tid;
    sysThreadCreate(&tid, init_thread, NULL, 1001, 0x10000, 0, "fc3_kbm_init");
    return 0;
}

extern "C" int module_stop(size_t args, void *argp) {
    (void)args; (void)argp;
    if (g_hook_installed && g_target_addr) {
        hen_write_mem(g_target_addr, g_saved_bytes, sizeof(g_saved_bytes));
        flush_icache((void *)(uintptr_t)g_target_addr, 16);
        g_hook_installed = 0;
    }
    return 0;
}
