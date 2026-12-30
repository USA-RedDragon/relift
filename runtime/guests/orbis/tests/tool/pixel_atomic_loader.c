#include "vkg_types.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static PFN_vkGetInstanceProcAddr resolve;
static PFN_vkGetPhysicalDeviceFeatures features;
static PFN_vkGetPhysicalDeviceProperties properties;
static PFN_vkGetPhysicalDeviceFormatProperties format_properties;
static const char *mask;

__attribute__((constructor)) static void load_vulkan(void)
{
    void *loader = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!loader)
        return;
    resolve = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    features = (PFN_vkGetPhysicalDeviceFeatures)dlsym(loader, "vkGetPhysicalDeviceFeatures");
    properties = (PFN_vkGetPhysicalDeviceProperties)dlsym(loader, "vkGetPhysicalDeviceProperties");
    format_properties = (PFN_vkGetPhysicalDeviceFormatProperties)dlsym(loader, "vkGetPhysicalDeviceFormatProperties");
    mask = getenv("RELIFT_TEST_PIXEL_ATOMIC_MASK");
}

static void without_fragment(VkPhysicalDevice dev, VkPhysicalDeviceFeatures *out)
{
    features(dev, out);
    if (out->fragmentStoresAndAtomics) {
        out->fragmentStoresAndAtomics = VK_FALSE;
        fputs("pixel atomic injected fragment\n", stderr);
    }
}

static void without_atomic(VkPhysicalDevice dev, VkFormat fmt, VkFormatProperties *out)
{
    format_properties(dev, fmt, out);
    if (fmt == VK_FORMAT_R32_UINT && (out->optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT)) {
        out->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT;
        fputs("pixel atomic injected format\n", stderr);
    }
}

static void one_image(VkPhysicalDevice dev, VkPhysicalDeviceProperties *out)
{
    properties(dev, out);
    uint32_t *limit = !strcmp(mask, "stage") ? &out->limits.maxPerStageDescriptorStorageImages :
                                              &out->limits.maxDescriptorSetStorageImages;
    if (*limit > 1) {
        *limit = 1;
        fprintf(stderr, "pixel atomic injected %s\n", mask);
    }
}

PFN_vkVoidFunction vkGetInstanceProcAddr(VkInstance instance, const char *name)
{
    PFN_vkVoidFunction original = resolve ? resolve(instance, name) : NULL;
    if (!original || !mask)
        return original;
    if (features && !strcmp(mask, "fragment") && !strcmp(name, "vkGetPhysicalDeviceFeatures"))
        return (PFN_vkVoidFunction)without_fragment;
    if (format_properties && !strcmp(mask, "format") && !strcmp(name, "vkGetPhysicalDeviceFormatProperties"))
        return (PFN_vkVoidFunction)without_atomic;
    if (properties && (!strcmp(mask, "stage") || !strcmp(mask, "set")) && !strcmp(name, "vkGetPhysicalDeviceProperties"))
        return (PFN_vkVoidFunction)one_image;
    return original;
}
