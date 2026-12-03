/* keymap.h - US keyboard: evdev key codes, set-1 scancodes and Windows
 * virtual keys. Shared by the Wayland driver (real keys), the host's debug
 * key injection and user32's MapVirtualKey.
 *
 * Scancodes are set 1; 0x100 marks an extended key (E0 prefix), which a
 * WM_KEYDOWN lParam carries in bit 24.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_KEYMAP_H
#define WB_KEYMAP_H

#include <stdint.h>

/* evdev code -> virtual key (0: none) */
static const uint8_t wb_evdev_vk[128] = {
    [1] = 0x1B, [2] = '1', [3] = '2', [4] = '3', [5] = '4', [6] = '5', [7] = '6', [8] = '7', [9] = '8', [10] = '9',
    [11] = '0', [12] = 0xBD, [13] = 0xBB, [14] = 0x08, [15] = 0x09,
    [16] = 'Q', [17] = 'W', [18] = 'E', [19] = 'R', [20] = 'T', [21] = 'Y', [22] = 'U', [23] = 'I', [24] = 'O', [25] = 'P',
    [26] = 0xDB, [27] = 0xDD, [28] = 0x0D, [29] = 0x11,
    [30] = 'A', [31] = 'S', [32] = 'D', [33] = 'F', [34] = 'G', [35] = 'H', [36] = 'J', [37] = 'K', [38] = 'L',
    [39] = 0xBA, [40] = 0xDE, [41] = 0xC0, [42] = 0x10, [43] = 0xDC,
    [44] = 'Z', [45] = 'X', [46] = 'C', [47] = 'V', [48] = 'B', [49] = 'N', [50] = 'M',
    [51] = 0xBC, [52] = 0xBE, [53] = 0xBF, [54] = 0x10, [55] = 0x6A, [56] = 0x12, [57] = 0x20, [58] = 0x14,
    [59] = 0x70, [60] = 0x71, [61] = 0x72, [62] = 0x73, [63] = 0x74, [64] = 0x75, [65] = 0x76, [66] = 0x77,
    [67] = 0x78, [68] = 0x79, [69] = 0x90, [70] = 0x91,
    [71] = 0x67, [72] = 0x68, [73] = 0x69, [74] = 0x6D, [75] = 0x64, [76] = 0x65, [77] = 0x66, [78] = 0x6B,
    [79] = 0x61, [80] = 0x62, [81] = 0x63, [82] = 0x60, [83] = 0x6E, [86] = 0xE2, [87] = 0x7A, [88] = 0x7B,
    [96] = 0x0D, [97] = 0x11, [98] = 0x6F, [99] = 0x2C, [100] = 0x12, [102] = 0x24, [103] = 0x26, [104] = 0x21,
    [105] = 0x25, [106] = 0x27, [107] = 0x23, [108] = 0x28, [109] = 0x22, [110] = 0x2D, [111] = 0x2E,
    [119] = 0x13, [125] = 0x5B, [126] = 0x5C, [127] = 0x5D,
};

/* evdev code -> set-1 scancode; evdev codes 1..88 are the set-1 codes */
static inline uint32_t wb_evdev_scan(uint32_t k)
{
    switch (k) {
    case 96:  return 0x11C; case 97:  return 0x11D; case 98:  return 0x135; case 99:  return 0x137;
    case 100: return 0x138; case 102: return 0x147; case 103: return 0x148; case 104: return 0x149;
    case 105: return 0x14B; case 106: return 0x14D; case 107: return 0x14F; case 108: return 0x150;
    case 109: return 0x151; case 110: return 0x152; case 111: return 0x153; case 119: return 0x45;
    case 125: return 0x15B; case 126: return 0x15C; case 127: return 0x15D;
    default:  return k < 89 ? k : 0;
    }
}

/* virtual key -> scancode (the left/main key when two share it); 0: none */
static inline uint32_t wb_vk_to_scan(uint32_t vk)
{
    switch (vk) {
    case 0xA0: return 0x2A;  case 0xA1: return 0x36;     /* VK_LSHIFT, VK_RSHIFT */
    case 0xA2: return 0x1D;  case 0xA3: return 0x11D;    /* VK_LCONTROL, VK_RCONTROL */
    case 0xA4: return 0x38;  case 0xA5: return 0x138;    /* VK_LMENU, VK_RMENU */
    }
    for (uint32_t k = 1; k < 128; k++) if (wb_evdev_vk[k] == vk) return wb_evdev_scan(k);
    return 0;
}

/* scancode (0x100: extended) -> virtual key; 0: none */
static inline uint32_t wb_scan_to_vk(uint32_t scan)
{
    for (uint32_t k = 1; k < 128; k++) if (wb_evdev_vk[k] && wb_evdev_scan(k) == scan) return wb_evdev_vk[k];
    return 0;
}

#endif
