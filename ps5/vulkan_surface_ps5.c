#include <stdbool.h>
// PS5 VK_KHR_display surface creation for MHGURecomp.
// Mode scoring adapted from Cloudiny/bayo3-ps5-recomp/ps5/vk_wsi_ps5.cpp (GPLv3) & totk-ps5-recomp (MIT).
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance instance, const char *pName);
extern float config_live_fps(void);
extern void config_set_live_fps(float fps);

static uint32_t g_disp_w = 1920, g_disp_h = 1080, g_disp_hz = 60;

uint32_t mhgu_ps5_display_hz(void) { return g_disp_hz; }

void mhgu_ps5_display_size(uint32_t *w, uint32_t *h) {
    if (w) *w = g_disp_w;
    if (h) *h = g_disp_h;
}

static uint32_t round_mhz_to_hz(uint32_t mhz) {
    return (mhz + 500u) / 1000u;
}

static void want_display_size(uint32_t *w, uint32_t *h, int *want_120) {
    *w = 1920; *h = 1080; *want_120 = 1;  /* auto: prefer 120 Hz when the display offers it */
    const char *env = getenv("MHGU_PS5_DISPLAY");
    if (env && *env) {
        unsigned pw = 0, ph = 0;
        if (sscanf(env, "%ux%u", &pw, &ph) == 2 && pw >= 1280 && ph >= 720) {
            *w = pw; *h = ph;
        } else if (strstr(env, "2160") || strstr(env, "4k") || strstr(env, "4K")) {
            *w = 3840; *h = 2160;
        } else if (strstr(env, "1440")) {
            *w = 2560; *h = 1440;
        }
    }
    const char *hz = getenv("MHGU_PS5_HZ");
    if (hz && *hz) *want_120 = atoi(hz) >= 100 ? 1 : 0;  /* MHGU_PS5_HZ=60 forces 60 Hz */
}

static int score_mode(uint32_t mh, uint32_t hz, uint32_t want_h, int want_120) {
    int score = 0;
    if (want_h == 2160u) {
        if (mh == 2160u) score += 100;
        else if (mh == 1440u) score += 80;
        else if (mh == 1080u) score += 60;
    } else if (want_h == 1440u) {
        if (mh == 1440u) score += 100;
        else if (mh == 2160u) score += 80;
        else if (mh == 1080u) score += 60;
    } else if (want_h == 1080u) {
        if (mh == 1080u) score += 100;
        else if (mh == 2160u) score += 80;
        else if (mh == 1440u) score += 60;
    } else {
        if (mh == want_h) score += 100;
        else if (mh == 1080u) score += 60;
        else if (mh == 2160u) score += 50;
    }
    if (want_120 && hz >= 119u) score += 50;
    else if (!want_120 && hz >= 59u && hz <= 61u) score += 50;
    else if (hz >= 59u) score += 20;
    return score;
}

bool mhgu_ps5_create_surface(VkInstance instance, VkSurfaceKHR *surface) {
    PFN_vkEnumeratePhysicalDevices enum_gpus =
        (PFN_vkEnumeratePhysicalDevices)vk_icdGetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceDisplayPropertiesKHR get_displays =
        (PFN_vkGetPhysicalDeviceDisplayPropertiesKHR)vk_icdGetInstanceProcAddr(instance, "vkGetPhysicalDeviceDisplayPropertiesKHR");
    PFN_vkGetDisplayModePropertiesKHR get_modes =
        (PFN_vkGetDisplayModePropertiesKHR)vk_icdGetInstanceProcAddr(instance, "vkGetDisplayModePropertiesKHR");
    PFN_vkGetPhysicalDeviceDisplayPlanePropertiesKHR get_planes =
        (PFN_vkGetPhysicalDeviceDisplayPlanePropertiesKHR)vk_icdGetInstanceProcAddr(instance, "vkGetPhysicalDeviceDisplayPlanePropertiesKHR");
    PFN_vkGetDisplayPlaneSupportedDisplaysKHR get_sup =
        (PFN_vkGetDisplayPlaneSupportedDisplaysKHR)vk_icdGetInstanceProcAddr(instance, "vkGetDisplayPlaneSupportedDisplaysKHR");
    PFN_vkGetDisplayPlaneCapabilitiesKHR get_caps =
        (PFN_vkGetDisplayPlaneCapabilitiesKHR)vk_icdGetInstanceProcAddr(instance, "vkGetDisplayPlaneCapabilitiesKHR");
    PFN_vkCreateDisplayPlaneSurfaceKHR create_surf =
        (PFN_vkCreateDisplayPlaneSurfaceKHR)vk_icdGetInstanceProcAddr(instance, "vkCreateDisplayPlaneSurfaceKHR");

    if (!enum_gpus || !get_displays || !get_modes || !get_planes || !get_sup || !get_caps || !create_surf) {
        fprintf(stderr, "[mhgu-ps5] missing VK_KHR_display entry points\n");
        return false;
    }

    uint32_t gpu_count = 1;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    if (enum_gpus(instance, &gpu_count, &gpu) < 0 || !gpu_count || !gpu) return false;

    VkDisplayPropertiesKHR displays[16];
    uint32_t disp_count = 16;
    if (get_displays(gpu, &disp_count, displays) != VK_SUCCESS || !disp_count) return false;

    uint32_t want_w = 1920, want_h = 1080;
    int want_120 = 0;
    want_display_size(&want_w, &want_h, &want_120);

    VkDisplayKHR display = VK_NULL_HANDLE;
    VkDisplayModeKHR mode = VK_NULL_HANDLE;
    VkExtent2D extent = {0, 0};
    uint32_t refresh = 0;
    int best_score = -1;

    for (uint32_t i = 0; i < disp_count; i++) {
        VkDisplayModePropertiesKHR modes[32];
        uint32_t mc = 32;
        if (get_modes(gpu, displays[i].display, &mc, modes) != VK_SUCCESS) continue;
        for (uint32_t j = 0; j < mc; j++) {
            VkDisplayModeParametersKHR p = modes[j].parameters;
            if (!p.visibleRegion.width || !p.visibleRegion.height) continue;
            uint32_t hz = round_mhz_to_hz(p.refreshRate);
            fprintf(stderr, "[mhgu-ps5] display mode: %ux%u @ %u mHz\n",
                    p.visibleRegion.width, p.visibleRegion.height, p.refreshRate);
            int sc = score_mode(p.visibleRegion.height, hz, want_h, want_120);
            if (p.visibleRegion.width == want_w && p.visibleRegion.height == want_h) sc += 5;
            if (sc > best_score) {
                best_score = sc;
                display = displays[i].display;
                mode = modes[j].displayMode;
                extent = p.visibleRegion;
                refresh = p.refreshRate;
            }
        }
    }
    if (!mode) return false;

    VkDisplayPlanePropertiesKHR planes[16];
    uint32_t pc = 16;
    if (get_planes(gpu, &pc, planes) != VK_SUCCESS) return false;
    for (uint32_t i = 0; i < pc; i++) {
        if (planes[i].currentDisplay && planes[i].currentDisplay != display) continue;
        VkDisplayKHR sup[16];
        uint32_t sc = 16;
        if (get_sup(gpu, i, &sc, sup) != VK_SUCCESS) continue;
        uint32_t k = 0;
        while (k < sc && sup[k] != display) k++;
        if (k == sc) continue;
        VkDisplayPlaneCapabilitiesKHR caps;
        if (get_caps(gpu, mode, i, &caps) != VK_SUCCESS) continue;
        if (!(caps.supportedAlpha & VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR)) continue;
        VkDisplaySurfaceCreateInfoKHR ci = {
            .sType = VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR,
            .displayMode = mode,
            .planeIndex = i,
            .planeStackIndex = planes[i].currentStackIndex,
            .transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
            .globalAlpha = 1.0f,
            .alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR,
            .imageExtent = extent
        };
        if (create_surf(instance, &ci, NULL, surface) == VK_SUCCESS) {
            g_disp_w = extent.width;
            g_disp_h = extent.height;
            g_disp_hz = round_mhz_to_hz(refresh);
            if (g_disp_hz >= 119u && config_live_fps() <= 60.5f) {
                config_set_live_fps(120.0f);
                fprintf(stderr, "[mhgu-ps5] %u Hz display: frame rate target 120\n", g_disp_hz);
            } else {
                fprintf(stderr, "[mhgu-ps5] %u Hz display: frame rate target %.0f\n", g_disp_hz, (double)config_live_fps());
            }
            fprintf(stderr, "[mhgu-ps5] VK_KHR_display %ux%u @ %u Hz (%u mHz, want %ux%u 120hz=%d)\n",
                    g_disp_w, g_disp_h, g_disp_hz, refresh, want_w, want_h, want_120);
            return true;
        }
    }
    return false;
}
