/*
 * Far Cry 3 (PS3 HEN) - Crash-Proof OPD-Hook USB KBM SPRX
 * Controls:
 *   W/A/S/D          : Move (Left Stick)
 *   Mouse Move       : Look / Aim (Right Stick)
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
 *   T / X / Z / B    : D-Pad Up / Right / Left / Down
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

typedef int (*pad_get_data_t)(uint32_t port_no, RawPadData *data);

static float    g_rx = 0.0f, g_ry = 0.0f;
static int      g_hook_installed = 0;
static uint32_t g_real_opd_addr  = 0;
static uint32_t g_orig_opd[2]    = {0, 0};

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

    uint8_t k[256];
    memset(k, 0, sizeof(k));
    uint32_t mkey = 0;
    KbInfo kb_info;
    if (ioKbGetInfo(&kb_info) == 0 && kb_info.status[0] == 1) {
        KbData kb;
        if (ioKbRead(0, &kb) == 0 && kb.nb_keycode > 0) {
            memcpy(&mkey, &kb.mkey, sizeof(mkey));
            for (int i = 0; i < kb.nb_keycode && i < 64; i++) {
                uint16_t code = kb.keycode[i] & 0xFF;
                if (code > 0 && code < 256) k[code] = 1;
            }
        }
    }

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
        data->button[4] = 128;
        data->button[5] = 128;
        data->button[6] = 128;
        data->button[7] = 128;
        ret = 0;
    }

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

    int lx = 128, ly = 128;
    if (k[HID_A]) lx -= 127;
    if (k[HID_D]) lx += 127;
    if (k[HID_W]) ly -= 127;
    if (k[HID_S]) ly += 127;
    if (lx != 128 || ly != 128) {
        data->button[6] = clamp_u8(lx);
        data->button[7] = clamp_u8(ly);
    }

    g_rx = g_rx * STICK_DECAY + (float)mx * g_sens_x;
    g_ry = g_ry * STICK_DECAY + (float)my * g_sens_y;
    if (g_rx > 100.0f) g_rx = 100.0f; else if (g_rx < -100.0f) g_rx = -100.0f;
    if (g_ry > 100.0f) g_ry = 100.0f; else if (g_ry < -100.0f) g_ry = -100.0f;

    if (mx != 0 || my != 0 || g_rx > 0.4f || g_rx < -0.4f || g_ry > 0.4f || g_ry < -0.4f) {
        data->button[4] = clamp_u8(apply_deadzone(g_rx));
        data->button[5] = clamp_u8(apply_deadzone(g_ry));
    }

    uint16_t d1 = data->button[2];
    uint16_t d2 = data->button[3];

    if (mbtn & 0x01)                 d2 |= (1 << 3);
    if (mbtn & 0x02)                 d2 |= (1 << 2);
    if (k[HID_Q])                    d2 |= (1 << 0);
    if ((mbtn & 0x04) || k[HID_G])   d2 |= (1 << 1);

    if (k[HID_SPACE])                d2 |= (1 << 6);
    if (k[HID_C] || (mkey & 0x01))   d2 |= (1 << 5);
    if (k[HID_R] || k[HID_E])        d2 |= (1 << 7);
    if (k[HID_H] || k[HID_1])        d2 |= (1 << 4);

    if (mkey & 0x02)                 d1 |= (1 << 1);
    if (k[HID_F] || k[HID_V])        d1 |= (1 << 2);
    if (k[HID_T])                    d1 |= (1 << 4);
    if (k[HID_X])                    d1 |= (1 << 5);
    if (k[HID_Z] || k[HID_2])        d1 |= (1 << 7);
    if (k[HID_B] || k[HID_3])        d1 |= (1 << 6);
    if (k[HID_TAB] || k[HID_M])      d1 |= (1 << 0);
    if (k[HID_ESC] || k[HID_ENTER])  d1 |= (1 << 3);

    data->button[2] = d1;
    data->button[3] = d2;
    return ret;
}

/* Safely resolve real libio.sprx OPD pointer from our PRX import stub */
static uint32_t *find_real_opd(void *fn_ptr) {
    uint32_t *opd = (uint32_t *)fn_ptr;
    if (!opd || !opd[0]) return NULL;
    uint32_t *code = (uint32_t *)(uintptr_t)opd[0];
    uint32_t slot = 0;

    for (int i = 0; i < 8; i++) {
        uint32_t insn = code[i];
        if ((insn & 0xFFFF0000U) == 0x3D800000U) { /* lis r12, hi */
            uint32_t hi = insn & 0xFFFFU;
            uint32_t next = code[i + 1];
            if ((next & 0xFFFF0000U) == 0x818C0000U) { /* lwz r12, lo(r12) */
                slot = (hi << 16) + (int32_t)(int16_t)(next & 0xFFFFU);
                break;
            }
            if ((next & 0xFFFF0000U) == 0x618C0000U) { /* ori r12, r12, lo */
                slot = (hi << 16) | (next & 0xFFFFU);
                break;
            }
        }
        if ((insn & 0xFFFF0000U) == 0x81820000U) { /* lwz r12, off(r2) */
            slot = opd[1] + (int32_t)(int16_t)(insn & 0xFFFFU);
            break;
        }
    }

    if (slot < 0x10000U || slot > 0xD0000000U) return NULL;
    uint32_t real_opd_addr = *(uint32_t *)(uintptr_t)slot;
    if (real_opd_addr < 0x10000U || real_opd_addr > 0xD0000000U) return NULL;
    if (real_opd_addr == (uint32_t)(uintptr_t)opd) return NULL;
    return (uint32_t *)(uintptr_t)real_opd_addr;
}

static void install_pad_hook(void) {
    uint32_t *real_opd = find_real_opd((void *)&ioPadGetData);
    if (!real_opd || !real_opd[0] || !real_opd[1]) return;

    uint32_t *hook_opd = (uint32_t *)&hooked_padGetData;
    if (!hook_opd || !hook_opd[0] || !hook_opd[1]) return;

    g_real_opd_addr = (uint32_t)(uintptr_t)real_opd;
    g_orig_opd[0]   = real_opd[0];
    g_orig_opd[1]   = real_opd[1];

    uint32_t new_opd[2] = { hook_opd[0], hook_opd[1] };
    hen_write_mem(g_real_opd_addr, new_opd, sizeof(new_opd));
    g_hook_installed = 1;
}

static void init_thread(void *arg) {
    (void)arg;
    sysUsleep(3000000);
    ioKbInit(1);
    ioKbSetCodeType(0, KB_CODETYPE_RAW);
    ioMouseInit(1);
    install_pad_hook();
    sysThreadExit(0);
}

int module_start(size_t args, void *argp) {
    (void)args; (void)argp;
    sys_ppu_thread_t tid;
    sysThreadCreate(&tid, init_thread, NULL, 1001, 0x10000, 0, "fc3_kbm_init");
    return 0;
}

int module_stop(size_t args, void *argp) {
    (void)args; (void)argp;
    if (g_hook_installed && g_real_opd_addr) {
        hen_write_mem(g_real_opd_addr, g_orig_opd, sizeof(g_orig_opd));
        g_hook_installed = 0;
    }
    return 0;
}
