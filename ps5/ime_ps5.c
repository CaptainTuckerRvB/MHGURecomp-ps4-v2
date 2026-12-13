// Native PlayStation 5 System Keyboard (libSceImeDialog.sprx) wrapper for MHGURecomp.
// Loads libSceImeDialog.sprx from the PS5 sandbox's /<random_word>/common/lib/ path
// (matching PS5_Shipwright/ps5/src/platform.c) and calls sceImeDialog* as direct
// stub-linked imports (since sceKernelDlsym returns ESRCH inside PS5 title sandboxes).
// Falls back cleanly to the ImGui DualSense OSK if unavailable.
#include "ime_ps5.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../MHGURecomp/runtime/textinput.h"

#define IME_STATUS_NONE     0u
#define IME_STATUS_RUNNING  1u
#define IME_STATUS_FINISHED 2u
#define IME_END_OK          0u

typedef struct {
    int32_t user_id;
    uint32_t type;
    uint64_t supported_languages;
    uint32_t enter_label;
    uint32_t input_method;
    void *filter;
    uint32_t option;
    uint32_t max_text_length;
    uint16_t *input_text_buffer;
    float posx;
    float posy;
    uint32_t horizontal_alignment;
    uint32_t vertical_alignment;
    const uint16_t *placeholder;
    const uint16_t *title;
    int8_t reserved[16];
} Ps5ImeDialogParam;

typedef struct {
    uint32_t endstatus;
    int8_t reserved[12];
} Ps5ImeDialogResult;

extern const char *sceKernelGetFsSandboxRandomWord(void);
extern int sceKernelLoadStartModule(const char *path, size_t args, const void *argp,
                                    uint32_t flags, void *opts, int *res);
extern int sceUserServiceGetForegroundUser(int32_t *user_id);
extern int sceUserServiceGetInitialUser(int32_t *user_id);
extern int sceImeDialogInit(const Ps5ImeDialogParam *param, void *ext);
extern uint32_t sceImeDialogGetStatus(void);
extern int sceImeDialogGetResult(Ps5ImeDialogResult *result);
extern int sceImeDialogTerm(void);
extern int sceImeDialogAbort(void);

static bool g_ime_loaded = false;
static bool g_ime_unavailable = false;
static bool g_ime_open = false;
static bool g_ime_aborted = false;
static bool g_ime_tried = false;

static uint16_t g_ime_buf[512];
static const uint16_t g_ime_title[] = {
    'E', 'n', 't', 'e', 'r', ' ', 'T', 'e', 'x', 't', 0
};

static void utf8_to_utf16(const char *src, uint16_t *dst, size_t max_units) {
    if (!dst || max_units == 0) return;
    size_t out = 0;
    const unsigned char *p = (const unsigned char *)(src ? src : "");
    while (*p && out + 1 < max_units) {
        uint32_t cp = 0;
        if (*p < 0x80u) {
            cp = *p++;
        } else if ((*p & 0xE0u) == 0xC0u && (p[1] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(*p & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
            p += 2;
        } else if ((*p & 0xF0u) == 0xE0u && (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(*p & 0x0Fu) << 12) | ((uint32_t)(p[1] & 0x3Fu) << 6) | (uint32_t)(p[2] & 0x3Fu);
            p += 3;
        } else if ((*p & 0xF8u) == 0xF0u && (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u &&
                   (p[3] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(*p & 0x07u) << 18) | ((uint32_t)(p[1] & 0x3Fu) << 12) |
                 ((uint32_t)(p[2] & 0x3Fu) << 6) | (uint32_t)(p[3] & 0x3Fu);
            p += 4;
        } else {
            p++;
            continue;
        }
        if (cp <= 0xFFFFu) {
            if (cp >= 0xD800u && cp <= 0xDFFFu) continue;
            dst[out++] = (uint16_t)cp;
        } else if (cp <= 0x10FFFFu) {
            if (out + 2 >= max_units) break;
            cp -= 0x10000u;
            dst[out++] = (uint16_t)(0xD800u + (cp >> 10));
            dst[out++] = (uint16_t)(0xDC00u + (cp & 0x3FFu));
        }
    }
    dst[out] = 0;
}

static void utf16_to_utf8(const uint16_t *src, char *dst, size_t max_bytes) {
    if (!dst || max_bytes == 0) return;
    size_t out = 0;
    size_t i = 0;
    while (src && src[i] != 0 && out + 1 < max_bytes) {
        uint32_t cp = src[i++];
        if (cp >= 0xD800u && cp <= 0xDBFFu) {
            uint32_t lo = src[i];
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                i++;
                cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
            } else {
                continue;
            }
        } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
            continue;
        }
        if (cp < 0x80u) {
            dst[out++] = (char)cp;
        } else if (cp < 0x800u) {
            if (out + 2 >= max_bytes) break;
            dst[out++] = (char)(0xC0u | (cp >> 6));
            dst[out++] = (char)(0x80u | (cp & 0x3Fu));
        } else if (cp < 0x10000u) {
            if (out + 3 >= max_bytes) break;
            dst[out++] = (char)(0xE0u | (cp >> 12));
            dst[out++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[out++] = (char)(0x80u | (cp & 0x3Fu));
        } else {
            if (out + 4 >= max_bytes) break;
            dst[out++] = (char)(0xF0u | (cp >> 18));
            dst[out++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
            dst[out++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[out++] = (char)(0x80u | (cp & 0x3Fu));
        }
    }
    dst[out] = '\0';
}

static int load_system_library(const char *name) {
    const char *word = sceKernelGetFsSandboxRandomWord();
    char path[128];
    snprintf(path, sizeof path, "/%s/common/lib/%s", word ? word : "system", name);
    int rc = sceKernelLoadStartModule(path, 0, NULL, 0, NULL, NULL);
    fprintf(stderr, "[ps5-ime] load %s -> 0x%08x\n", path, (unsigned)rc);
    return rc;
}

static bool ime_ensure_loaded(void) {
    if (g_ime_loaded) return true;
    if (g_ime_unavailable) return false;

    if (load_system_library("libSceImeDialog.sprx") < 0) {
        g_ime_unavailable = true;
        return false;
    }

    g_ime_loaded = true;
    return true;
}

bool ps5_ime_active(void) {
    return g_ime_open;
}

void ps5_ime_update(bool active, const char *initial, int max_chars) {
    if (active && !g_ime_open && !g_ime_unavailable && !g_ime_tried) {
        g_ime_tried = true;
        if (!ime_ensure_loaded()) return;

        int32_t user_id = 0x10000000;
        if (sceUserServiceGetForegroundUser(&user_id) < 0) {
            if (sceUserServiceGetInitialUser(&user_id) < 0) {
                user_id = 0x10000000;
            }
        }

        memset(g_ime_buf, 0, sizeof g_ime_buf);
        utf8_to_utf16(initial, g_ime_buf, sizeof(g_ime_buf) / sizeof(g_ime_buf[0]));

        uint32_t max_len = (max_chars > 0 && max_chars <= 500) ? (uint32_t)max_chars : 64u;

        Ps5ImeDialogParam param;
        memset(&param, 0, sizeof param);
        param.user_id = user_id;
        param.type = 0;                  // DEFAULT
        param.supported_languages = 0;   // all system languages
        param.enter_label = 0;           // DEFAULT
        param.input_method = 0;          // DEFAULT
        param.option = 0;
        param.max_text_length = max_len;
        param.input_text_buffer = g_ime_buf;
        param.horizontal_alignment = 1;  // center
        param.vertical_alignment = 2;    // bottom
        param.title = g_ime_title;

        int rc = sceImeDialogInit(&param, NULL);
        if (rc == 0) {
            g_ime_open = true;
            g_ime_aborted = false;
            fprintf(stderr, "[ps5-ime] native PS5 keyboard opened (max=%u, user=0x%x)\n",
                    (unsigned)max_len, (unsigned)user_id);
        } else {
            fprintf(stderr, "[ps5-ime] sceImeDialogInit failed: 0x%08x (falling back to ImGui OSK)\n", (unsigned)rc);
        }
    }

    if (g_ime_open) {
        if (!active && !g_ime_aborted) {
            sceImeDialogAbort();
            g_ime_aborted = true;
        }
        uint32_t st = sceImeDialogGetStatus();
        if (st == IME_STATUS_FINISHED || st == IME_STATUS_NONE) {
            Ps5ImeDialogResult res;
            memset(&res, 0, sizeof res);
            if (st == IME_STATUS_FINISHED) {
                sceImeDialogGetResult(&res);
            }
            sceImeDialogTerm();
            g_ime_open = false;
            g_ime_aborted = false;
            if (active) {
                if (st == IME_STATUS_FINISHED && res.endstatus == IME_END_OK) {
                    char utf8[2048];
                    utf16_to_utf8(g_ime_buf, utf8, sizeof utf8);
                    fprintf(stderr, "[ps5-ime] keyboard confirmed (%zu bytes)\n", strlen(utf8));
                    textinput_set_and_enter(utf8);
                } else {
                    fprintf(stderr, "[ps5-ime] keyboard cancelled (status=%u end=%u)\n",
                            (unsigned)st, (unsigned)res.endstatus);
                    textinput_key(TI_CANCEL);
                }
            }
        }
    }

    if (!active && !g_ime_open) {
        g_ime_tried = false;
    }
}
