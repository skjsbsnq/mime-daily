/*
 * replays per-process OpenGL command rings through Vulkan. the guest owns API state and render passes;
 * VK_EXT_external_memory_host imports guest memory directly. images stay in VK_IMAGE_LAYOUT_GENERAL except back
 * buffers held by the presenter. depth, stencil, culling and topology are dynamic, and uniform-ring data uses
 * dynamic offsets. rows retain OpenGL's bottom-first order, with VK_EXT_depth_clip_control preserving its depth
 * range. worker threads compile SPIR-V through host/gpu/shader.c; pipelines wait for programs and vkwsi.c presents
 * back buffers.
 */
#include "../gpu/gpu.h"
#include "../gpu/shader.h"
#include "../gpu/glsl_cache.h"
#include "pipeline_cache.h"
#include "../vulkan/mvk_host.h"
#include "../vulkan/queue_sync.h"
#include "spirv_patch.h"
#include "dmabuf.h"

#include <glslang/Include/glslang_c_interface.h>
#include <glslang/Public/resource_limits_c.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* the Metal values the guest sends. */
enum {
    PIXEL_BGRA8 = 80,
    PIXEL_D32 = 252,
    PIXEL_S8 = 253,
    PIXEL_D32S8 = 260,
    TEXTURE_1D = 0,
    TEXTURE_1D_ARRAY = 1,
    TEXTURE_2D = 2,
    TEXTURE_2D_ARRAY = 3,
    TEXTURE_2D_MS = 4,
    TEXTURE_CUBE = 5,
    TEXTURE_CUBE_ARRAY = 6,
    TEXTURE_3D = 7,
    LOAD_DONT_CARE = 0,
    LOAD_LOAD = 1,
    LOAD_CLEAR = 2,
};

#define MAX_CHANNELS 256
#define ATTACHMENTS (MIME_GPU_MAX_COLORS + 2)
#define RING_BYTES (8u << 20)
#define UNIFORM_TABLE_BYTES (16u << 10)
#define MIN_UNIFORM_DRAWS 4u
#define MAX_BATCHES 8
#define BLOCK_BYTES (64ull << 20)
#define LARGE_BYTES (64u << 20)

/* Private OpenGL channel features, mirrored in guest/opengl32/opengl32.h. */
#define MIME_GPU_FEATURE_DEPTH24 (1ull << 47)
#define MIME_GPU_FEATURE_GL_WAVE4 (1ull << 50)
#define MIME_GPU_FEATURE_DS_RESOLVE (1ull << 51)
#define SETS_PER_POOL 256
#define MAX_COMPILERS 4

/* ---------------------------------------------------------------- device */

static MvkConnection g_vk;
static bool g_ok;
static uint32_t g_multi_draw, g_indirect;
static bool g_indirect_count;
static bool g_draw_uniforms;
static bool g_provoking_last;
static PFN_vkGetCalibratedTimestampsKHR g_read_clock;
static uint64_t g_clock_origin, g_clock_mask;
static uint32_t g_clock_bits;
static VkQueue g_queue;
static uint32_t g_family;
static VkPhysicalDeviceMemoryProperties g_memory;
static VkPhysicalDeviceProperties g_props;
static bool g_polygon_mode, g_depth_clamp, g_clip_control, g_null_descriptor, g_logic_op, g_storage;
static bool g_wide_lines, g_non_solid;
static bool g_geometry, g_tessellation, g_xfb, g_queries, g_generated_query, g_fp64, g_dual_blend, g_cube_array;
static bool g_native_doubles, g_pipeline_robustness, g_d24s8, g_d24;
static bool g_wave4_formats, g_ds_resolve;
static bool g_disable_ffp_variants;
static uint32_t g_viewports = 1;
static PFN_vkGetMemoryHostPointerPropertiesEXT g_host_pointer;
static VkPipelineCache g_cache;
static VkShaderModule g_clear_vs, g_clear_fs;

static int32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < g_memory.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (g_memory.memoryTypes[i].propertyFlags & want) == want)
            return (int32_t)i;
    return -1;
}

static bool has_extension(const VkExtensionProperties *list, uint32_t count, const char *name)
{
    for (uint32_t i = 0; i < count; i++)
        if (!strcmp(list[i].extensionName, name))
            return true;
    return false;
}

/* the clear shaders: a triangle over the target at a depth, writing one color to every output. */
static VkShaderModule internal_module(glslang_stage_t stage, const char *source)
{
    glslang_input_t in = {
        .language = GLSLANG_SOURCE_GLSL,
        .stage = stage,
        .client = GLSLANG_CLIENT_VULKAN,
        .client_version = GLSLANG_TARGET_VULKAN_1_0,
        .target_language = GLSLANG_TARGET_SPV,
        .target_language_version = GLSLANG_TARGET_SPV_1_0,
        .code = source,
        .default_version = 450,
        .default_profile = GLSLANG_NO_PROFILE,
        .messages = GLSLANG_MSG_SPV_RULES_BIT | GLSLANG_MSG_VULKAN_RULES_BIT,
        .resource = glslang_default_resource(),
    };
    glslang_shader_t *sh = glslang_shader_create(&in);
    glslang_program_t *prog = glslang_program_create();
    VkShaderModule module = VK_NULL_HANDLE;
    if (glslang_shader_preprocess(sh, &in) && glslang_shader_parse(sh, &in)) {
        glslang_program_add_shader(prog, sh);
        if (glslang_program_link(prog, GLSLANG_MSG_SPV_RULES_BIT | GLSLANG_MSG_VULKAN_RULES_BIT)) {
            glslang_program_SPIRV_generate(prog, stage);
            VkShaderModuleCreateInfo info = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0,
                                             glslang_program_SPIRV_get_size(prog) * 4,
                                             glslang_program_SPIRV_get_ptr(prog)};
            g_vk.fn.vkCreateShaderModule(g_vk.device, &info, nullptr, &module);
        }
    } else {
        mime_warn("gpu: internal shader: %s", glslang_shader_get_info_log(sh));
    }
    glslang_program_delete(prog);
    glslang_shader_delete(sh);
    return module;
}

static bool device_time(uint64_t *ticks)
{
  VkCalibratedTimestampInfoKHR info = {
    VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, nullptr,
    VK_TIME_DOMAIN_DEVICE_KHR
  };
  uint64_t error;
  return g_read_clock &&
    g_read_clock(g_vk.device, 1, &info, ticks, &error) == VK_SUCCESS;
}

static void init_clock(uint32_t bits, bool khr)
{
  if (!bits || !g_props.limits.timestampComputeAndGraphics)
    return;

  g_read_clock = khr ? g_vk.fn.vkGetCalibratedTimestampsKHR :
                       g_vk.fn.vkGetCalibratedTimestampsEXT;
  if (!device_time(&g_clock_origin))
    return;

  g_clock_mask = UINT64_MAX >> (64 - bits);
  double span = ((double)g_clock_mask + 1) * g_props.limits.timestampPeriod;
  uint32_t width = 0;
  while (width < 64 && span >= 2) {
    span /= 2;
    width++;
  }
  if (width >= 30)
    g_clock_bits = width;
}

static void init_device(void)
{
    const char *variants = getenv("MIME_GL_FFP_VARIANTS");
    g_disable_ffp_variants = variants && !strcmp(variants, "0");

    glslang_initialize_process();
    if (!mvk_internal_instance(&g_vk, VK_API_VERSION_1_3))
        goto instance_failed;
    uint32_t count = 8;
    VkPhysicalDevice devices[8];
    if (g_vk.fn.vkEnumeratePhysicalDevices(g_vk.instance, &count, devices) < 0 || !count)
        goto failed;
    /* the first discrete GPU, else the first one with Vulkan 1.3. */
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    for (int pass = 0; pass < 2 && !physical; pass++) {
        for (uint32_t i = 0; i < count; i++) {
            VkPhysicalDeviceProperties p;
            g_vk.fn.vkGetPhysicalDeviceProperties(devices[i], &p);
            if (p.apiVersion >= VK_API_VERSION_1_3 && (pass || p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)) {
                physical = devices[i];
                break;
            }
        }
    }
    if (!physical) {
        mime_warn("gpu: opengl needs a vulkan 1.3 gpu on the host");
        goto failed;
    }
    g_vk.fn.vkGetPhysicalDeviceProperties(physical, &g_props);
    VkPhysicalDeviceIDProperties ids = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    if (g_vk.fn.vkGetPhysicalDeviceProperties2) {
        VkPhysicalDeviceProperties2 query = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &ids};
        g_vk.fn.vkGetPhysicalDeviceProperties2(physical, &query);
    }
    g_vk.fn.vkGetPhysicalDeviceMemoryProperties(physical, &g_memory);

    VkQueueFamilyProperties families[32];
    uint32_t nf = 32;
    g_vk.fn.vkGetPhysicalDeviceQueueFamilyProperties(physical, &nf, families);
    g_family = UINT32_MAX;
    for (uint32_t i = 0; i < nf && g_family == UINT32_MAX; i++)
        if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
            g_family = i;
    if (g_family == UINT32_MAX)
        goto failed;

    uint32_t ne = 0;
    g_vk.fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &ne, nullptr);
    VkExtensionProperties *list = calloc(ne ? ne : 1, sizeof(*list));
    g_vk.fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &ne, list);
    if (!has_extension(list, ne, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME)) {
        mime_warn("gpu: opengl needs VK_EXT_external_memory_host on the host");
        free(list);
        goto failed;
    }
    const char *names[16 + MVK_DMA_EXTENSIONS];
    uint32_t n = 0;
    names[n++] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    if (has_extension(list, ne, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
        names[n++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    g_clip_control = has_extension(list, ne, VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME);
    if (g_clip_control)
        names[n++] = VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME;
    bool eds3 = has_extension(list, ne, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
    if (eds3)
        names[n++] = VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME;
    bool robustness = has_extension(list, ne, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
    if (robustness)
        names[n++] = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;
    bool pipe_robust_ext = has_extension(
      list, ne, VK_EXT_PIPELINE_ROBUSTNESS_EXTENSION_NAME
    );
    if (pipe_robust_ext)
      names[n++] = VK_EXT_PIPELINE_ROBUSTNESS_EXTENSION_NAME;
    bool xfb_ext = has_extension(list, ne, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME);
    if (xfb_ext)
        names[n++] = VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME;
    bool pgq_ext = xfb_ext && has_extension(list, ne, VK_EXT_PRIMITIVES_GENERATED_QUERY_EXTENSION_NAME);
    if (pgq_ext)
        names[n++] = VK_EXT_PRIMITIVES_GENERATED_QUERY_EXTENSION_NAME;
    bool multi = has_extension(list, ne, VK_EXT_MULTI_DRAW_EXTENSION_NAME);
    if (multi)
        names[n++] = VK_EXT_MULTI_DRAW_EXTENSION_NAME;
    bool provoking = has_extension(list, ne,
                                   VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME);
    if (provoking)
      names[n++] = VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME;
    bool maintenance5 = has_extension(list, ne,
                                      VK_KHR_MAINTENANCE_5_EXTENSION_NAME);
    if (maintenance5)
      names[n++] = VK_KHR_MAINTENANCE_5_EXTENSION_NAME;
    bool clock_khr = has_extension(list, ne,
                                   VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
    bool clock_ext = has_extension(list, ne,
                                   VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
    if (clock_khr)
      names[n++] = VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
    else if (clock_ext)
      names[n++] = VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
    uint32_t required = n;
    g_vk.dmabuf = mvk_dma_enable(list, ne, names, &n, VK_API_VERSION_1_3);
    free(list);
    if (!g_clip_control)
        mime_warn("gpu: no VK_EXT_depth_clip_control: depth keeps vulkan's range");

    /* queries capabilities used by OpenGL. */
    VkPhysicalDeviceRobustness2FeaturesEXT robust = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT dyn3 = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT, robustness ? &robust : nullptr};
    VkPhysicalDeviceDepthClipControlFeaturesEXT clip = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT,
                                                        eds3 ? (void *)&dyn3 : robustness ? (void *)&robust : nullptr};
    VkPhysicalDeviceVulkan13Features v13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            g_clip_control ? (void *)&clip : eds3 ? (void *)&dyn3
                                                             : robustness ? (void *)&robust : nullptr};
    VkPhysicalDeviceVulkan12Features v12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v13};
    VkPhysicalDeviceFeatures2 all = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &v12};
    VkPhysicalDeviceTransformFeedbackFeaturesEXT xfbf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT};
    VkPhysicalDevicePrimitivesGeneratedQueryFeaturesEXT pgqf = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVES_GENERATED_QUERY_FEATURES_EXT};
    if (xfb_ext) {
        xfbf.pNext = all.pNext;
        all.pNext = &xfbf;
    }
    if (pgq_ext) {
        pgqf.pNext = all.pNext;
        all.pNext = &pgqf;
    }
    VkPhysicalDeviceShaderDrawParametersFeatures params = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES,
      all.pNext
    };
    all.pNext = &params;
    VkPhysicalDeviceMultiDrawFeaturesEXT md = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT,
      .pNext = all.pNext
    };
    if (multi)
        all.pNext = &md;
    VkPhysicalDeviceProvokingVertexFeaturesEXT pv = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT,
      .pNext = all.pNext
    };
    if (provoking)
      all.pNext = &pv;
    VkPhysicalDeviceMaintenance5FeaturesKHR m5 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR,
      .pNext = all.pNext
    };
    if (maintenance5)
      all.pNext = &m5;
    VkPhysicalDevicePipelineRobustnessFeaturesEXT pipe_robust = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_FEATURES_EXT,
      .pNext = all.pNext
    };
    if (pipe_robust_ext)
      all.pNext = &pipe_robust;
    g_vk.fn.vkGetPhysicalDeviceFeatures2(physical, &all);
    if (!v13.dynamicRendering || !v13.synchronization2 || !v12.timelineSemaphore) {
        mime_warn("gpu: opengl needs dynamic rendering and timeline semaphores");
        goto failed;
    }
    g_pipeline_robustness = pipe_robust_ext && pipe_robust.pipelineRobustness;
    if (all.features.multiDrawIndirect &&
        all.features.drawIndirectFirstInstance &&
        robustness && robust.robustBufferAccess2 &&
        (g_pipeline_robustness || all.features.robustBufferAccess))
      g_indirect = g_props.limits.maxDrawIndirectCount;
    VkPhysicalDeviceFeatures want = {
        .multiDrawIndirect = g_indirect != 0,
        .drawIndirectFirstInstance = g_indirect != 0,
        .robustBufferAccess = g_indirect != 0 && !g_pipeline_robustness,
        .fillModeNonSolid = all.features.fillModeNonSolid,
        .depthClamp = all.features.depthClamp,
        .depthBiasClamp = all.features.depthBiasClamp,
        .samplerAnisotropy = all.features.samplerAnisotropy,
        .textureCompressionBC = all.features.textureCompressionBC,
        .independentBlend = all.features.independentBlend,
        .dualSrcBlend = all.features.dualSrcBlend,
        .imageCubeArray = all.features.imageCubeArray,
        .largePoints = all.features.largePoints,
        .wideLines = all.features.wideLines,
        .logicOp = all.features.logicOp,
        .shaderClipDistance = all.features.shaderClipDistance,
        .shaderCullDistance = all.features.shaderCullDistance,
        .sampleRateShading = all.features.sampleRateShading,
        .fragmentStoresAndAtomics = all.features.fragmentStoresAndAtomics,
        .vertexPipelineStoresAndAtomics = all.features.vertexPipelineStoresAndAtomics,
        .shaderImageGatherExtended = all.features.shaderImageGatherExtended,
        .shaderStorageImageExtendedFormats = all.features.shaderStorageImageExtendedFormats,
        .shaderStorageImageReadWithoutFormat = all.features.shaderStorageImageReadWithoutFormat,
        .shaderStorageImageWriteWithoutFormat = all.features.shaderStorageImageWriteWithoutFormat,
        .geometryShader = all.features.geometryShader,
        .tessellationShader = all.features.tessellationShader,
        .shaderTessellationAndGeometryPointSize = all.features.shaderTessellationAndGeometryPointSize,
        .shaderFloat64 = all.features.shaderFloat64,
        .shaderInt64 = all.features.shaderInt64,
        .multiViewport = all.features.multiViewport,
        .occlusionQueryPrecise = all.features.occlusionQueryPrecise,
    };
    g_logic_op = all.features.logicOp;
    g_wide_lines = all.features.wideLines;
    g_non_solid = all.features.fillModeNonSolid;
    g_geometry = all.features.geometryShader;
    g_fp64 = all.features.shaderFloat64;
    if (g_fp64) {
      VkFormatProperties scalar, pair;
      g_vk.fn.vkGetPhysicalDeviceFormatProperties(
        physical, VK_FORMAT_R64_SFLOAT, &scalar);
      g_vk.fn.vkGetPhysicalDeviceFormatProperties(
        physical, VK_FORMAT_R64G64_SFLOAT, &pair);
      g_native_doubles = (scalar.bufferFeatures & pair.bufferFeatures &
                          VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) != 0;
    }
    {
      VkFormatProperties d24, alone;
      g_vk.fn.vkGetPhysicalDeviceFormatProperties(
        physical, VK_FORMAT_D24_UNORM_S8_UINT, &d24
      );
      VkFormatFeatureFlags need =
        VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
        VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
        VK_FORMAT_FEATURE_BLIT_SRC_BIT |
        VK_FORMAT_FEATURE_BLIT_DST_BIT;
      g_d24s8 = (d24.optimalTilingFeatures & need) == need;
      g_vk.fn.vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_X8_D24_UNORM_PACK32, &alone);
      g_d24 = (alone.optimalTilingFeatures & need) == need;

      /* Activate the host and guest together, including on devices using
       * float depth. Only advertise a mutually copyable D24 format pair. */
      const char *wave4 = getenv("MIME_GL_WAVE4_FORMATS");
      g_wave4_formats = !wave4 || !strcmp(wave4, "1");
      VkPhysicalDeviceDepthStencilResolveProperties modes = {
          .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES
      };
      VkPhysicalDeviceProperties2 properties = {
          .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &modes
      };
      if (g_vk.fn.vkGetPhysicalDeviceProperties2)
        g_vk.fn.vkGetPhysicalDeviceProperties2(physical, &properties);
      g_ds_resolve = (modes.supportedDepthResolveModes & modes.supportedStencilResolveModes &
                      VK_RESOLVE_MODE_SAMPLE_ZERO_BIT) != 0;
    }
    g_dual_blend = all.features.dualSrcBlend;
    g_cube_array = all.features.imageCubeArray;
    g_tessellation = all.features.tessellationShader;
    g_viewports = all.features.multiViewport ? (g_props.limits.maxViewports < MIME_GPU_MAX_VIEWPORTS
                                                    ? g_props.limits.maxViewports
                                                    : MIME_GPU_MAX_VIEWPORTS)
                                             : 1;
    g_xfb = xfb_ext && xfbf.transformFeedback;
    g_queries = v12.hostQueryReset && all.features.occlusionQueryPrecise;
    g_storage = all.features.fragmentStoresAndAtomics && all.features.vertexPipelineStoresAndAtomics;
    g_polygon_mode = eds3 && dyn3.extendedDynamicState3PolygonMode;
    g_depth_clamp = eds3 && dyn3.extendedDynamicState3DepthClampEnable;
    g_null_descriptor = robustness && robust.nullDescriptor;
    VkPhysicalDeviceRobustness2FeaturesEXT robust_on = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT,
      .robustBufferAccess2 = g_indirect != 0 && !g_pipeline_robustness,
      .nullDescriptor = g_null_descriptor
    };
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT dyn3_on = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT, robustness ? &robust_on : nullptr};
    dyn3_on.extendedDynamicState3PolygonMode = g_polygon_mode;
    dyn3_on.extendedDynamicState3DepthClampEnable = g_depth_clamp;
    VkPhysicalDeviceDepthClipControlFeaturesEXT clip_on = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT,
        eds3 ? (void *)&dyn3_on : robustness ? (void *)&robust_on : nullptr, g_clip_control && clip.depthClipControl};
    g_clip_control = g_clip_control && clip.depthClipControl;
    VkPhysicalDeviceVulkan13Features v13_on = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &clip_on};
    v13_on.dynamicRendering = VK_TRUE;
    v13_on.synchronization2 = VK_TRUE;
    VkPhysicalDeviceVulkan12Features v12_on = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v13_on};
    v12_on.timelineSemaphore = VK_TRUE;
    g_indirect_count = g_indirect != 0 && v12.drawIndirectCount;
    v12_on.drawIndirectCount = g_indirect_count;
    v12_on.samplerMirrorClampToEdge = v12.samplerMirrorClampToEdge;
    v12_on.scalarBlockLayout = v12.scalarBlockLayout;
    v12_on.uniformBufferStandardLayout = v12.uniformBufferStandardLayout;
    v12_on.hostQueryReset = v12.hostQueryReset;
    v12_on.shaderOutputViewportIndex = v12.shaderOutputViewportIndex;
    v12_on.shaderOutputLayer = v12.shaderOutputLayer;
    g_generated_query = pgq_ext && pgqf.primitivesGeneratedQuery;
    VkPhysicalDevicePrimitivesGeneratedQueryFeaturesEXT pgq_on = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVES_GENERATED_QUERY_FEATURES_EXT, &v12_on, g_generated_query,
        g_generated_query && pgqf.primitivesGeneratedQueryWithRasterizerDiscard};
    VkPhysicalDeviceTransformFeedbackFeaturesEXT xfb_on = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT,
                                                           &pgq_on, g_xfb};
    VkPhysicalDeviceFeatures2 on = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, g_xfb ? (void *)&xfb_on : &v12_on, want};
    params.pNext = on.pNext;
    on.pNext = &params;
    VkPhysicalDevicePipelineRobustnessFeaturesEXT pipe_robust_on = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_FEATURES_EXT,
      .pNext = on.pNext,
      .pipelineRobustness = VK_TRUE
    };
    if (g_pipeline_robustness)
      on.pNext = &pipe_robust_on;
    /* Vertex shaders may leave point size at its default of one. */
    if (m5.maintenance5) {
      m5.pNext = on.pNext;
      on.pNext = &m5;
    }
    if (pv.provokingVertexLast && g_vk.fn.vkGetPhysicalDeviceProperties2) {
      VkPhysicalDeviceProvokingVertexPropertiesEXT props = {
        .sType =
          VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_PROPERTIES_EXT
      };
      VkPhysicalDeviceProperties2 query = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
        .pNext = &props
      };
      g_vk.fn.vkGetPhysicalDeviceProperties2(physical, &query);
      if (props.provokingVertexModePerPipeline) {
        g_provoking_last = true;
        pv.transformFeedbackPreservesProvokingVertex &= g_xfb;
        pv.pNext = on.pNext;
        on.pNext = &pv;
      }
    }
    if (md.multiDraw && g_vk.fn.vkGetPhysicalDeviceProperties2) {
      VkPhysicalDeviceMultiDrawPropertiesEXT props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_PROPERTIES_EXT
      };
      VkPhysicalDeviceProperties2 query = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
        .pNext = &props
      };
      g_vk.fn.vkGetPhysicalDeviceProperties2(physical, &query);
      g_multi_draw = props.maxMultiDrawCount;
      g_draw_uniforms = params.shaderDrawParameters;
      md.pNext = on.pNext;
      on.pNext = &md;
    }

    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, g_family, 1, &priority};
    VkDeviceCreateInfo info = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &on, 0, 1, &queue, 0, nullptr, n, names, nullptr};
    VkDevice device;
    VkResult r = g_vk.fn.vkCreateDevice(physical, &info, nullptr, &device);
    if (r != VK_SUCCESS && n > required) {
      g_vk.dmabuf = false;
      info.enabledExtensionCount = required;
      r = g_vk.fn.vkCreateDevice(physical, &info, nullptr, &device);
    }
    if (r != VK_SUCCESS) {
        mime_warn("gpu: cannot make the opengl device (%d)", (int)r);
        goto failed;
    }
    mvk_internal_device(&g_vk, physical, device, g_family);
    g_queue = g_vk.queues[0].queue;
    if (v12.hostQueryReset && (clock_khr || clock_ext))
      init_clock(families[g_family].timestampValidBits, clock_khr);
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)g_vk.gipa(g_vk.instance, "vkGetDeviceProcAddr");
    g_host_pointer = (PFN_vkGetMemoryHostPointerPropertiesEXT)gdpa(device, "vkGetMemoryHostPointerPropertiesEXT");
    g_cache = pipeline_cache_open(&g_vk, &g_props, &ids);
    if (g_cache && atexit(pipeline_cache_shutdown) != 0)
        pipeline_cache_shutdown();
    g_clear_vs = internal_module(GLSLANG_STAGE_VERTEX,
                                 "#version 450\n"
                                 "layout(push_constant) uniform P { vec4 color; float depth; } p;\n"
                                 "void main() {\n"
                                 "  vec2 v = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);\n"
                                 "  gl_Position = vec4(v * 2.0 - 1.0, p.depth, 1.0);\n"
                                 "}\n");
    g_clear_fs = internal_module(GLSLANG_STAGE_FRAGMENT,
                                 "#version 450\n"
                                 "layout(push_constant) uniform P { vec4 color; float depth; } p;\n"
                                 "layout(location = 0) out vec4 o0; layout(location = 1) out vec4 o1;\n"
                                 "layout(location = 2) out vec4 o2; layout(location = 3) out vec4 o3;\n"
                                 "layout(location = 4) out vec4 o4; layout(location = 5) out vec4 o5;\n"
                                 "layout(location = 6) out vec4 o6; layout(location = 7) out vec4 o7;\n"
                                 "void main() { o0 = o1 = o2 = o3 = o4 = o5 = o6 = o7 = p.color; }\n");
    g_ok = g_clear_vs && g_clear_fs;
    return;
failed:
    MvkQueueSyncDestroy(&g_vk);
instance_failed:
    return;
}

/* ---------------------------------------------------------------- formats */

static VkFormat pixel_format(uint32_t f)
{
    switch (f) {
    case 1: return VK_FORMAT_R8_UNORM; /* alpha 8, swizzled. */
    case 10: return VK_FORMAT_R8_UNORM;
    case 11: return VK_FORMAT_R8_SRGB;
    case 12: return VK_FORMAT_R8_SNORM;
    case 13: return VK_FORMAT_R8_UINT;
    case 14: return VK_FORMAT_R8_SINT;
    case 20: return VK_FORMAT_R16_UNORM;
    case 22: return VK_FORMAT_R16_SNORM;
    case 23: return VK_FORMAT_R16_UINT;
    case 24: return VK_FORMAT_R16_SINT;
    case 25: return VK_FORMAT_R16_SFLOAT;
    case 30: return VK_FORMAT_R8G8_UNORM;
    case 31: return VK_FORMAT_R8G8_SRGB;
    case 32: return VK_FORMAT_R8G8_SNORM;
    case 33: return VK_FORMAT_R8G8_UINT;
    case 34: return VK_FORMAT_R8G8_SINT;
    case 40: return VK_FORMAT_B5G6R5_UNORM_PACK16;
    case 41: return VK_FORMAT_A1R5G5B5_UNORM_PACK16;
    case 42: return VK_FORMAT_B4G4R4A4_UNORM_PACK16;
    case 53: return VK_FORMAT_R32_UINT;
    case 54: return VK_FORMAT_R32_SINT;
    case 55: return VK_FORMAT_R32_SFLOAT;
    case 60: return VK_FORMAT_R16G16_UNORM;
    case 62: return VK_FORMAT_R16G16_SNORM;
    case 63: return VK_FORMAT_R16G16_UINT;
    case 64: return VK_FORMAT_R16G16_SINT;
    case 65: return VK_FORMAT_R16G16_SFLOAT;
    case 70: return VK_FORMAT_R8G8B8A8_UNORM;
    case 71: return VK_FORMAT_R8G8B8A8_SRGB;
    case 72: return VK_FORMAT_R8G8B8A8_SNORM;
    case 73: return VK_FORMAT_R8G8B8A8_UINT;
    case 74: return VK_FORMAT_R8G8B8A8_SINT;
    case 80: return VK_FORMAT_B8G8R8A8_UNORM;
    case 81: return VK_FORMAT_B8G8R8A8_SRGB;
    case 90: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 91: return VK_FORMAT_A2B10G10R10_UINT_PACK32;
    case 92: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case 93: return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    case 103: return VK_FORMAT_R32G32_UINT;
    case 104: return VK_FORMAT_R32G32_SINT;
    case 105: return VK_FORMAT_R32G32_SFLOAT;
    case 110: return VK_FORMAT_R16G16B16A16_UNORM;
    case 112: return VK_FORMAT_R16G16B16A16_SNORM;
    case 113: return VK_FORMAT_R16G16B16A16_UINT;
    case 114: return VK_FORMAT_R16G16B16A16_SINT;
    case 115: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 123: return VK_FORMAT_R32G32B32A32_UINT;
    case 124: return VK_FORMAT_R32G32B32A32_SINT;
    case 125: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 130: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case 131: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case 132: return VK_FORMAT_BC2_UNORM_BLOCK;
    case 133: return VK_FORMAT_BC2_SRGB_BLOCK;
    case 134: return VK_FORMAT_BC3_UNORM_BLOCK;
    case 135: return VK_FORMAT_BC3_SRGB_BLOCK;
    case 140: return VK_FORMAT_BC4_UNORM_BLOCK;
    case 141: return VK_FORMAT_BC4_SNORM_BLOCK;
    case 142: return VK_FORMAT_BC5_UNORM_BLOCK;
    case 143: return VK_FORMAT_BC5_SNORM_BLOCK;
    case 150: return VK_FORMAT_BC6H_SFLOAT_BLOCK;
    case 151: return VK_FORMAT_BC6H_UFLOAT_BLOCK;
    case 152: return VK_FORMAT_BC7_UNORM_BLOCK;
    case 153: return VK_FORMAT_BC7_SRGB_BLOCK;
    case 250: return VK_FORMAT_D16_UNORM;
    case 251: return g_d24 ? VK_FORMAT_X8_D24_UNORM_PACK32 : VK_FORMAT_D32_SFLOAT;
    case 252: return VK_FORMAT_D32_SFLOAT;
    case 253: return VK_FORMAT_S8_UINT;
    case 255: return g_d24s8 ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
    case 260: return VK_FORMAT_D32_SFLOAT_S8_UINT;
    default: return VK_FORMAT_UNDEFINED;
    }
}

static VkFormat srgb_twin(VkFormat f)
{
  switch (f) {
  case VK_FORMAT_R8_UNORM:
    return VK_FORMAT_R8_SRGB;
  case VK_FORMAT_R8_SRGB:
    return VK_FORMAT_R8_UNORM;
  case VK_FORMAT_R8G8_UNORM:
    return VK_FORMAT_R8G8_SRGB;
  case VK_FORMAT_R8G8_SRGB:
    return VK_FORMAT_R8G8_UNORM;
  case VK_FORMAT_R8G8B8A8_UNORM:
    return VK_FORMAT_R8G8B8A8_SRGB;
  case VK_FORMAT_R8G8B8A8_SRGB:
    return VK_FORMAT_R8G8B8A8_UNORM;
  case VK_FORMAT_B8G8R8A8_UNORM:
    return VK_FORMAT_B8G8R8A8_SRGB;
  case VK_FORMAT_B8G8R8A8_SRGB:
    return VK_FORMAT_B8G8R8A8_UNORM;
  case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
    return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
  case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
    return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
  case VK_FORMAT_BC2_UNORM_BLOCK:
    return VK_FORMAT_BC2_SRGB_BLOCK;
  case VK_FORMAT_BC2_SRGB_BLOCK:
    return VK_FORMAT_BC2_UNORM_BLOCK;
  case VK_FORMAT_BC3_UNORM_BLOCK:
    return VK_FORMAT_BC3_SRGB_BLOCK;
  case VK_FORMAT_BC3_SRGB_BLOCK:
    return VK_FORMAT_BC3_UNORM_BLOCK;
  case VK_FORMAT_BC7_UNORM_BLOCK:
    return VK_FORMAT_BC7_SRGB_BLOCK;
  case VK_FORMAT_BC7_SRGB_BLOCK:
    return VK_FORMAT_BC7_UNORM_BLOCK;
  default:
    return VK_FORMAT_UNDEFINED;
  }
}

static VkImageAspectFlags format_aspects(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_D32_SFLOAT:
        return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_S8_UINT:
        return VK_IMAGE_ASPECT_STENCIL_BIT;
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
    case VK_FORMAT_D24_UNORM_S8_UINT:
        return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default:
        return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

static bool is_compressed(VkFormat f)
{
    return f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_BC7_SRGB_BLOCK;
}

/* copy unit size: one texel or one compressed 4 by 4 block. */
static uint32_t texel_bytes(VkFormat f, VkImageAspectFlags aspect)
{
    if (aspect == VK_IMAGE_ASPECT_STENCIL_BIT)
        return 1;
    if (aspect == VK_IMAGE_ASPECT_DEPTH_BIT)
        return f == VK_FORMAT_D16_UNORM ? 2 : 4;
    switch (f) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_SRGB: case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8_UINT:
    case VK_FORMAT_R8_SINT:
        return 1;
    case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_SNORM: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT:
    case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_SRGB: case VK_FORMAT_R8G8_SNORM:
    case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_B5G6R5_UNORM_PACK16:
    case VK_FORMAT_A1R5G5B5_UNORM_PACK16: case VK_FORMAT_B4G4R4A4_UNORM_PACK16:
        return 2;
    case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32_SFLOAT:
    case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R16G16B16A16_SNORM: case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R16G16B16A16_SINT: case VK_FORMAT_R16G16B16A16_SFLOAT:
    case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: case VK_FORMAT_BC4_UNORM_BLOCK:
    case VK_FORMAT_BC4_SNORM_BLOCK:
        return 8;
    case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT: case VK_FORMAT_R32G32B32A32_SFLOAT:
    case VK_FORMAT_BC2_UNORM_BLOCK: case VK_FORMAT_BC2_SRGB_BLOCK: case VK_FORMAT_BC3_UNORM_BLOCK:
    case VK_FORMAT_BC3_SRGB_BLOCK: case VK_FORMAT_BC5_UNORM_BLOCK: case VK_FORMAT_BC5_SNORM_BLOCK:
    case VK_FORMAT_BC6H_SFLOAT_BLOCK: case VK_FORMAT_BC6H_UFLOAT_BLOCK: case VK_FORMAT_BC7_UNORM_BLOCK:
    case VK_FORMAT_BC7_SRGB_BLOCK:
        return 16;
    default:
        return 4;
    }
}

static VkFormat vertex_format(uint32_t f)
{
    static const VkFormat table[] = {
        [1] = VK_FORMAT_R8G8_UINT, [2] = VK_FORMAT_R8G8B8_UINT, [3] = VK_FORMAT_R8G8B8A8_UINT,
        [4] = VK_FORMAT_R8G8_SINT, [5] = VK_FORMAT_R8G8B8_SINT, [6] = VK_FORMAT_R8G8B8A8_SINT,
        [7] = VK_FORMAT_R8G8_UNORM, [8] = VK_FORMAT_R8G8B8_UNORM, [9] = VK_FORMAT_R8G8B8A8_UNORM,
        [10] = VK_FORMAT_R8G8_SNORM, [11] = VK_FORMAT_R8G8B8_SNORM, [12] = VK_FORMAT_R8G8B8A8_SNORM,
        [13] = VK_FORMAT_R16G16_UINT, [14] = VK_FORMAT_R16G16B16_UINT, [15] = VK_FORMAT_R16G16B16A16_UINT,
        [16] = VK_FORMAT_R16G16_SINT, [17] = VK_FORMAT_R16G16B16_SINT, [18] = VK_FORMAT_R16G16B16A16_SINT,
        [19] = VK_FORMAT_R16G16_UNORM, [20] = VK_FORMAT_R16G16B16_UNORM, [21] = VK_FORMAT_R16G16B16A16_UNORM,
        [22] = VK_FORMAT_R16G16_SNORM, [23] = VK_FORMAT_R16G16B16_SNORM, [24] = VK_FORMAT_R16G16B16A16_SNORM,
        [25] = VK_FORMAT_R16G16_SFLOAT, [26] = VK_FORMAT_R16G16B16_SFLOAT, [27] = VK_FORMAT_R16G16B16A16_SFLOAT,
        [28] = VK_FORMAT_R32_SFLOAT, [29] = VK_FORMAT_R32G32_SFLOAT, [30] = VK_FORMAT_R32G32B32_SFLOAT,
        [31] = VK_FORMAT_R32G32B32A32_SFLOAT, [32] = VK_FORMAT_R32_SINT, [33] = VK_FORMAT_R32G32_SINT,
        [34] = VK_FORMAT_R32G32B32_SINT, [35] = VK_FORMAT_R32G32B32A32_SINT, [36] = VK_FORMAT_R32_UINT,
        [37] = VK_FORMAT_R32G32_UINT, [38] = VK_FORMAT_R32G32B32_UINT, [39] = VK_FORMAT_R32G32B32A32_UINT,
        [40] = VK_FORMAT_A2B10G10R10_SNORM_PACK32, [41] = VK_FORMAT_A2B10G10R10_UNORM_PACK32,
        [42] = VK_FORMAT_B8G8R8A8_UNORM, [45] = VK_FORMAT_R8_UINT, [46] = VK_FORMAT_R8_SINT,
        [47] = VK_FORMAT_R8_UNORM, [48] = VK_FORMAT_R8_SNORM, [49] = VK_FORMAT_R16_UINT, [50] = VK_FORMAT_R16_SINT,
        [51] = VK_FORMAT_R16_UNORM, [52] = VK_FORMAT_R16_SNORM, [53] = VK_FORMAT_R16_SFLOAT,
        /* 64 bit components, for the double attributes of glVertexAttribLPointer. */
        [120] = VK_FORMAT_R64_SFLOAT, [121] = VK_FORMAT_R64G64_SFLOAT, [122] = VK_FORMAT_R64G64B64_SFLOAT,
        [123] = VK_FORMAT_R64G64B64A64_SFLOAT,
    };
    VkFormat v = f < sizeof(table) / sizeof(table[0]) ? table[f] : VK_FORMAT_UNDEFINED;
    VkFormatProperties props;
    g_vk.fn.vkGetPhysicalDeviceFormatProperties(g_vk.physical_device, v, &props);
    if (v && !(props.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT)) {
        /* three components the GPU cannot fetch read as four, the fourth from the next element. */
        static const VkFormat wider[][2] = {
            {VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8A8_UINT}, {VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R8G8B8A8_SINT},
            {VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8A8_UNORM}, {VK_FORMAT_R8G8B8_SNORM, VK_FORMAT_R8G8B8A8_SNORM},
            {VK_FORMAT_R16G16B16_UINT, VK_FORMAT_R16G16B16A16_UINT},
            {VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R16G16B16A16_SINT},
            {VK_FORMAT_R16G16B16_UNORM, VK_FORMAT_R16G16B16A16_UNORM},
            {VK_FORMAT_R16G16B16_SNORM, VK_FORMAT_R16G16B16A16_SNORM},
            {VK_FORMAT_R16G16B16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT},
        };
        for (size_t i = 0; i < sizeof(wider) / sizeof(wider[0]); i++)
            if (wider[i][0] == v)
                return wider[i][1];
    }
    return v;
}

static VkBlendFactor blend_factor(uint8_t f)
{
    static const VkBlendFactor table[] = {
        VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
        VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
        VK_BLEND_FACTOR_SRC_ALPHA_SATURATE, VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
        VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA, VK_BLEND_FACTOR_SRC1_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR, VK_BLEND_FACTOR_SRC1_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA,
    };
    return f < sizeof(table) / sizeof(table[0]) ? table[f] : VK_BLEND_FACTOR_ONE;
}

/* Metal's write mask has red in its high bit, Vulkan's in its low one. */
static VkColorComponentFlags write_mask(uint8_t m)
{
    return ((m & 8) ? VK_COLOR_COMPONENT_R_BIT : 0) | ((m & 4) ? VK_COLOR_COMPONENT_G_BIT : 0) |
           ((m & 2) ? VK_COLOR_COMPONENT_B_BIT : 0) | ((m & 1) ? VK_COLOR_COMPONENT_A_BIT : 0);
}

static VkSamplerAddressMode address_mode(uint8_t m)
{
    switch (m) {
    case 1: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    case 2: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case 3: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case 4:
    case 5: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}

/* Metal's swizzle names zero, one, then red to alpha from 0; Vulkan's from 1 after identity. */
static VkComponentSwizzle component(uint8_t s)
{
    return s <= 5 ? (VkComponentSwizzle)(s + 1) : VK_COMPONENT_SWIZZLE_IDENTITY;
}

/* ---------------------------------------------------------------- memory */

/* device memory in large blocks, handed out first fit. */
typedef struct Range {
    VkDeviceSize offset, size;
} Range;

typedef struct Block {
    struct Block *next;
    VkDeviceMemory memory;
    VkDeviceSize size;
    uint32_t type;
    Range *free;
    uint32_t free_count, free_cap, live;
} Block;

typedef struct Alloc {
    Block *block; /* null for memory of its own. */
    VkDeviceMemory memory;
    VkDeviceSize offset, size;
} Alloc;

static pthread_mutex_t g_blocks_lock = PTHREAD_MUTEX_INITIALIZER;
static Block *g_blocks;

static bool range_grow(Block *b)
{
    uint64_t cap = b->free_cap ? 2ull * b->free_cap : 16;
    if (cap > UINT32_MAX || cap > SIZE_MAX / sizeof(Range))
        return false;
    Range *grown = realloc(b->free, (size_t)cap * sizeof(Range));
    if (!grown)
        return false;
    b->free = grown;
    b->free_cap = (uint32_t)cap;
    return true;
}

static bool range_insert(Block *b, uint32_t at, Range r)
{
    if (b->free_count == b->free_cap && !range_grow(b))
        return false;
    memmove(&b->free[at + 1], &b->free[at], (b->free_count - at) * sizeof(Range));
    b->free[at] = r;
    b->free_count++;
    return true;
}

/* 1 allocated, 0 no fit, -1 unable to grow the free list. */
static int block_take(Block *b, VkDeviceSize size, VkDeviceSize align, VkDeviceSize *offset)
{
    for (uint32_t i = 0; i < b->free_count; i++) {
        Range *r = &b->free[i];
        VkDeviceSize start = (r->offset + align - 1) & ~(align - 1);
        if (start + size > r->offset + r->size)
            continue;
        VkDeviceSize end = r->offset + r->size;
        Range before = {r->offset, start - r->offset}, after = {start + size, end - start - size};
        /* N live allocations leave at most N + 1 gaps. Reserve one more
         * slot for insertion before coalescing so release never allocates. */
        if (b->live + 2 >= b->free_cap && !range_grow(b))
            return -1;
        if (before.size && after.size && !range_insert(b, i + 1, after))
            return -1;
        if (before.size || after.size) {
            b->free[i] = before.size ? before : after;
        } else {
            memmove(&b->free[i], &b->free[i + 1], (b->free_count - i - 1) * sizeof(Range));
            b->free_count--;
        }
        b->live++;
        *offset = start;
        return 1;
    }
    return 0;
}

static bool block_give(Block *b, VkDeviceSize offset, VkDeviceSize size)
{
    uint32_t i = 0;
    while (i < b->free_count && b->free[i].offset < offset)
        i++;
    if (!range_insert(b, i, (Range){offset, size}))
        return false;
    b->live--;
    if (i + 1 < b->free_count && b->free[i].offset + b->free[i].size == b->free[i + 1].offset) {
        b->free[i].size += b->free[i + 1].size;
        memmove(&b->free[i + 1], &b->free[i + 2], (b->free_count - i - 2) * sizeof(Range));
        b->free_count--;
    }
    if (i > 0 && b->free[i - 1].offset + b->free[i - 1].size == b->free[i].offset) {
        b->free[i - 1].size += b->free[i].size;
        memmove(&b->free[i], &b->free[i + 1], (b->free_count - i - 1) * sizeof(Range));
        b->free_count--;
    }
    return true;
}

static bool allocate(const VkMemoryRequirements *req, VkMemoryPropertyFlags want, Alloc *out)
{
    int32_t type = memory_type(req->memoryTypeBits, want);
    if (type < 0)
        type = memory_type(req->memoryTypeBits, 0);
    if (type < 0)
        return false;
    memset(out, 0, sizeof(*out));
    if (req->size > BLOCK_BYTES / 4) {
        VkMemoryAllocateInfo info = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req->size, (uint32_t)type};
        if (g_vk.fn.vkAllocateMemory(g_vk.device, &info, nullptr, &out->memory) != VK_SUCCESS)
            return false;
        out->size = req->size;
        return true;
    }
    pthread_mutex_lock(&g_blocks_lock);
    VkDeviceSize offset = 0;
    Block *b;
    for (b = g_blocks; b; b = b->next) {
        if (b->type != (uint32_t)type)
            continue;
        int taken = block_take(b, req->size, req->alignment, &offset);
        if (taken < 0) {
            pthread_mutex_unlock(&g_blocks_lock);
            return false;
        }
        if (taken)
            break;
    }
    if (!b) {
        b = calloc(1, sizeof(*b));
        VkMemoryAllocateInfo info = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, BLOCK_BYTES, (uint32_t)type};
        if (!b || g_vk.fn.vkAllocateMemory(g_vk.device, &info, nullptr, &b->memory) != VK_SUCCESS) {
            free(b);
            pthread_mutex_unlock(&g_blocks_lock);
            return false;
        }
        b->size = BLOCK_BYTES;
        b->type = (uint32_t)type;
        if (!range_insert(b, 0, (Range){0, BLOCK_BYTES}) || block_take(b, req->size, req->alignment, &offset) != 1) {
            pthread_mutex_unlock(&g_blocks_lock);
            g_vk.fn.vkFreeMemory(g_vk.device, b->memory, nullptr);
            free(b->free);
            free(b);
            return false;
        }
        b->next = g_blocks;
        g_blocks = b;
    }
    pthread_mutex_unlock(&g_blocks_lock);
    out->block = b;
    out->memory = b->memory;
    out->offset = offset;
    out->size = req->size;
    return true;
}

static bool block_is_empty(const Block *b)
{
    return b->free_count == 1 && b->free[0].offset == 0 && b->free[0].size == b->size;
}

static Block *sweep_empty_blocks_locked(bool keep_one_per_type)
{
    uint32_t kept_mask = 0;
    Block *to_free = nullptr;
    for (Block **link = &g_blocks; *link;) {
        Block *b = *link;
        if (block_is_empty(b)) {
            uint32_t bit = b->type < 32 ? (1u << b->type) : 0;
            bool has_other = false;
            if (keep_one_per_type) {
                if (bit && !(kept_mask & bit)) {
                    for (Block *o = g_blocks; o; o = o->next)
                        if (o != b && o->type == b->type && !block_is_empty(o)) {
                            has_other = true;
                            break;
                        }
                    if (!has_other) {
                        kept_mask |= bit;
                        link = &b->next;
                        continue;
                    }
                }
            }
            *link = b->next;
            b->next = to_free;
            to_free = b;
        } else {
            link = &b->next;
        }
    }
    return to_free;
}

static void free_blocks_unlocked(Block *list)
{
    while (list) {
        Block *next = list->next;
        g_vk.fn.vkFreeMemory(g_vk.device, list->memory, nullptr);
        free(list->free);
        free(list);
        list = next;
    }
}

static void release_alloc(Alloc *a)
{
    if (a->block) {
        Block *to_free = nullptr;
        pthread_mutex_lock(&g_blocks_lock);
        if (!block_give(a->block, a->offset, a->size)) {
            pthread_mutex_unlock(&g_blocks_lock);
            mime_error("gpu: cannot return memory to block");
            return;
        }
        if (block_is_empty(a->block))
            to_free = sweep_empty_blocks_locked(true);
        pthread_mutex_unlock(&g_blocks_lock);
        if (to_free)
            free_blocks_unlocked(to_free);
    } else if (a->memory) {
        g_vk.fn.vkFreeMemory(g_vk.device, a->memory, nullptr);
    }
    memset(a, 0, sizeof(*a));
}

/* ---------------------------------------------------------------- objects */

typedef struct View {
    uint32_t key; /* level, slice and aspect. */
    VkImageView view;
} View;

typedef struct ImageState {
  int refs;
  VkImage image;
  Alloc mem;
  VkImageLayout layout;
  VkPipelineStageFlags2 write_stage;
  VkAccessFlags2 write_access;
  VkPipelineStageFlags2 read_stages;
  VkFormat format;
  uint32_t width, height, depth, levels, layers, samples;
  uint32_t type;
  VkImageAspectFlags aspect;
  bool has_storage;
  bool any_format;
  bool target;
  bool surface;
} ImageState;

typedef struct Texture {
    VkImage image;
    ImageState *img;
    VkImageView sampled;
    VkFormat format;
    VkImageAspectFlags aspect;
    VkImageViewType view_type;
    uint32_t mtl_format, type;
    uint32_t width, height, depth, levels, layers, samples;
    uint32_t swizzle;
    bool mip_storage;
    bool is_view;
    View *views;
    uint32_t view_count;
    VkBufferView buffer_view; /* a texture buffer, which has no image. */
    uint32_t base_level, base_layer; /* a view of another texture's storage starts here in it. */
} Texture;

typedef struct Program {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    bool done, compiled;
    VkShaderModule module[MIME_GPU_STAGES];
    VkShaderModule extra[MIME_SHADER_EXTRAS]; /* tessellation control, tessellation evaluation, geometry. */
    bool has_tess, has_geometry;
    uint32_t geometry_class; /* topology class of the geometry shader's input, as MimeGpuPipelineDesc has it. */
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    MimeShaderBinding *bindings;
    uint32_t binding_count, max_draws;
    bool has_uniforms;
    bool uses_clip_mask;
    VkShaderStageFlags clip_stage;
    uint32_t local_slots, local_threads;
    VkShaderModule draw_module[MIME_GPU_STAGES];
    SpirvVertexFetch fetch;
    uint32_t draw_stride, draw_slots;
    uint32_t uniform_size, dynamic_blocks;
    bool compute, writes_guest, writes_images;
    VkPipeline compute_pipeline;
} Program;

enum { PIPELINE_VARIANTS = 48 };

typedef struct Pipeline {
    bool valid;
    MimeGpuPipelineDesc desc;
    Program *program;
    VkPipeline variants[PIPELINE_VARIANTS];
} Pipeline;

typedef struct Surface {
    Texture color, depth;
    MvkImageChain *chain;
    VkSemaphore rendered;
    bool presented;  /* in the presenter's hands: the next use waits for it. */
    uint32_t width, height, samples;
    uint16_t depth_format, stencil_format;
    MvkTarget target;
    bool sync, live;
} Surface;

typedef struct Binding {
    uint32_t id;
    uint32_t sampler;
    bool surface;
} Binding;

/* deferred destruction after the last batch using each object completes. */
typedef struct Garbage {
    uint64_t value;
    VkImage image;
    VkBuffer buffer;
    VkImageView view;
    VkBufferView buffer_view;
    VkPipeline pipeline;
    Alloc mem;
} Garbage;

typedef struct Batch {
    VkCommandBuffer cmd;
    uint64_t value;      /* of the channel's timeline, 0 while recording or free. */
    bool writes_guest;
    bool had_layout_transition;
    uint64_t submit_ns;
    uint32_t ring_start; /* where the uniform ring was when it began. */
    VkDescriptorPool pools[16];
    uint32_t pool_count;
} Batch;

typedef struct SavedCommand {
  Batch *batch;
  MimeGpuPass pass;
  union {
    MimeGpuDraw arrays;
    MimeGpuDrawIndexed indexed;
    MimeGpuDispatch dispatch;
  } work;
  uint32_t uniform_bytes;
  bool recording;
} SavedCommand;

#define TIMER_SLOTS 256

typedef struct TimerBlock {
  struct TimerBlock *next;
  VkQueryPool pool;
  uint64_t value;
  uint32_t count;
  MimeGpuMem result[TIMER_SLOTS];
} TimerBlock;

#define GEOMETRY_PAGES 4
#define GEOMETRY_BYTES (GEOMETRY_PAGES * MIME_GPU_MAX_GEOMETRY)
#define GEOMETRY_SLOTS 1024
#define PIXEL_SLOTS 4

static_assert(PIXEL_SLOTS <= MIME_GPU_MAX_STORAGE_BLOCKS);
static_assert(MIME_GPU_MAX_STORAGE_BLOCKS <= 32);

typedef struct CachedRange {
  MimeGpuMem src;
  uint64_t start, size;
} CachedRange;

typedef struct GeometryPage {
  VkBuffer buffer;
  Alloc memory;
} GeometryPage;

typedef struct MipPass {
  VkSampler sampler;
  VkDescriptorSetLayout set;
  VkPipelineLayout layout;
  VkPipeline pipeline;
  bool tried;
} MipPass;

typedef struct Channel {
    uint32_t id;
    MimeVm *vm;
    MimeGpuHeader *hdr;
    uint8_t *ring;
    VkBuffer scratch;
    VkDeviceSize scratch_size;
    Alloc scratch_memory;
    CachedRange ranges[MIME_GPU_MAX_STORAGE_BLOCKS];
    uint64_t storage_offsets[MIME_GPU_MAX_STORAGE_BLOCKS];
    uint32_t resident, pixel_count;
    uint32_t bound_slots, candidate;
    GeometryPage geometry[GEOMETRY_PAGES];
    uint64_t geometry_head;
    CachedRange cached[GEOMETRY_SLOTS];
    VkBuffer blocks[MIME_GPU_MAX_BLOCKS];
    VkDeviceMemory block_memory[MIME_GPU_MAX_BLOCKS];
    uint8_t *block_base[MIME_GPU_MAX_BLOCKS];
    uint64_t block_size[MIME_GPU_MAX_BLOCKS];

    pthread_t thread, retirer;
    MimeWake *kick;
    volatile bool stop;

    VkCommandPool pool;
    VkSemaphore timeline;
    uint64_t deferred_fence;
    uint64_t submitted;            /* the last value of the timeline submitted. */
    volatile uint64_t completed;   /* the last one the GPU passed. */
    uint64_t batch_ns, last_submit_ns;
    pthread_mutex_t retire_lock;
    pthread_cond_t retire_cond;
    uint64_t retired;
    bool retire_stop;
    Batch batches[MAX_BATCHES];
    Batch *batch;                  /* recording, or null. */
    VkSemaphore waits[8];
    uint32_t wait_count;
    VkSemaphore signal;
    SavedCommand saved;
    struct {
        uint64_t value, fence;
    } fences[256];                 /* guest fences by batch value, for the retirer. */
    uint32_t fence_head, fence_tail;
    Garbage *garbage;
    uint32_t garbage_count, garbage_cap;
    VkDescriptorPool *spare_pools;
    uint32_t spare_count, spare_cap;

    /* the uniform ring, host visible. */
    VkBuffer uniforms;
    VkDeviceMemory uniforms_mem;
    uint8_t *uniforms_map;
    uint32_t ring_head;

    Texture *textures;
    uint32_t textures_cap;
    Program **programs;
    uint32_t programs_cap;
    Pipeline *pipelines;
    uint32_t pipelines_cap;
    MimeGpuDepthStencilCreate *depth_states;
    uint32_t depth_states_cap;
    VkSampler *samplers;
    uint32_t samplers_cap;
    Surface *surfaces;
    uint32_t surfaces_cap;

    /* the guest's pass and whether rendering to it is open. */
    MimeGpuPass pass;
    VkExtent2D render_extent; /* the active Vulkan render area, bounded by the bound image views. */
    bool pass_live, rendering, warned_render_extent;
    uint32_t writes;
    VkFormat pass_color[MIME_GPU_MAX_COLORS], pass_depth, pass_stencil;
    uint32_t pass_samples;

    struct {
        uint32_t pipeline_id;
        bool draw_uniforms;
        bool robust_vertex, bound_robust;
        VkPipeline bound, compute_bound;
        VkPrimitiveTopology topology;
        VkBuffer index_buffer;
        VkIndexType index_type;
        Program *program;
        MimeGpuDepthStencilCreate depth;
        bool has_depth;
        uint32_t front_ref, back_ref;
        MimeGpuSetRaster raster;
        VkViewport viewport;
        MimeGpuRect scissor;
        bool has_scissor;
        /* viewports and scissors that differ from the one the plain commands set for all. */
        VkViewport viewport_own[MIME_GPU_MAX_VIEWPORTS];
        MimeGpuRect scissor_own[MIME_GPU_MAX_VIEWPORTS];
        uint32_t viewport_own_mask, scissor_own_mask;
        float blend[4];
        MimeGpuMem vb[MIME_GPU_MAX_ATTRIBS];
        uint32_t vb_mask;
        uint8_t uniforms[UNIFORM_TABLE_BYTES];
        uint32_t uniform_bytes, uniform_range;
        uint32_t offsets[1 + MIME_GPU_MAX_UNIFORM_BLOCKS];
        struct {
          VkBuffer buffer;
          uint32_t stages, range;
        } dynamic[MIME_GPU_MAX_UNIFORM_BLOCKS];
        bool uniforms_placed;
        MimeGpuMem uniform_buffers[MIME_GPU_STAGES][MIME_GPU_MAX_UNIFORM_BLOCKS];
        uint32_t uniform_buffer_mask[MIME_GPU_STAGES];
        Binding tex[MIME_GPU_STAGES][MIME_GPU_MAX_TEXTURES];
        uint32_t tex_mask[MIME_GPU_STAGES];
        MimeGpuSetStorageBuffer storage[MIME_GPU_MAX_STORAGE_BLOCKS];
        MimeGpuSetImage images[MIME_GPU_MAX_IMAGES];
        VkDescriptorSet set;
        bool set_has_general;
        uint32_t dirty;
    } st;

    MipPass mip;
    VkPipeline clear_pipelines[16];
    uint64_t clear_keys[16];
    VkPipelineLayout clear_layout;

    /* queries and transform feedback, see the scopes below. */
    struct HostQuery *queries;
    uint32_t queries_cap;
    uint32_t active_queries[16];
    uint32_t active_query_count;
    struct QueryPool *query_pools[3];
    struct QueryDone *query_done;
    uint32_t query_done_count, query_done_cap;
    TimerBlock *timers, *timer_head, *timer_tail, *free_timers;
    pthread_mutex_t query_lock;
    struct {
        bool requested, inside, has_counter;
        uint32_t object, count;
        struct {
            MimeGpuMem mem;
            uint64_t size;
        } buffer[MIME_GPU_MAX_XFB_BUFFERS];
        VkBuffer counters;
        VkDeviceMemory counters_memory;
    } xfb;

    /* the other stages sent for the program the next PROGRAM_CREATE makes. */
    struct {
        bool valid, failed;
        uint32_t id;
        char *extra[MIME_SHADER_EXTRAS];
        char *feedback, *fragment;
        size_t feedback_len, fragment_len;
        bool separate;
    } stages;
} Channel;

enum {
    WRITE_NONE = 0,
    WRITE_COLOR = 1u << 0,
    WRITE_DEPTH = 1u << 1,
    WRITE_TRANSFER = 1u << 2,
    WRITE_COMPUTE = 1u << 3,
    WRITE_COMPUTE_SYNC = 1u << 4,
    WRITE_SHADER = 1u << 5,
    WRITE_ALL = 1u << 6,
};

enum {
    DIRTY_PIPELINE = 1u << 0,
    DIRTY_DEPTH = 1u << 1,
    DIRTY_RASTER = 1u << 2,
    DIRTY_VIEWPORT = 1u << 3,
    DIRTY_SCISSOR = 1u << 4,
    DIRTY_BLEND = 1u << 5,
    DIRTY_VB = 1u << 6,
    DIRTY_UNIFORMS = 1u << 7,
    DIRTY_TEXTURES = 1u << 8,
    DIRTY_SET = 1u << 9,
    DIRTY_BIND = 1u << 10,
    DIRTY_STATE = 0x7F,
    DIRTY_ALL = 0x7FF,
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static Channel *g_channels[MAX_CHANNELS];

/* dummy textures for samplers with nothing bound, by view type, and their sampler. */
static Texture g_dummy[8];

static bool is_image_buffer(uint32_t gl_type)
{
    return gl_type == 0x9051 || gl_type == 0x905C || gl_type == 0x9067;
}
static VkSampler g_default_sampler;

static Channel *find_channel(uint64_t id_)
{
    pthread_mutex_lock(&g_lock);
    Channel *c = id_ < MAX_CHANNELS ? g_channels[id_] : nullptr;
    pthread_mutex_unlock(&g_lock);
    return c;
}

static void *slot(void **table, uint32_t *cap, uint32_t id_, size_t size)
{
    if (id_ >= 0x40000000u)
        return nullptr;
    if (id_ >= *cap) {
        uint32_t n = *cap ? *cap : 64;
        while (n <= id_)
            n *= 2;
        if (size > SIZE_MAX / n)
            return nullptr;
        void *grown = realloc(*table, (size_t)n * size);
        if (!grown)
            return nullptr;
        *table = grown;
        memset((uint8_t *)*table + (size_t)*cap * size, 0, (size_t)(n - *cap) * size);
        *cap = n;
    }
    return (uint8_t *)*table + (size_t)id_ * size;
}

#define SLOT(c, table, id_) ((typeof((c)->table))slot((void **)&(c)->table, &(c)->table##_cap, id_, sizeof(*(c)->table)))

static bool channel_lost(Channel *c)
{
    return __atomic_load_n(&c->hdr->lost, __ATOMIC_ACQUIRE) != 0;
}

static void lose(Channel *c, const char *why)
{
    if (!__atomic_exchange_n(&c->hdr->lost, 1, __ATOMIC_ACQ_REL))
        mime_warn("gpu: channel %u stops: %s", c->id, why);
}

/* the heap buffer and offset of guest memory, null when out of range. */
static VkBuffer heap(Channel *c, const MimeGpuMem *m, uint64_t size, uint64_t *offset)
{
    if (m->block >= MIME_GPU_MAX_BLOCKS || !c->blocks[m->block] || m->offset > c->block_size[m->block] ||
        size > c->block_size[m->block] - m->offset)
        return VK_NULL_HANDLE;
    *offset = m->offset;
    return c->blocks[m->block];
}

static GeometryPage *geometry_page(Channel *c, uint64_t pos)
{
  return &c->geometry[pos / MIME_GPU_MAX_GEOMETRY % GEOMETRY_PAGES];
}

static VkBuffer geometry_buffer(Channel *c, const MimeGpuMem *m,
                                uint64_t size, uint64_t *offset)
{
  if (m->cache_id) {
    const CachedRange *g = &c->cached[m->cache_id % GEOMETRY_SLOTS];
    uint64_t at = m->offset - g->src.offset;
    if (m->cache_id == g->src.cache_id && m->block == g->src.block &&
        c->geometry_head - g->start <= GEOMETRY_BYTES &&
        at < g->size && size <= g->size - at) {
      *offset = g->start % MIME_GPU_MAX_GEOMETRY + at;
      return geometry_page(c, g->start)->buffer;
    }
  }
  return heap(c, m, size, offset);
}

static void *heap_ptr(Channel *c, const MimeGpuMem *m, uint64_t size)
{
    uint64_t off;
    if (!heap(c, m, size, &off))
        return nullptr;
    return c->block_base[m->block] + off;
}

static uint64_t now_ns(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void record_batch_ns(Channel *c, uint64_t elapsed)
{
  uint64_t ema = __atomic_load_n(&c->batch_ns, __ATOMIC_RELAXED);
  uint64_t next = ema ? (ema * 3 + elapsed) / 4 : elapsed;
  __atomic_store_n(&c->batch_ns, next, __ATOMIC_RELAXED);
}

static inline void cpu_relax(void)
{
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#else
    __asm__ volatile("yield");
#endif
}

/* ---------------------------------------------------------------- batches */

static void defer(Channel *c, Garbage g)
{
    if (c->garbage_count == c->garbage_cap) {
        c->garbage_cap = c->garbage_cap ? c->garbage_cap * 2 : 64;
        c->garbage = realloc(c->garbage, c->garbage_cap * sizeof(Garbage));
    }
    g.value = c->submitted + 1;
    c->garbage[c->garbage_count++] = g;
}

static void destroy_garbage(Garbage *g)
{
    if (g->view)
        g_vk.fn.vkDestroyImageView(g_vk.device, g->view, nullptr);
    if (g->buffer)
        g_vk.fn.vkDestroyBuffer(g_vk.device, g->buffer, nullptr);
    if (g->buffer_view)
        g_vk.fn.vkDestroyBufferView(g_vk.device, g->buffer_view, nullptr);
    if (g->image)
        g_vk.fn.vkDestroyImage(g_vk.device, g->image, nullptr);
    if (g->pipeline)
        g_vk.fn.vkDestroyPipeline(g_vk.device, g->pipeline, nullptr);
    release_alloc(&g->mem);
}

/* releases resources held by completed batches. */
static void collect(Channel *c)
{
    uint64_t done = __atomic_load_n(&c->completed, __ATOMIC_ACQUIRE);
    uint32_t keep = 0;
    for (uint32_t i = 0; i < c->garbage_count; i++) {
        if (c->garbage[i].value <= done)
            destroy_garbage(&c->garbage[i]);
        else
            c->garbage[keep++] = c->garbage[i];
    }
    c->garbage_count = keep;
}

static void recycle(Channel *c, Batch *b)
{
    for (uint32_t i = 0; i < b->pool_count; i++) {
        g_vk.fn.vkResetDescriptorPool(g_vk.device, b->pools[i], 0);
        if (c->spare_count == c->spare_cap) {
            c->spare_cap = c->spare_cap ? c->spare_cap * 2 : 16;
            c->spare_pools = realloc(c->spare_pools, c->spare_cap * sizeof(VkDescriptorPool));
        }
        c->spare_pools[c->spare_count++] = b->pools[i];
    }
    b->pool_count = 0;
    b->value = 0;
}

static VkResult wait_timeline(Channel *c, uint64_t value, uint64_t timeout)
{
  VkSemaphoreWaitInfo info = {
    VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0,
    1, &c->timeline, &value
  };
  return g_vk.fn.vkWaitSemaphores(g_vk.device, &info, timeout);
}

static void wait_value(Channel *c, uint64_t value)
{
    if (__atomic_load_n(&c->completed, __ATOMIC_ACQUIRE) >= value)
        return;
    wait_timeline(c, value, UINT64_MAX);
    uint64_t done = __atomic_load_n(&c->completed, __ATOMIC_ACQUIRE);
    while (done < value && !__atomic_compare_exchange_n(&c->completed, &done, value, false, __ATOMIC_ACQ_REL,
                                                         __ATOMIC_ACQUIRE))
        ;
}

/* starts recording on a free command buffer. */
static Batch *batch(Channel *c)
{
    if (c->batch)
        return c->batch;
    c->saved.batch = nullptr;
    Batch *pick = nullptr;
    for (int i = 0; i < MAX_BATCHES && !pick; i++)
        if (!c->batches[i].value)
            pick = &c->batches[i];
    if (!pick) {
        for (int i = 0; i < MAX_BATCHES; i++)
            if (!pick || c->batches[i].value < pick->value)
                pick = &c->batches[i];
        wait_value(c, pick->value);
    }
    for (int i = 0; i < MAX_BATCHES; i++)
        if (c->batches[i].value && c->batches[i].value <= __atomic_load_n(&c->completed, __ATOMIC_ACQUIRE))
            recycle(c, &c->batches[i]);
    collect(c);
    if (!pick->cmd) {
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, c->pool,
                                          VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        g_vk.fn.vkAllocateCommandBuffers(g_vk.device, &ai, &pick->cmd);
    }
    VkCommandBufferBeginInfo begin = {
      VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
      c->saved.recording ? 0 : VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT
    };
    g_vk.fn.vkBeginCommandBuffer(pick->cmd, &begin);
    pick->writes_guest = false;
    pick->had_layout_transition = false;
    pick->ring_start = c->ring_head;
    c->batch = pick;
    c->st.dirty = DIRTY_ALL;
    c->st.bound = VK_NULL_HANDLE;
    c->st.compute_bound = VK_NULL_HANDLE;
    c->st.index_buffer = VK_NULL_HANDLE;
    c->st.program = nullptr;
    c->st.set = VK_NULL_HANDLE;
    c->st.set_has_general = false;
    c->st.uniforms_placed = false;
    return pick;
}

static VkCommandBuffer cbuf(Channel *c)
{
    return batch(c)->cmd;
}

static void write_src(uint32_t writes, VkPipelineStageFlags2 *stage,
                      VkAccessFlags2 *access)
{
  VkPipelineStageFlags2 s = 0;
  VkAccessFlags2 a = 0;
  if (writes & WRITE_ALL) {
    s = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    a = VK_ACCESS_2_MEMORY_WRITE_BIT;
  }
  else {
    if (writes & WRITE_COLOR) {
      s |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
      a |= VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    }
    if (writes & WRITE_DEPTH) {
      s |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
           VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
      a |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    }
    if (writes & WRITE_TRANSFER) {
      s |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
      a |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
    }
    if (writes & (WRITE_COMPUTE | WRITE_COMPUTE_SYNC)) {
      s |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
      a |= VK_ACCESS_2_SHADER_WRITE_BIT;
    }
    if (writes & WRITE_SHADER) {
      s |= VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
      a |= VK_ACCESS_2_SHADER_WRITE_BIT;
      if (g_xfb) {
        s |= VK_PIPELINE_STAGE_2_TRANSFORM_FEEDBACK_BIT_EXT;
        a |= VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT |
             VK_ACCESS_2_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT;
      }
    }
  }
  *stage = s;
  *access = a;
}

static void barrier(Channel *c)
{
  if (!c->writes)
    return;

  VkPipelineStageFlags2 src_stage;
  VkAccessFlags2 src_access;
  write_src(c->writes, &src_stage, &src_access);
  VkMemoryBarrier2 mb = {
    .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
    .srcStageMask = src_stage,
    .srcAccessMask = src_access,
    .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
    .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT
  };
  VkDependencyInfo dep = {
    .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
    .memoryBarrierCount = 1,
    .pMemoryBarriers = &mb
  };
  g_vk.fn.vkCmdPipelineBarrier2(cbuf(c), &dep);
  c->writes = WRITE_NONE;
}

static void pass_barrier(Channel *c)
{
  if (!c->writes)
    return;
  if (c->writes & ~(WRITE_COLOR | WRITE_DEPTH)) {
    barrier(c);
    return;
  }

  VkPipelineStageFlags2 src_stage = 0, dst_stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
  VkAccessFlags2 src_access = 0, dst_access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
  if (c->writes & WRITE_COLOR) {
    src_stage |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    src_access |= VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    dst_stage |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    dst_access |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
  }
  if (c->writes & WRITE_DEPTH) {
    src_stage |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                 VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    src_access |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dst_stage |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                 VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    dst_access |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                  VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  }
  VkMemoryBarrier2 mb = {
    .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
    .srcStageMask = src_stage,
    .srcAccessMask = src_access,
    .dstStageMask = dst_stage,
    .dstAccessMask = dst_access
  };
  VkDependencyInfo dep = {
    .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
    .memoryBarrierCount = 1,
    .pMemoryBarriers = &mb
  };
  g_vk.fn.vkCmdPipelineBarrier2(cbuf(c), &dep);
  c->writes = WRITE_NONE;
}

static void layout_src_masks(const ImageState *img,
                             VkPipelineStageFlags2 *stage,
                             VkAccessFlags2 *access)
{
  if (img->layout == VK_IMAGE_LAYOUT_UNDEFINED) {
    *stage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
    *access = 0;
    return;
  }
  if (img->layout == VK_IMAGE_LAYOUT_GENERAL) {
    *stage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    *access = VK_ACCESS_2_MEMORY_WRITE_BIT;
    return;
  }

  VkPipelineStageFlags2 s = img->write_stage | img->read_stages;
  VkAccessFlags2 a = img->write_access;
  if (!s) {
    switch (img->layout) {
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
      s = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
      a = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
      break;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
      s = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
          VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
      a = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
      break;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
      s = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
      a = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      break;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
      s = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
      a = 0;
      break;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
      s = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT |
          VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
      a = 0;
      break;
    default:
      s = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
      a = VK_ACCESS_2_MEMORY_WRITE_BIT;
      break;
    }
  }
  *stage = s;
  *access = a;
}

typedef struct ImageBarrierBatch {
  VkImageMemoryBarrier2 items[32];
  uint32_t count;
  bool transitioned;
} ImageBarrierBatch;

static void flush_image_barriers(Channel *c, ImageBarrierBatch *list)
{
  if (!list->count)
    return;

  VkCommandBuffer cb = cbuf(c);
  VkDependencyInfo dep = {
    .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
    .imageMemoryBarrierCount = list->count,
    .pImageMemoryBarriers = list->items
  };
  g_vk.fn.vkCmdPipelineBarrier2(cb, &dep);
  if (list->transitioned)
    c->batch->had_layout_transition = true;
  list->count = 0;
  list->transitioned = false;
}

static void push_image_barrier(Channel *c, ImageBarrierBatch *list,
                               ImageState *img, VkImageLayout dst_layout,
                               VkPipelineStageFlags2 dst_stage,
                               VkAccessFlags2 dst_access, bool discard)
{
  if (!img || !img->image)
    return;

  VkImageLayout old = img->layout;
  bool read_only = dst_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
                   dst_layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  if (old == dst_layout) {
    if (!read_only || !img->write_stage ||
        (img->read_stages & dst_stage) == dst_stage)
      return;
    if (list->count == 32)
      flush_image_barriers(c, list);
    list->items[list->count++] = (VkImageMemoryBarrier2){
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
      .srcStageMask = img->write_stage,
      .srcAccessMask = img->write_access,
      .dstStageMask = dst_stage,
      .dstAccessMask = dst_access,
      .oldLayout = old,
      .newLayout = dst_layout,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = img->image,
      .subresourceRange = {
        img->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS
      }
    };
    img->read_stages |= dst_stage;
    return;
  }

  if (list->count == 32)
    flush_image_barriers(c, list);

  VkPipelineStageFlags2 src_stage;
  VkAccessFlags2 src_access;
  layout_src_masks(img, &src_stage, &src_access);
  VkImageLayout barrier_old = discard ? VK_IMAGE_LAYOUT_UNDEFINED : old;
  list->items[list->count++] = (VkImageMemoryBarrier2){
    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
    .srcStageMask = src_stage,
    .srcAccessMask = src_access,
    .dstStageMask = dst_stage,
    .dstAccessMask = dst_access,
    .oldLayout = barrier_old,
    .newLayout = dst_layout,
    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    .image = img->image,
    .subresourceRange = {
      img->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS
    }
  };
  list->transitioned = true;
  if (old == VK_IMAGE_LAYOUT_GENERAL || dst_layout == VK_IMAGE_LAYOUT_GENERAL)
    c->st.dirty |= DIRTY_SET;
  img->layout = dst_layout;
  if (read_only) {
    img->write_stage = 0;
    img->write_access = 0;
    img->read_stages = dst_stage;
  }
  else {
    img->write_stage = 0;
    img->write_access = 0;
    img->read_stages = 0;
  }
}

static void transition_image(Channel *c, ImageState *img,
                             VkImageLayout dst_layout,
                             VkPipelineStageFlags2 dst_stage,
                             VkAccessFlags2 dst_access, bool discard)
{
  ImageBarrierBatch list = {};
  push_image_barrier(c, &list, img, dst_layout, dst_stage, dst_access, discard);
  flush_image_barriers(c, &list);
}

static void end_rendering(Channel *c);
static void scopes_suspend(Channel *c);
static void scopes_resume(Channel *c);
static void queries_finish(Channel *c, uint64_t completed);
static void xfb_enter(Channel *c);

static void signal_fence(Channel *c, uint64_t value)
{
    uint64_t done = __atomic_load_n(&c->hdr->done_fence, __ATOMIC_ACQUIRE);
    while (done < value &&
           !__atomic_compare_exchange_n(&c->hdr->done_fence, &done, value, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        ;
    uint64_t wait = __atomic_load_n(&c->hdr->wait_fence, __ATOMIC_SEQ_CST);
    if (wait && value >= wait)
        mime_vm_raise_irq(c->vm, MIME_IRQ_GPU);
}

static void submit_batch(Channel *c, Batch *b, uint64_t fence)
{
  uint64_t value = c->submitted + 1;
  VkSemaphoreSubmitInfo waits[8], signals[2];
  for (uint32_t i = 0; i < c->wait_count; i++)
    waits[i] = (VkSemaphoreSubmitInfo){VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, c->waits[i], 0,
                                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
  uint32_t signal_count = 1;
  signals[0] = (VkSemaphoreSubmitInfo){VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, c->timeline, value,
                                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
  if (c->signal)
    signals[signal_count++] = (VkSemaphoreSubmitInfo){VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, c->signal,
                                                      0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
  VkCommandBufferSubmitInfo cb = {
    VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, b->cmd
  };
  VkSubmitInfo2 submit = {
    VK_STRUCTURE_TYPE_SUBMIT_INFO_2, nullptr, 0, c->wait_count, waits,
    1, &cb, signal_count, signals
  };
  uint64_t submit_ns = now_ns();
  b->submit_ns = submit_ns;
  __atomic_store_n(&c->last_submit_ns, submit_ns, __ATOMIC_RELEASE);
  MvkQueueGuard guard = MvkQueueEnter(&g_vk, g_queue);
  VkResult r = g_vk.fn.vkQueueSubmit2(g_queue, 1, &submit, VK_NULL_HANDLE);
  MvkQueueLeave(&guard);
  c->batch = nullptr;
  c->wait_count = 0;
  c->signal = VK_NULL_HANDLE;
  if (r != VK_SUCCESS) {
    lose(c, "the gpu refused a submission");
    signal_fence(c, UINT64_MAX >> 1);
    return;
  }

  b->value = value;
  pthread_mutex_lock(&c->retire_lock);
  /* A waiting guest can resume without waking the retirement thread.
   * Keep the new value private until all earlier results are delivered. */
  if (fence && c->retired == c->submitted &&
      c->fence_head == c->fence_tail &&
      __atomic_load_n(&c->batch_ns, __ATOMIC_RELAXED) < 500000 &&
      fence == __atomic_load_n(&c->hdr->want_fence, __ATOMIC_ACQUIRE)) {
    pthread_mutex_unlock(&c->retire_lock);
    r = wait_timeline(c, value, 160000);
    pthread_mutex_lock(&c->retire_lock);
    if (r == VK_SUCCESS) {
      record_batch_ns(c, now_ns() - submit_ns);
      __atomic_store_n(&c->submitted, value, __ATOMIC_RELEASE);
      __atomic_store_n(&c->completed, value, __ATOMIC_RELEASE);
      c->retired = value;
      pthread_mutex_unlock(&c->retire_lock);
      queries_finish(c, value);
      signal_fence(c, fence);
      return;
    }
  }

  if (fence) {
    while (c->fence_tail - c->fence_head >= 256 && !c->retire_stop)
      pthread_cond_wait(&c->retire_cond, &c->retire_lock);
    c->fences[c->fence_tail % 256].value = value;
    c->fences[c->fence_tail % 256].fence = fence;
    c->fence_tail++;
  }
  __atomic_store_n(&c->submitted, value, __ATOMIC_RELEASE);
  pthread_cond_broadcast(&c->retire_cond);
  pthread_mutex_unlock(&c->retire_lock);
}

static void commit(Channel *c, uint64_t fence)
{
  end_rendering(c);
  fence = MIME_MAX(fence, c->deferred_fence);
  c->deferred_fence = 0;
  if (!c->batch) {
    if (!fence)
      return;
    if (!c->timers) {
      pthread_mutex_lock(&c->retire_lock);
      if (c->retired == c->submitted && c->fence_head == c->fence_tail) {
        uint64_t done = c->submitted;
        pthread_mutex_unlock(&c->retire_lock);
        queries_finish(c, done);
        signal_fence(c, fence);
        return;
      }
      if (c->submitted > c->retired || c->fence_head != c->fence_tail) {
        while (c->fence_tail - c->fence_head >= 256 && !c->retire_stop)
          pthread_cond_wait(&c->retire_cond, &c->retire_lock);
        c->fences[c->fence_tail % 256].value = c->submitted;
        c->fences[c->fence_tail % 256].fence = fence;
        c->fence_tail++;
        pthread_cond_broadcast(&c->retire_cond);
        pthread_mutex_unlock(&c->retire_lock);
        return;
      }
      pthread_mutex_unlock(&c->retire_lock);
    }
  }

  Batch *b = batch(c);
  if (b->writes_guest) {
    VkPipelineStageFlags2 src_stage;
    VkAccessFlags2 src_access;
    write_src(c->writes ? c->writes : WRITE_ALL, &src_stage, &src_access);
    VkMemoryBarrier2 mb = {
      VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr,
      src_stage, src_access,
      VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT
    };
    VkDependencyInfo dep = {
      VK_STRUCTURE_TYPE_DEPENDENCY_INFO, nullptr, 0, 1, &mb
    };
    g_vk.fn.vkCmdPipelineBarrier2(b->cmd, &dep);
  }
  g_vk.fn.vkEndCommandBuffer(b->cmd);
  if (c->timers) {
    TimerBlock *t = c->timers;
    c->timers = nullptr;
    t->value = c->submitted + 1;
    pthread_mutex_lock(&c->query_lock);
    if (c->timer_tail)
      c->timer_tail->next = t;
    else
      c->timer_head = t;
    c->timer_tail = t;
    pthread_mutex_unlock(&c->query_lock);
  }
  submit_batch(c, b, fence);
}

/* signals guest fences as their batch timeline values complete. */
static void *retire_main(void *arg)
{
  Channel *c = arg;
  mime_set_thread_name("mime-gpu-retire");

  pthread_mutex_lock(&c->retire_lock);
  for (;;) {
    while (!c->retire_stop && c->retired == c->submitted &&
           c->fence_head == c->fence_tail)
      pthread_cond_wait(&c->retire_cond, &c->retire_lock);
    if (c->retire_stop && c->retired == c->submitted &&
        c->fence_head == c->fence_tail)
      break;

    uint64_t target = c->submitted;
    bool brief = false;
    if (c->fence_head != c->fence_tail) {
      uint32_t first = c->fence_head % 256;
      target = c->fences[first].value;
      brief = c->fences[first].fence <=
        __atomic_load_n(&c->hdr->want_fence, __ATOMIC_ACQUIRE);
    }
    bool need_wait = target > c->retired;
    pthread_mutex_unlock(&c->retire_lock);

    VkResult r = VK_SUCCESS;
    if (need_wait) {
      r = VK_TIMEOUT;
      if (brief && __atomic_load_n(&c->batch_ns, __ATOMIC_RELAXED) < 500000)
        r = wait_timeline(c, target, 100000);
      if (r == VK_TIMEOUT)
        r = wait_timeline(c, target, 100000000);
    }
    uint64_t value = 0;
    g_vk.fn.vkGetSemaphoreCounterValue(g_vk.device, c->timeline, &value);
    pthread_mutex_lock(&c->retire_lock);

    if (r == VK_ERROR_DEVICE_LOST) {
      lose(c, "device lost while waiting for the GPU timeline");
      signal_fence(c, UINT64_MAX >> 1);
      break;
    }

    /* A submission can complete before commit publishes its fence. */
    uint64_t retired = MIME_MIN(value, c->submitted);
    if (retired > c->retired) {
      uint64_t submit_ns = __atomic_load_n(&c->last_submit_ns, __ATOMIC_ACQUIRE);
      uint64_t now = now_ns();
      if (submit_ns && now >= submit_ns)
        record_batch_ns(c, now - submit_ns);
    }
    uint64_t done = __atomic_load_n(&c->completed, __ATOMIC_ACQUIRE);
    while (done < retired &&
           !__atomic_compare_exchange_n(&c->completed, &done, retired, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
      ;

    uint64_t signal = 0;
    while (c->fence_head != c->fence_tail &&
           c->fences[c->fence_head % 256].value <= retired) {
      signal = c->fences[c->fence_head % 256].fence;
      c->fence_head++;
    }
    pthread_cond_broadcast(&c->retire_cond);
    pthread_mutex_unlock(&c->retire_lock);
    queries_finish(c, retired);
    if (signal)
      signal_fence(c, signal);
    pthread_mutex_lock(&c->retire_lock);
    c->retired = retired;
  }
  pthread_mutex_unlock(&c->retire_lock);
  return nullptr;
}

/* ---------------------------------------------------------------- uniform ring */

/*
 * preserves uniform data from the oldest unfinished batch through the current head. a full ring waits for old
 * batches, or submits the current batch if it filled the ring alone. returns null if the batch changed, invalidating
 * the caller's prepared state.
 */
static void *ring_alloc_range(Channel *c, uint32_t bytes, uint32_t span,
                              uint32_t *offset, bool optional)
{
    uint32_t align = (uint32_t)g_props.limits.minUniformBufferOffsetAlignment;
    if (align < 16)
        align = 16;
    bytes = (bytes + align - 1) & ~(align - 1);
    if (span < bytes)
      span = bytes;
    for (;;) {
        Batch *oldest = nullptr;
        uint64_t done = __atomic_load_n(&c->completed, __ATOMIC_ACQUIRE);
        /* the oldest batch in flight, else the one being recorded. */
        for (int i = 0; i < MAX_BATCHES; i++) {
            Batch *b = &c->batches[i];
            if (b->value && b->value > done && (!oldest || b->value < oldest->value))
                oldest = b;
        }
        if (!oldest)
            oldest = c->batch;
        uint32_t head = c->ring_head, start = UINT32_MAX;
        if (!oldest) {
            start = head + span <= RING_BYTES ? head : 0;
        }
        else {
            uint32_t tail = oldest->ring_start;
            if (tail <= head) {
                if (head + span <= RING_BYTES)
                    start = head;
                else if (bytes < tail)
                    start = 0;
            }
            else if (head + bytes < tail && head + span <= RING_BYTES) {
                start = head;
            }
        }
        if (start != UINT32_MAX) {
            c->ring_head = start + bytes;
            *offset = start;
            return c->uniforms_map + start;
        }
        if (optional)
          return nullptr;
        if (oldest == c->batch) {
            commit(c, 0);
            return nullptr;
        }
        wait_value(c, oldest->value);
        recycle(c, oldest);
    }
}

static void *ring_alloc(Channel *c, uint32_t bytes, uint32_t *offset,
                        bool optional)
{
  return ring_alloc_range(c, bytes, bytes, offset, optional);
}

/* ---------------------------------------------------------------- textures */

static VkSemaphore surface_acquire(Channel *c, Surface *s);
static void use_surface(Channel *c, uint32_t id_, bool surface);

static Texture *texture_of(Channel *c, uint32_t id_, bool surface, bool depth)
{
    if (surface) {
        Surface *s = id_ < c->surfaces_cap ? &c->surfaces[id_] : nullptr;
        if (!s || !s->live)
            return nullptr;
        Texture *t = depth ? &s->depth : &s->color;
        return t->img && t->image ? t : nullptr;
    }
    Texture *t = id_ < c->textures_cap ? &c->textures[id_] : nullptr;
    return t && t->img && t->image ? t : nullptr;
}

static VkImageViewType view_type(uint32_t type)
{
    switch (type) {
    case TEXTURE_1D: return VK_IMAGE_VIEW_TYPE_1D;
    case TEXTURE_1D_ARRAY: return VK_IMAGE_VIEW_TYPE_1D_ARRAY;
    case TEXTURE_2D_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case TEXTURE_CUBE: return VK_IMAGE_VIEW_TYPE_CUBE;
    case TEXTURE_CUBE_ARRAY: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    case TEXTURE_3D: return VK_IMAGE_VIEW_TYPE_3D;
    default: return VK_IMAGE_VIEW_TYPE_2D;
    }
}

/* sampling uses the depth aspect of depth-stencil images, combining format and guest swizzles. */
static VkImageView sampled_view(Texture *t)
{
    VkComponentMapping base = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B,
                               VK_COMPONENT_SWIZZLE_A};
    if (t->mtl_format == 1)
        base = (VkComponentMapping){VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO,
                                    VK_COMPONENT_SWIZZLE_R};
    VkComponentSwizzle by[6] = {VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE, base.r, base.g, base.b, base.a};
    uint32_t sw = t->swizzle;
    VkComponentMapping m;
    VkComponentSwizzle *out[4] = {&m.r, &m.g, &m.b, &m.a};
    for (int i = 0; i < 4; i++) {
        uint8_t s = (uint8_t)(sw >> (8 * i));
        *out[i] = s < 6 ? by[s] : component(s);
    }
    VkImageAspectFlags aspect = t->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : t->aspect;
    /* a view in another format than the image's may not support storage, which sampling does not need. */
    VkImageViewUsageCreateInfo usage = {VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, nullptr, VK_IMAGE_USAGE_SAMPLED_BIT};
    VkImageViewCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .pNext = &usage,
        .image = t->image,
        .viewType = t->view_type,
        .format = t->format,
        .components = m,
        .subresourceRange = {aspect, t->base_level, t->is_view ? t->levels : VK_REMAINING_MIP_LEVELS, t->base_layer,
                             t->is_view ? t->layers : VK_REMAINING_ARRAY_LAYERS},
    };
    VkImageView view = VK_NULL_HANDLE;
    g_vk.fn.vkCreateImageView(g_vk.device, &info, nullptr, &view);
    return view;
}

/* single-level, single-slice view for passes and blits. */
static VkImageView attachment_view(Texture *t, uint32_t level, uint32_t slice)
{
    uint32_t key = level << 16 | slice;
    for (uint32_t i = 0; i < t->view_count; i++)
        if (t->views[i].key == key)
            return t->views[i].view;
    bool layered3d = t->type == TEXTURE_3D;
    VkImageViewUsageCreateInfo usage = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
      .usage = (t->aspect & VK_IMAGE_ASPECT_COLOR_BIT) ?
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT :
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
    };
    VkImageViewCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .pNext = &usage,
        .image = t->image,
        .viewType = t->type == TEXTURE_1D || t->type == TEXTURE_1D_ARRAY ? VK_IMAGE_VIEW_TYPE_1D
                                                                        : VK_IMAGE_VIEW_TYPE_2D,
        .format = t->format,
        .subresourceRange = {t->aspect, t->base_level + level, 1, t->base_layer + slice, 1},
    };
    VkImageView view = VK_NULL_HANDLE;
    if (layered3d) {
        /* a slice of a 3d texture renders through a 2d array view of it. */
        info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        info.subresourceRange.baseArrayLayer = slice;
    }
    if (g_vk.fn.vkCreateImageView(g_vk.device, &info, nullptr, &view) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    t->views = realloc(t->views, (t->view_count + 1) * sizeof(View));
    t->views[t->view_count++] = (View){key, view};
    return view;
}

/* a view of one level for image load and store: all layers when layered, else the one layer as a 2d image. */
static VkImageView storage_view(Texture *t, uint32_t level, uint32_t layer, bool layered)
{
    if (!(t->aspect & VK_IMAGE_ASPECT_COLOR_BIT) || level >= t->levels ||
        !t->img || !t->img->has_storage)
        return VK_NULL_HANDLE;
    bool single = !layered && (t->type == TEXTURE_2D_ARRAY || t->type == TEXTURE_CUBE || t->type == TEXTURE_CUBE_ARRAY);
    if (single && layer >= t->layers)
        return VK_NULL_HANDLE;
    uint32_t key = 0x80000000u | (layered || !single ? 0x40000000u : 0) | (level & 0xFF) << 16 | (single ? layer & 0xFFFF : 0);
    for (uint32_t i = 0; i < t->view_count; i++)
        if (t->views[i].key == key)
            return t->views[i].view;
    VkImageViewType type = single ? VK_IMAGE_VIEW_TYPE_2D
                           : t->type == TEXTURE_CUBE || t->type == TEXTURE_CUBE_ARRAY ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                                                                     : t->view_type;
    VkFormat view_format = t->format;
    VkFormatProperties props;
    g_vk.fn.vkGetPhysicalDeviceFormatProperties(g_vk.physical_device, view_format, &props);
    if (!(props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
        VkFormat twin = srgb_twin(view_format);
        if (twin != VK_FORMAT_UNDEFINED) {
            g_vk.fn.vkGetPhysicalDeviceFormatProperties(g_vk.physical_device, twin, &props);
            if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)
                view_format = twin;
            else
                return VK_NULL_HANDLE;
        } else {
            return VK_NULL_HANDLE;
        }
    }
    VkImageViewUsageCreateInfo usage = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
      .usage = VK_IMAGE_USAGE_STORAGE_BIT |
               (t->mip_storage ? VK_IMAGE_USAGE_SAMPLED_BIT : 0)
    };
    VkImageViewCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .pNext = &usage,
        .image = t->image,
        .viewType = type,
        .format = view_format,
        .subresourceRange = {t->aspect, t->base_level + level, 1, t->base_layer + (single ? layer : 0),
                             single ? 1 : (t->is_view ? t->layers : VK_REMAINING_ARRAY_LAYERS)},
    };
    VkImageView view = VK_NULL_HANDLE;
    if (g_vk.fn.vkCreateImageView(g_vk.device, &info, nullptr, &view) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    t->views = realloc(t->views, (t->view_count + 1) * sizeof(View));
    t->views[t->view_count++] = (View){key, view};
    return view;
}

static void texture_free(Channel *c, Texture *t)
{
    ImageState *img = t->img;
    bool drop_image = false;
    if (img && --img->refs == 0)
      drop_image = true;
    if (c) {
        for (uint32_t i = 0; i < t->view_count; i++)
            defer(c, (Garbage){.view = t->views[i].view});
        if (t->sampled)
            defer(c, (Garbage){.view = t->sampled});
        if (t->buffer_view)
            defer(c, (Garbage){.buffer_view = t->buffer_view});
        if (drop_image && img->image)
            defer(c, (Garbage){.image = img->image, .mem = img->mem});
    }
    else {
        for (uint32_t i = 0; i < t->view_count; i++)
            g_vk.fn.vkDestroyImageView(g_vk.device, t->views[i].view, nullptr);
        if (t->sampled)
            g_vk.fn.vkDestroyImageView(g_vk.device, t->sampled, nullptr);
        if (t->buffer_view)
            g_vk.fn.vkDestroyBufferView(g_vk.device, t->buffer_view, nullptr);
        if (drop_image && img->image) {
            g_vk.fn.vkDestroyImage(g_vk.device, img->image, nullptr);
            release_alloc(&img->mem);
        }
    }
    if (drop_image)
      free(img);
    free(t->views);
    memset(t, 0, sizeof(*t));
}

static bool image_alloc(uint32_t type, VkFormat format,
                        VkImageAspectFlags aspect, uint32_t w, uint32_t h,
                        uint32_t depth, uint32_t levels, uint32_t layers,
                        uint32_t samples, bool target, bool surface,
                        bool storage, bool any_format, VkImage *out_image,
                        Alloc *out_mem, bool *out_storage)
{
  VkFormatProperties props;
  g_vk.fn.vkGetPhysicalDeviceFormatProperties(
    g_vk.physical_device, format, &props
  );
  VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT |
                            VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  bool extended_usage = false;
  bool got_storage = false;
  if (storage && g_storage && samples == 1 && !surface &&
      (aspect & VK_IMAGE_ASPECT_COLOR_BIT)) {
    if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) {
      usage |= VK_IMAGE_USAGE_STORAGE_BIT;
      got_storage = true;
    }
    else if (!is_compressed(format)) {
      VkFormat twin = srgb_twin(format);
      bool twin_storage = false;
      if (twin != VK_FORMAT_UNDEFINED) {
        VkFormatProperties twin_props;
        g_vk.fn.vkGetPhysicalDeviceFormatProperties(
          g_vk.physical_device, twin, &twin_props
        );
        twin_storage = (twin_props.optimalTilingFeatures &
                        VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
      }
      if (any_format || twin_storage) {
        usage |= VK_IMAGE_USAGE_STORAGE_BIT;
        extended_usage = true;
        got_storage = true;
      }
    }
  }
  if (target || samples > 1) {
    if (aspect & VK_IMAGE_ASPECT_COLOR_BIT) {
      if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)
        usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
    else if (props.optimalTilingFeatures &
             VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
      usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    }
  }

  VkFormat view_formats[2] = {format, VK_FORMAT_UNDEFINED};
  VkImageFormatListCreateInfo list_info = {
    .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
    .viewFormatCount = 2,
    .pViewFormats = view_formats
  };
  VkImageCreateFlags flags = 0;
  const void *pnext = nullptr;
  if (type == TEXTURE_CUBE || type == TEXTURE_CUBE_ARRAY ||
      (type == TEXTURE_2D_ARRAY && layers >= 6 && w == h && samples == 1))
    flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
  if (type == TEXTURE_3D && (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
    flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
  if (!surface && (aspect & VK_IMAGE_ASPECT_COLOR_BIT)) {
    if (any_format) {
      flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    }
    else {
      VkFormat twin = srgb_twin(format);
      if (twin != VK_FORMAT_UNDEFINED) {
        VkFormatProperties twin_props;
        g_vk.fn.vkGetPhysicalDeviceFormatProperties(
          g_vk.physical_device, twin, &twin_props
        );
        if (extended_usage ||
            (twin_props.optimalTilingFeatures &
             VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
          view_formats[1] = twin;
          flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
          pnext = &list_info;
        }
      }
    }
  }
  if (extended_usage)
    flags |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;

  VkImageCreateInfo info = {
    .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
    .pNext = pnext,
    .flags = flags,
    .imageType = type == TEXTURE_3D ? VK_IMAGE_TYPE_3D :
                 type == TEXTURE_1D || type == TEXTURE_1D_ARRAY ?
                   VK_IMAGE_TYPE_1D : VK_IMAGE_TYPE_2D,
    .format = format,
    .extent = {w, h, depth},
    .mipLevels = levels,
    .arrayLayers = layers,
    .samples = (VkSampleCountFlagBits)samples,
    .tiling = VK_IMAGE_TILING_OPTIMAL,
    .usage = usage,
    .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
  };
  VkImage image = VK_NULL_HANDLE;
  if (g_vk.fn.vkCreateImage(g_vk.device, &info, nullptr, &image) != VK_SUCCESS)
    return false;

  VkMemoryRequirements req;
  Alloc mem = {};
  g_vk.fn.vkGetImageMemoryRequirements(g_vk.device, image, &req);
  if (!allocate(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &mem) ||
      g_vk.fn.vkBindImageMemory(g_vk.device, image, mem.memory, mem.offset) !=
        VK_SUCCESS) {
    g_vk.fn.vkDestroyImage(g_vk.device, image, nullptr);
    release_alloc(&mem);
    return false;
  }
  *out_image = image;
  *out_mem = mem;
  if (out_storage)
    *out_storage = got_storage;
  return true;
}

static bool texture_make_ex(Texture *t, uint32_t type, uint32_t mtl_format,
                            uint32_t w, uint32_t h, uint32_t depth,
                            uint32_t levels, uint32_t samples, bool target,
                            bool surface)
{
  VkFormat format = pixel_format(mtl_format);
  if (!format)
    return false;
  memset(t, 0, sizeof(*t));
  t->format = format;
  t->aspect = format_aspects(format);
  t->mtl_format = mtl_format;
  t->type = type;
  t->width = w ? w : 1;
  t->height = type == TEXTURE_1D || type == TEXTURE_1D_ARRAY ? 1 : h ? h : 1;
  t->depth = type == TEXTURE_3D ? (depth ? depth : 1) : 1;
  t->layers = type == TEXTURE_CUBE ? 6 :
              type == TEXTURE_CUBE_ARRAY || type == TEXTURE_2D_ARRAY ||
              type == TEXTURE_1D_ARRAY ? (depth ? depth : 1) : 1;
  t->levels = levels ? levels : 1;
  t->samples = samples ? samples : 1;
  t->view_type = view_type(type);

  ImageState *img = calloc(1, sizeof(*img));
  if (!img)
    return false;
  if (!image_alloc(type, format, t->aspect, t->width, t->height, t->depth,
                   t->levels, t->layers, t->samples, target, surface, false,
                   false, &img->image, &img->mem, &img->has_storage)) {
    free(img);
    return false;
  }
  img->refs = 1;
  img->layout = VK_IMAGE_LAYOUT_UNDEFINED;
  img->format = format;
  img->width = t->width;
  img->height = t->height;
  img->depth = t->depth;
  img->levels = t->levels;
  img->layers = t->layers;
  img->samples = t->samples;
  img->type = type;
  img->aspect = t->aspect;
  img->target = target;
  img->surface = surface;
  t->img = img;
  t->image = img->image;
  return true;
}

static bool texture_make(Texture *t, uint32_t type, uint32_t mtl_format,
                         uint32_t w, uint32_t h, uint32_t depth,
                         uint32_t levels, uint32_t samples, bool target)
{
  return texture_make_ex(t, type, mtl_format, w, h, depth, levels, samples,
                         target, false);
}

static uint32_t copy_layers(uint32_t type, uint32_t count);

static bool texture_upgrade(Channel *c, Texture *t, bool need_storage,
                            bool need_any_format)
{
  if (!t || !t->img || t->img->surface)
    return false;
  ImageState *img = t->img;
  bool want_storage = img->has_storage || need_storage;
  bool want_any = img->any_format || need_any_format;
  if (want_storage == img->has_storage && want_any == img->any_format)
    return true;

  VkImage new_image = VK_NULL_HANDLE;
  Alloc new_mem = {};
  bool got_storage = false;
  if (!image_alloc(img->type, img->format, img->aspect, img->width,
                   img->height, img->depth, img->levels, img->layers,
                   img->samples, img->target, false, want_storage, want_any,
                   &new_image, &new_mem, &got_storage))
    return false;
  if (need_storage && !got_storage) {
    g_vk.fn.vkDestroyImage(g_vk.device, new_image, nullptr);
    release_alloc(&new_mem);
    return false;
  }

  VkImage old_image = img->image;
  Alloc old_mem = img->mem;
  if (img->layout != VK_IMAGE_LAYOUT_UNDEFINED) {
    end_rendering(c);
    transition_image(c, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                     VK_ACCESS_2_TRANSFER_READ_BIT, false);
    VkImageMemoryBarrier2 b = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
      .srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
      .srcAccessMask = 0,
      .dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
      .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = new_image,
      .subresourceRange = {
        img->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS
      }
    };
    VkDependencyInfo dep = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .imageMemoryBarrierCount = 1,
      .pImageMemoryBarriers = &b
    };
    VkCommandBuffer cb = cbuf(c);
    g_vk.fn.vkCmdPipelineBarrier2(cb, &dep);
    c->batch->had_layout_transition = true;
    for (uint32_t level = 0; level < img->levels; level++) {
      uint32_t lw = MIME_MAX(img->width >> level, 1u);
      uint32_t lh = img->type == TEXTURE_1D || img->type == TEXTURE_1D_ARRAY ?
                      1u : MIME_MAX(img->height >> level, 1u);
      uint32_t ld = img->type == TEXTURE_3D ?
                      MIME_MAX(img->depth >> level, 1u) : 1u;
      for (uint32_t i = 0; i < img->layers;) {
        uint32_t count = copy_layers(img->type, img->layers - i);
        VkImageCopy region = {
          {img->aspect, level, i, count}, {0, 0, 0},
          {img->aspect, level, i, count}, {0, 0, 0},
          {lw, lh, ld}
        };
        g_vk.fn.vkCmdCopyImage(cb, old_image,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, new_image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                               &region);
        i += count;
      }
    }
    img->layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    img->write_stage = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    img->write_access = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    img->read_stages = 0;
    c->writes |= WRITE_TRANSFER;
  }

  defer(c, (Garbage){.image = old_image, .mem = old_mem});
  img->image = new_image;
  img->mem = new_mem;
  img->has_storage = got_storage;
  img->any_format = want_any;

  VkFormatProperties props;
  g_vk.fn.vkGetPhysicalDeviceFormatProperties(
    g_vk.physical_device, img->format, &props
  );
  bool mip_ok = got_storage && img->type == TEXTURE_2D &&
                img->format == VK_FORMAT_R8G8B8A8_UNORM &&
                (props.optimalTilingFeatures &
                 VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
  for (uint32_t i = 0; i < c->textures_cap; i++) {
    Texture *tex = &c->textures[i];
    if (tex->img != img)
      continue;
    for (uint32_t k = 0; k < tex->view_count; k++)
      defer(c, (Garbage){.view = tex->views[k].view});
    free(tex->views);
    tex->views = nullptr;
    tex->view_count = 0;
    if (tex->sampled)
      defer(c, (Garbage){.view = tex->sampled});
    tex->image = new_image;
    tex->mip_storage = mip_ok && !tex->is_view;
    tex->sampled = sampled_view(tex);
  }
  c->st.dirty |= DIRTY_TEXTURES | DIRTY_SET;
  return true;
}

static void texture_swizzle(Channel *c, uint32_t id_, uint32_t swizzle)
{
    if (id_ >= c->textures_cap || !c->textures[id_].image)
        return;
    Texture *t = &c->textures[id_];
    if (t->sampled)
        defer(c, (Garbage){.view = t->sampled});
    t->swizzle = swizzle;
    t->sampled = sampled_view(t);
    c->st.dirty |= DIRTY_TEXTURES;
}

static bool in_pass(Channel *c, uint32_t id_, bool surface);

static void texture_create(Channel *c, const MimeGpuTextureCreate *t)
{
    if (in_pass(c, t->id, false))
        end_rendering(c);
    Texture *x = SLOT(c, textures, t->id);
    texture_free(c, x);
    if (!texture_make(x, t->type, t->format, t->width, t->height, t->depth, t->levels, t->samples,
                      (t->usage & MIME_GPU_USAGE_TARGET) != 0)) {
        mime_warn("gpu: texture %u (%ux%u format %u) failed", t->id, t->width, t->height, t->format);
        return;
    }
    x->swizzle = t->swizzle;
    x->sampled = sampled_view(x);
    c->st.dirty |= DIRTY_TEXTURES;
}

/* a texture id that reads texels from the heap. */
static void texture_buffer_create(Channel *c, const MimeGpuTextureBuffer *t)
{
    Texture *x = SLOT(c, textures, t->id);
    texture_free(c, x);
    VkFormat format = pixel_format(t->format);
    uint64_t off, size = t->size;
    VkBuffer buf = format ? heap(c, &t->mem, size, &off) : VK_NULL_HANDLE;
    if (!buf || !size) {
        mime_warn("gpu: texture buffer %u (format %u) has no memory", t->id, t->format);
        return;
    }
    VkBufferViewCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, nullptr, 0, buf, format, off, size};
    if (g_vk.fn.vkCreateBufferView(g_vk.device, &info, nullptr, &x->buffer_view) != VK_SUCCESS) {
        x->buffer_view = VK_NULL_HANDLE;
        return;
    }
    x->format = format;
    x->mtl_format = t->format;
    c->st.dirty |= DIRTY_TEXTURES | DIRTY_SET;
}

/* a texture id that reads part of the storage of another one. the image lives until the last of them is gone. */
static void texture_view_create(Channel *c, const MimeGpuTextureView *v)
{
    Texture *src = texture_of(c, v->source, false, false);
    VkFormat format = pixel_format(v->format);
    if (!src || !format || v->id == v->source)
        return;
    Texture *x = SLOT(c, textures, v->id);
    src = &c->textures[v->source];
    if (in_pass(c, v->id, false))
        end_rendering(c);
    texture_free(c, x);
    if (format != src->img->format && format != srgb_twin(src->img->format) &&
        !src->img->any_format) {
      end_rendering(c);
      if (!texture_upgrade(c, src, false, true))
        return;
    }
    memset(x, 0, sizeof(*x));
    x->img = src->img;
    x->img->refs++;
    x->image = src->img->image;
    x->format = format;
    x->aspect = format_aspects(format);
    x->mtl_format = v->format;
    x->type = v->type;
    x->view_type = view_type(v->type);
    x->base_level = src->base_level + v->min_level;
    x->base_layer = src->base_layer + v->min_layer;
    x->levels = v->levels ? v->levels : 1;
    x->layers = v->layers ? v->layers : 1;
    x->width = (src->width >> v->min_level) ? src->width >> v->min_level : 1;
    x->height = (src->height >> v->min_level) ? src->height >> v->min_level : 1;
    x->depth = (src->depth >> v->min_level) ? src->depth >> v->min_level : 1;
    x->samples = src->samples;
    x->swizzle = v->swizzle;
    x->is_view = true;
    x->sampled = sampled_view(x);
    c->st.dirty |= DIRTY_TEXTURES | DIRTY_SET;
}

static bool storage_scratch(Channel *c, VkDeviceSize bytes);

static void resolve_ranges(Channel *c, const MimeGpuBufferRange *range)
{
  end_rendering(c);
  barrier(c);
  VkCommandBuffer cb = cbuf(c);
  uint32_t count = c->pixel_count ? c->pixel_count : c->resident;
  bool read = range && range->cmd.op == MIME_GPU_READ_STORAGE;
  for (uint32_t i = 0; i < count; i++) {
    const CachedRange *p = &c->ranges[i];
    VkBufferCopy copy = {p->start, p->src.offset, p->size};
    if (read) {
      if (range->mem.block != p->src.block)
        continue;
      uint64_t begin = MIME_MAX(p->src.offset, range->mem.offset);
      uint64_t end = MIME_MIN(p->src.offset + p->size,
                              range->mem.offset + range->size);
      if (end <= begin)
        continue;
      copy.srcOffset += begin - p->src.offset;
      copy.dstOffset = begin;
      copy.size = end - begin;
    }
    else if (range && range->mem.block == p->src.block &&
             range->mem.offset <= p->src.offset &&
             p->src.offset + p->size - range->mem.offset <= range->size) {
      continue;
    }

    VkBuffer dst = c->blocks[p->src.block];
    g_vk.fn.vkCmdCopyBuffer(cb, c->scratch, dst, 1, &copy);
    c->batch->writes_guest = true;
    c->writes |= WRITE_TRANSFER;
  }
  if (read)
    return;
  if (c->resident)
    c->st.dirty |= DIRTY_SET;
  c->resident = c->pixel_count = c->bound_slots = 0;
}

static void resolve_scratch(Channel *c)
{
  resolve_ranges(c, nullptr);
}

/* Pixel transfers and compute share the same bounded scratch allocation.
 * Only a complete replacement can reuse a range without writing it back. */
static bool local_pixels(Channel *c, const MimeGpuMem *mem, uint64_t bytes,
                         bool store, uint64_t *offset)
{
  uint64_t start = 0;
  for (uint32_t i = 0; i < c->pixel_count; i++) {
    const CachedRange *p = &c->ranges[i];
    start = (p->start + p->size + 15) & ~15ull;
    if (p->src.block != mem->block ||
        p->src.offset + p->size <= mem->offset ||
        mem->offset + bytes <= p->src.offset)
      continue;
    if (p->src.offset == mem->offset && p->size == bytes) {
      *offset = p->start;
      return true;
    }
    resolve_scratch(c);
    break;
  }
  if (!store)
    return false;
  if (c->resident)
    resolve_scratch(c);
  if (c->pixel_count && (c->pixel_count == PIXEL_SLOTS ||
                         start + bytes > c->scratch_size))
    resolve_scratch(c);
  if (!c->pixel_count) {
    start = 0;
    uint64_t size = MIME_MIN(bytes * PIXEL_SLOTS, g_wave4_formats ? LARGE_BYTES : MIME_GPU_MAX_BLOCK_SIZE);
    if (!storage_scratch(c, size))
      return false;
  }
  c->ranges[c->pixel_count++] = (CachedRange){*mem, start, bytes};
  *offset = start;
  return true;
}

static void texture_copy(Channel *c, const MimeGpuTextureCopy *t, bool upload)
{
    uint32_t kind = t->surface & 0xFF;
    Texture *tex = texture_of(c, t->id, kind != MIME_GPU_COPY_TEXTURE, kind == MIME_GPU_COPY_SURFACE_DEPTH);
    if (!t->row_bytes || !t->height || (!t->image_bytes && t->row_bytes > UINT32_MAX / t->height))
        return;
    uint32_t image = t->image_bytes ? t->image_bytes : t->row_bytes * t->height;
    uint64_t bytes = (uint64_t)image * (t->depth ? t->depth : 1);
    uint64_t off;
    VkBuffer buf = heap(c, &t->mem, bytes, &off);
    if (!tex || !buf || !t->width || !t->height || t->level >= tex->levels)
        return;
    end_rendering(c);
    use_surface(c, t->id, kind == MIME_GPU_COPY_SURFACE);
    VkImageAspectFlags aspect = tex->aspect;
    if ((aspect & VK_IMAGE_ASPECT_DEPTH_BIT) && (aspect & VK_IMAGE_ASPECT_STENCIL_BIT))
        aspect = (t->surface & MIME_GPU_COPY_STENCIL) ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    if (tex->samples > 1)
        return;
    uint32_t texel = texel_bytes(tex->format, aspect);
    bool compressed = is_compressed(tex->format);
    uint32_t unit = compressed ? 4 : 1;
    if (g_wave4_formats && (t->row_bytes % texel || image % t->row_bytes ||
        t->row_bytes / texel > UINT32_MAX / unit || image / t->row_bytes > UINT32_MAX / unit ||
        t->row_bytes / texel * unit < t->width || image / t->row_bytes * unit < t->height))
        return;
    uint32_t row_texels = t->row_bytes / texel * unit;
    uint32_t rows = t->row_bytes ? image / t->row_bytes * (compressed ? 4 : 1) : 0;
    bool layered = tex->type != TEXTURE_3D;
    uint32_t height = tex->type == TEXTURE_1D || tex->type == TEXTURE_1D_ARRAY ? 1 : t->height;
    uint32_t slice = t->slice;
    bool store = !upload && (t->surface & MIME_GPU_COPY_LOCAL) &&
                 !(bytes & 3) && !(off & 3) && bytes &&
                 bytes <= (g_wave4_formats ? LARGE_BYTES : MIME_GPU_MAX_BLOCK_SIZE);
    if (!upload && !store && (c->pixel_count || c->resident))
      resolve_scratch(c);
    bool local = (store || (upload && c->pixel_count)) &&
                 local_pixels(c, &t->mem, bytes, store, &off);
    if (local)
      buf = c->scratch;
    barrier(c);
    ImageState *img = tex->img;
    if (upload) {
      bool whole = img->levels == 1 && img->layers == 1 && img->depth == 1 &&
                   !t->x && !t->y && !t->z && t->width == img->width &&
                   height == img->height && aspect == img->aspect;
      transition_image(c, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                       VK_ACCESS_2_TRANSFER_WRITE_BIT, whole);
    }
    else {
      transition_image(c, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                       VK_ACCESS_2_TRANSFER_READ_BIT, false);
    }
    VkBufferImageCopy region = {
        .bufferOffset = off,
        .bufferRowLength = row_texels,
        .bufferImageHeight = rows,
        .imageSubresource = {aspect, tex->base_level + t->level, tex->base_layer + (layered ? slice : 0),
                             layered ? (t->depth > 1 ? t->depth : 1) : 1},
        .imageOffset = {(int32_t)t->x, height == 1 && tex->height == 1 ? 0 : (int32_t)t->y, layered ? 0 : (int32_t)(t->z + t->slice)},
        .imageExtent = {t->width, height, layered ? 1 : (t->depth ? t->depth : 1)},
    };
    if (upload) {
      g_vk.fn.vkCmdCopyBufferToImage(cbuf(c), buf, tex->image,
                                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                                     &region);
      img->write_stage = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
      img->write_access = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      img->read_stages = 0;
    }
    else {
      g_vk.fn.vkCmdCopyImageToBuffer(cbuf(c), tex->image,
                                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf,
                                     1, &region);
      if (!local)
        c->batch->writes_guest = true;
    }
    c->writes |= WRITE_TRANSFER;
}

/* ---------------------------------------------------------------- programs */

typedef struct CompileJob {
    struct CompileJob *next;
    Channel *c;
    Program *p;
    char *vs, *fs, *bindings;
    size_t vs_len, fs_len, bindings_len;
    char *extra[MIME_SHADER_EXTRAS];
    char *feedback, *fragment;
    size_t feedback_len, fragment_len;
    bool feedback_separate;
    bool compute;
    MimeGpuMem result;
    uint32_t capacity;
} CompileJob;

static pthread_mutex_t g_compile_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_compile_cond = PTHREAD_COND_INITIALIZER;
static CompileJob *g_compile_first, *g_compile_last;
static int g_compilers;

static void append_program_error(MimeShaderResult *result, const char *message)
{
    MimeGpuProgramInfo *info = (MimeGpuProgramInfo *)result->info;
    size_t length = strlen(message), old_length = info->log_bytes;
    uint64_t bytes = ((uint64_t)result->info_size + old_length + length + 2 + 7) & ~7ull;
    if (bytes > UINT32_MAX)
        return;
    size_t size = (size_t)bytes;
    uint8_t *data = realloc(result->info, size);
    if (!data)
        return;
    result->info = data;
    info = (MimeGpuProgramInfo *)data;
    uint32_t offset = result->info_size;
    memcpy(data + offset, data + info->log_offset, old_length);
    memcpy(data + offset + old_length, message, length);
    data[offset + old_length + length] = '\n';
    memset(data + offset + old_length + length + 1, 0, size - offset - old_length - length - 1);
    info->log_offset = offset;
    info->log_bytes = (uint32_t)(old_length + length + 1);
    info->size = result->info_size = (uint32_t)size;
}

static void draw_uniform_module(Program *p, const MimeShaderResult *r)
{
  if (!g_draw_uniforms || p->max_draws < MIN_UNIFORM_DRAWS ||
      p->compute || p->has_tess || p->has_geometry)
    return;

  uint32_t bytes = 0, stages = 0;
  for (uint32_t i = 0; i < r->binding_count; i++) {
    const MimeShaderBinding *m = &r->bindings[i];
    if (m->kind == MIME_SHADER_UNIFORMS) {
      bytes = m->bytes;
      stages = m->stages;
    }
    else if (m->kind != MIME_SHADER_TEXTURE && m->kind != MIME_SHADER_BLOCK)
      return;
  }
  if (!bytes || bytes > UNIFORM_TABLE_BYTES / MIN_UNIFORM_DRAWS)
    return;

  bool fragment = stages & MIME_SHADER_BIT_FRAGMENT;
  /* Leave half the interface available for built-ins. */
  if (fragment && r->draw_location >=
      MIME_MIN(g_props.limits.maxVertexOutputComponents,
               g_props.limits.maxFragmentInputComponents) / 8)
    return;

  /* A dvec3 or dvec4 needs 32-byte alignment even in an array. */
  uint32_t stride = (bytes + 31) & ~31u;
  uint32_t slots = MIME_MIN(p->max_draws, UNIFORM_TABLE_BYTES / stride);
  /* The vertex module enables grouping only after both stages succeed. */
  for (int stage = fragment ? 1 : 0; stage >= 0; stage--) {
    size_t words;
    uint32_t *code = mime_shader_draw_uniforms(r, stage, stages, stride,
                                               slots, &words);
    if (!code)
      return;

    VkShaderModuleCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = words * sizeof(*code),
      .pCode = code
    };
    VkShaderModule module;
    VkResult result = g_vk.fn.vkCreateShaderModule(g_vk.device, &info,
                                                    nullptr, &module);
    free(code);
    if (result != VK_SUCCESS)
      return;
    p->draw_module[stage] = module;
  }
  p->draw_stride = stride;
  p->draw_slots = slots;
}

static bool program_objects(Program *p, MimeShaderResult *r)
{
    for (int s = 0; s < (p->compute ? 1 : MIME_GPU_STAGES); s++) {
        VkShaderModuleCreateInfo info = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, r->spirv_words[s] * 4,
                                         r->spirv[s]};
        if (g_vk.fn.vkCreateShaderModule(g_vk.device, &info, nullptr, &p->module[s]) != VK_SUCCESS)
            return false;
    }
    for (int x = 0; x < MIME_SHADER_EXTRAS; x++) {
        if (!r->spirv_extra[x])
            continue;
        VkShaderModuleCreateInfo info = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0,
                                         r->extra_words[x] * 4, r->spirv_extra[x]};
        if (g_vk.fn.vkCreateShaderModule(g_vk.device, &info, nullptr, &p->extra[x]) != VK_SUCCESS)
            return false;
    }
    p->has_tess = p->extra[MIME_SHADER_CONTROL] && p->extra[MIME_SHADER_EVALUATION];
    p->has_geometry = p->extra[MIME_SHADER_GEOMETRY] != VK_NULL_HANDLE;
    /* Named blocks follow the optional loose uniforms in binding order. */
    const MimeGpuProgramInfo *info = (const MimeGpuProgramInfo *)r->info;
    uint32_t limit = g_props.limits.maxDescriptorSetUniformBuffersDynamic;
    if (limit && info->uniform_bytes)
      limit--;
    p->dynamic_blocks = MIME_MIN(info->block_count, limit);
    VkDescriptorSetLayoutBinding *b = calloc(r->binding_count ? r->binding_count : 1, sizeof(*b));
    if (!b)
        return false;
    for (uint32_t i = 0; i < r->binding_count; i++) {
        const MimeShaderBinding *m = &r->bindings[i];
        b[i].binding = m->binding;
        b[i].descriptorCount = m->count;
        b[i].descriptorType = m->kind == MIME_SHADER_UNIFORMS ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
                              : m->kind == MIME_SHADER_BLOCK  ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                              : m->kind == MIME_SHADER_STORAGE || m->kind == MIME_SHADER_COUNTER
                                  ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                              : m->kind == MIME_SHADER_IMAGE
                                  ? (is_image_buffer(m->gl_type) ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER
                                                                 : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
                              : m->kind == MIME_SHADER_TEXEL ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER
                                                             : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        if (b[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
            b[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)
          p->writes_guest = true;
        if (b[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
          p->writes_images = true;
        if (m->kind == MIME_SHADER_BLOCK && m->binding <= p->dynamic_blocks)
          b[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        b[i].stageFlags = p->compute ? VK_SHADER_STAGE_COMPUTE_BIT
                          : ((m->stages & MIME_SHADER_BIT_VERTEX) ? VK_SHADER_STAGE_VERTEX_BIT : 0) |
                              ((m->stages & MIME_SHADER_BIT_FRAGMENT) ? VK_SHADER_STAGE_FRAGMENT_BIT : 0) |
                          ((m->stages & MIME_SHADER_BIT_CONTROL) ? VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT : 0) |
                          ((m->stages & MIME_SHADER_BIT_EVALUATION) ? VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT : 0) |
                          ((m->stages & MIME_SHADER_BIT_GEOMETRY) ? VK_SHADER_STAGE_GEOMETRY_BIT : 0);
        if (m->kind == MIME_SHADER_UNIFORMS)
          p->uniform_size = m->bytes ? (m->bytes + 15) & ~15u : 16;
    }
    VkDescriptorSetLayoutCreateInfo set = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
                                           r->binding_count, b};
    VkResult res = g_vk.fn.vkCreateDescriptorSetLayout(g_vk.device, &set, nullptr, &p->set_layout);
    free(b);
    if (res != VK_SUCCESS)
        return false;
    VkPushConstantRange pc_range = {p->clip_stage, 0, sizeof(uint32_t)};
    VkPipelineLayoutCreateInfo layout = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &p->set_layout,
                                         p->uses_clip_mask ? 1u : 0u, p->uses_clip_mask ? &pc_range : nullptr};
    if (g_vk.fn.vkCreatePipelineLayout(g_vk.device, &layout, nullptr, &p->layout) != VK_SUCCESS)
        return false;
    /* A multi-draw changes the draw ID observed by the vertex shader. */
    p->max_draws = r->draw_parameters ? 0 : g_multi_draw;
    draw_uniform_module(p, r);
    if (p->compute &&
        g_props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
      uint32_t storage = 0;
      for (uint32_t i = 0; i < r->binding_count; i++) {
        const MimeShaderBinding *m = &r->bindings[i];
        if (m->kind == MIME_SHADER_STORAGE && m->count == 1 &&
            m->slot < MIME_GPU_MAX_STORAGE_BLOCKS) {
          storage |= 1u << m->slot;
        }
        else if (m->kind != MIME_SHADER_UNIFORMS) {
          storage = 0;
          break;
        }
      }

      if (storage) {
        p->local_slots = storage;
        const uint32_t *n = info->local_size;
        p->local_threads = n[0] * n[1] * n[2];
      }
    }
    p->bindings = r->bindings;
    p->binding_count = r->binding_count;
    r->bindings = nullptr;
    if (p->compute) {
        VkPipelineRobustnessCreateInfoEXT robust_info = {
          .sType = VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT,
          .storageBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
          .uniformBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
          .vertexInputs = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
          .images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DISABLED_EXT
        };
        VkComputePipelineCreateInfo ci = {
          .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
          .pNext = g_pipeline_robustness ? &robust_info : nullptr,
          .stage = {
            VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
            VK_SHADER_STAGE_COMPUTE_BIT, p->module[0], "main"
          },
          .layout = p->layout
        };
        if (g_vk.fn.vkCreateComputePipelines(g_vk.device, g_cache, 1, &ci, nullptr, &p->compute_pipeline) != VK_SUCCESS)
            return false;
        pipeline_cache_built();
    }
    return true;
}

/* appends the stage fields the host found to the info the guest reads, after the data it has. */
static bool append_stage_info(MimeShaderResult *r, const MimeGpuStageInfo *stage, const SpirvFeedback *fb)
{
    MimeGpuProgramInfo *info = (MimeGpuProgramInfo *)r->info;
    size_t base = r->info_size, names = 0;
    for (uint32_t i = 0; i < fb->count; i++)
        names += strlen(fb->names[i]) + 1;
    uint64_t bytes = ((uint64_t)base + fb->count * sizeof(MimeGpuFeedbackInfo) + names + 7) & ~7ull;
    if (bytes > UINT32_MAX)
        return false;
    size_t size = (size_t)bytes;
    uint8_t *data = realloc(r->info, size);
    if (!data)
        return false;
    memset(data + base, 0, size - base);
    info = (MimeGpuProgramInfo *)data;
    info->stage = *stage;
    info->stage.feedback_count = fb->count;
    info->stage.feedback_offset = (uint32_t)base;
    info->stage.feedback_buffers = fb->buffers;
    memcpy(info->stage.feedback_stride, fb->stride, sizeof(fb->stride));
    MimeGpuFeedbackInfo *list = (MimeGpuFeedbackInfo *)(data + base);
    size_t at = base + fb->count * sizeof(MimeGpuFeedbackInfo);
    for (uint32_t i = 0; i < fb->count; i++) {
        list[i] = fb->info[i];
        list[i].name_offset = (uint32_t)at;
        size_t n = strlen(fb->names[i]) + 1;
        memcpy(data + at, fb->names[i], n);
        at += n;
    }
    info->size = (uint32_t)size;
    r->info = data;
    r->info_size = (uint32_t)size;
    return true;
}

/* what the extra stages of a compiled program add to the host's view of it. */
static bool stage_details(Program *p, MimeShaderResult *r, CompileJob *j, MimeGpuStageInfo *stage, SpirvFeedback *fb)
{
    stage->stages = MIME_SHADER_BIT_VERTEX | MIME_SHADER_BIT_FRAGMENT;
    for (int x = 0; x < MIME_SHADER_EXTRAS; x++) {
        if (!r->spirv_extra[x])
            continue;
        stage->stages |= MIME_SHADER_BIT_CONTROL << x;
        spirv_modes(r->spirv_extra[x], r->extra_words[x], stage);
    }
    if (r->spirv_extra[MIME_SHADER_GEOMETRY]) {
        switch (stage->geometry_input) {
        case 0x0:
            p->geometry_class = 1;
            break;
        case 0x1:
        case 0xA:
            p->geometry_class = 2;
            break;
        default:
            p->geometry_class = 3;
            break;
        }
    }
    if (!j->feedback_len)
        return true;
    /* the last stage before rasterization captures. */
    int capture = r->spirv_extra[MIME_SHADER_GEOMETRY]     ? -1 - MIME_SHADER_GEOMETRY
                  : r->spirv_extra[MIME_SHADER_EVALUATION] ? -1 - MIME_SHADER_EVALUATION
                                                           : 0;
    uint32_t **spirv = capture < 0 ? &r->spirv_extra[-1 - capture] : &r->spirv[0];
    size_t *words = capture < 0 ? &r->extra_words[-1 - capture] : &r->spirv_words[0];
    uint32_t *patched;
    size_t patched_words;
    char error[200];
    if (!spirv_feedback(*spirv, *words, j->feedback, j->feedback_len, j->feedback_separate, &patched, &patched_words,
                        fb, error, sizeof(error))) {
        append_program_error(r, error);
        return false;
    }
    free(*spirv);
    *spirv = patched;
    *words = patched_words;
    return true;
}

static void program_failed(Channel *c, const MimeGpuMem *result, uint32_t capacity)
{
    MimeGpuProgramInfo *info = heap_ptr(c, result, capacity);
    if (!info || capacity < sizeof(*info)) {
        lose(c, "bad program result buffer");
        return;
    }
    info->status = 1;
    size_t offset = offsetof(MimeGpuProgramInfo, log_offset);
    memset((uint8_t *)info + offset, 0, sizeof(*info) - offset);
    __atomic_store_n(&info->size, sizeof(*info), __ATOMIC_RELEASE);
}

static void compile_job_free(CompileJob *j)
{
    if (!j)
        return;
    free(j->vs);
    free(j->fs);
    free(j->bindings);
    for (int x = 0; x < MIME_SHADER_EXTRAS; x++)
        free(j->extra[x]);
    free(j->feedback);
    free(j->fragment);
    free(j);
}

static void compile_job(CompileJob *j)
{
    MimeShaderResult r = {};
    MimeShaderStages extra = {j->extra[MIME_SHADER_CONTROL],    j->extra[MIME_SHADER_EVALUATION],
                              j->extra[MIME_SHADER_GEOMETRY],
                              j->extra[MIME_SHADER_CONTROL] ? strlen(j->extra[MIME_SHADER_CONTROL]) : 0,
                              j->extra[MIME_SHADER_EVALUATION] ? strlen(j->extra[MIME_SHADER_EVALUATION]) : 0,
                              j->extra[MIME_SHADER_GEOMETRY] ? strlen(j->extra[MIME_SHADER_GEOMETRY]) : 0};
    bool has_extra = j->extra[0] || j->extra[1] || j->extra[2];
    bool cache = mime_glsl_cache_enabled();
    MimeGlslKey key = {};
    if (cache) {
        key = mime_glsl_key();
        key.stages = j->compute ? MIME_SHADER_BIT_VERTEX : MIME_SHADER_BIT_VERTEX | MIME_SHADER_BIT_FRAGMENT;
        if (!j->compute) {
            if (extra.control_len)
                key.stages |= MIME_SHADER_BIT_CONTROL;
            if (extra.evaluation_len)
                key.stages |= MIME_SHADER_BIT_EVALUATION;
            if (extra.geometry_len)
                key.stages |= MIME_SHADER_BIT_GEOMETRY;
        }
        mime_glsl_key_add(&key, &j->compute, sizeof(j->compute));
        mime_glsl_key_add(&key, j->vs, j->vs_len);
        mime_glsl_key_add(&key, j->fs, j->fs_len);
        mime_glsl_key_add(&key, j->bindings, j->bindings_len);
        mime_glsl_key_add(&key, extra.control, extra.control_len);
        mime_glsl_key_add(&key, extra.evaluation, extra.evaluation_len);
        mime_glsl_key_add(&key, extra.geometry, extra.geometry_len);
    }
    if (!cache || !mime_glsl_cache_get(&key, &r)) {
        if (j->compute)
            mime_shader_compile_compute(j->vs, j->vs_len, &r);
        else
            mime_shader_compile_stages(j->vs, j->vs_len, j->fs, j->fs_len, has_extra ? &extra : nullptr,
                                       j->bindings, j->bindings_len, &r);
        /* All mutations below depend on link state or device capabilities. */
        if (cache && r.ok)
            mime_glsl_cache_put(&key, &r);
    }
    MimeGpuStageInfo stage = {};
    SpirvFeedback fb = {};
    bool ok = r.ok;
    if (!r.info || r.info_size < sizeof(MimeGpuProgramInfo) ||
        ((MimeGpuProgramInfo *)r.info)->size != r.info_size || (r.binding_count && !r.bindings)) {
        ok = false;
        program_failed(j->c, &j->result, j->capacity);
        goto done;
    }
    if (ok && !j->compute && j->fragment_len) {
        uint32_t *patched;
        size_t patched_words;
        if (spirv_bind_outputs(r.spirv[1], r.spirv_words[1], j->fragment, j->fragment_len, &patched, &patched_words)) {
            free(r.spirv[1]);
            r.spirv[1] = patched;
            r.spirv_words[1] = patched_words;
        }
    }
    if (ok && !j->compute && (has_extra || j->feedback_len)) {
        ok = stage_details(j->p, &r, j, &stage, &fb);
        if (!append_stage_info(&r, &stage, &fb))
            ok = false;
    }
    if (ok && !j->compute) {
        ok = spirv_vertex_fetch(&r.spirv[0], &r.spirv_words[0], g_native_doubles,
                                g_props.limits.maxVertexInputAttributes, &j->p->fetch);
        if (!ok)
            append_program_error(&r, "too many vertex input locations");
    }
    if (ok && !j->compute) {
        uint32_t **clip_spv = &r.spirv[0];
        size_t *clip_words = &r.spirv_words[0];
        VkShaderStageFlags clip_stage = VK_SHADER_STAGE_VERTEX_BIT;
        if (r.spirv_extra[MIME_SHADER_GEOMETRY]) {
            clip_spv = &r.spirv_extra[MIME_SHADER_GEOMETRY];
            clip_words = &r.extra_words[MIME_SHADER_GEOMETRY];
            clip_stage = VK_SHADER_STAGE_GEOMETRY_BIT;
        } else if (r.spirv_extra[MIME_SHADER_EVALUATION]) {
            clip_spv = &r.spirv_extra[MIME_SHADER_EVALUATION];
            clip_words = &r.extra_words[MIME_SHADER_EVALUATION];
            clip_stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
        }
        uint32_t *patched;
        size_t patched_words;
        if (spirv_clip_mask(*clip_spv, *clip_words, &patched, &patched_words)) {
            free(*clip_spv);
            *clip_spv = patched;
            *clip_words = patched_words;
            j->p->uses_clip_mask = true;
            j->p->clip_stage = clip_stage;
        }
    }
    const char *dump = getenv("MIME_GPU_DUMP_SPIRV");
    if (dump && r.ok) {
        static unsigned serial;
        unsigned n = __atomic_fetch_add(&serial, 1, __ATOMIC_RELAXED);
        const char *stage_names[] = {"vert", "frag", "tesc", "tese", "geom"};
        for (int k = 0; k < 5; k++) {
            const uint32_t *w = k < 2 ? r.spirv[k] : r.spirv_extra[k - 2];
            size_t words = k < 2 ? r.spirv_words[k] : r.extra_words[k - 2];
            char path[300];
            snprintf(path, sizeof(path), "%s/p%u-%s.spv", dump, n, stage_names[k]);
            FILE *f = w ? fopen(path, "wb") : nullptr;
            if (f) {
                fwrite(w, 4, words, f);
                fclose(f);
            }
        }
    }
    ok = ok && program_objects(j->p, &r);
    if (r.ok && !ok && !((MimeGpuProgramInfo *)r.info)->log_bytes)
        append_program_error(&r, "the gpu rejected a translated program");
    /* the info goes to the guest last: a nonzero size tells it the program is done. */
    uint8_t *dst = heap_ptr(j->c, &j->result, j->capacity);
    if (dst && j->capacity >= sizeof(MimeGpuProgramInfo)) {
        MimeGpuProgramInfo *info = (MimeGpuProgramInfo *)r.info;
        if (!ok)
            info->status = 1;
        uint32_t size = info->size;
        if (size > j->capacity) {
            /* the guest asks again with room for it. */
            MimeGpuProgramInfo small = *info;
            small.attrib_count = small.uniform_count = small.block_count = small.log_bytes = 0;
            small.stage.feedback_count = 0;
            memcpy(dst + sizeof(uint32_t) * 2, (uint8_t *)&small + sizeof(uint32_t) * 2,
                   sizeof(small) - sizeof(uint32_t) * 2);
            ((MimeGpuProgramInfo *)dst)->status = small.status;
        } else {
            memcpy(dst + sizeof(uint32_t) * 2, r.info + sizeof(uint32_t) * 2, size - sizeof(uint32_t) * 2);
            ((MimeGpuProgramInfo *)dst)->status = info->status;
        }
        __atomic_store_n(&((MimeGpuProgramInfo *)dst)->size, size, __ATOMIC_RELEASE);
    } else {
        ok = false;
        lose(j->c, "bad program result buffer");
    }
done:
    mime_shader_free(&r);
    pthread_mutex_lock(&j->p->lock);
    j->p->compiled = ok;
    j->p->done = true;
    pthread_cond_broadcast(&j->p->cond);
    pthread_mutex_unlock(&j->p->lock);
    compile_job_free(j);
}

static void *compiler_main(void *arg)
{
    mime_set_thread_name("mime-gpu-compile");
    pthread_mutex_lock(&g_compile_lock);
    for (;;) {
        while (!g_compile_first)
            pthread_cond_wait(&g_compile_cond, &g_compile_lock);
        CompileJob *j = g_compile_first;
        g_compile_first = j->next;
        if (!g_compile_first)
            g_compile_last = nullptr;
        pthread_mutex_unlock(&g_compile_lock);
        compile_job(j);
        pthread_mutex_lock(&g_compile_lock);
    }
    return nullptr;
}

static void compile_async(CompileJob *j)
{
    pthread_mutex_lock(&g_compile_lock);
    if (g_compilers < MAX_COMPILERS) {
        long cpus = sysconf(_SC_NPROCESSORS_ONLN);
        int want = cpus > 2 ? (int)(cpus / 2 < MAX_COMPILERS ? cpus / 2 : MAX_COMPILERS) : 1;
        while (g_compilers < want) {
            pthread_t t;
            if (pthread_create(&t, nullptr, compiler_main, nullptr))
                break;
            pthread_detach(t);
            g_compilers++;
        }
    }
    if (!g_compilers) {
        pthread_mutex_unlock(&g_compile_lock);
        compile_job(j);
        return;
    }
    if (g_compile_last)
        g_compile_last->next = j;
    else
        g_compile_first = j;
    g_compile_last = j;
    pthread_cond_signal(&g_compile_cond);
    pthread_mutex_unlock(&g_compile_lock);
}

static void program_wait(Program *p)
{
    pthread_mutex_lock(&p->lock);
    while (!p->done)
        pthread_cond_wait(&p->cond, &p->lock);
    pthread_mutex_unlock(&p->lock);
}

/* after the GPU is done with it: a pipeline of the program may be in flight. */
static void program_free(Program *p)
{
    program_wait(p);
    for (int s = 0; s < MIME_GPU_STAGES; s++)
      if (p->draw_module[s])
        g_vk.fn.vkDestroyShaderModule(g_vk.device, p->draw_module[s], nullptr);
    if (p->compute_pipeline)
        g_vk.fn.vkDestroyPipeline(g_vk.device, p->compute_pipeline, nullptr);
    for (int s = 0; s < MIME_GPU_STAGES; s++)
        if (p->module[s])
            g_vk.fn.vkDestroyShaderModule(g_vk.device, p->module[s], nullptr);
    for (int x = 0; x < MIME_SHADER_EXTRAS; x++)
        if (p->extra[x])
            g_vk.fn.vkDestroyShaderModule(g_vk.device, p->extra[x], nullptr);
    if (p->layout)
        g_vk.fn.vkDestroyPipelineLayout(g_vk.device, p->layout, nullptr);
    if (p->set_layout)
        g_vk.fn.vkDestroyDescriptorSetLayout(g_vk.device, p->set_layout, nullptr);
    free(p->bindings);
    pthread_mutex_destroy(&p->lock);
    pthread_cond_destroy(&p->cond);
    free(p);
}

static void program_destroy(Channel *c, uint32_t id_);

static void program_stages_clear(Channel *c)
{
    for (int x = 0; x < MIME_SHADER_EXTRAS; x++)
        free(c->stages.extra[x]);
    free(c->stages.feedback);
    free(c->stages.fragment);
    memset(&c->stages, 0, sizeof(c->stages));
}

static void program_create(Channel *c, const MimeGpuProgramCreate *pc, bool compute)
{
    uint64_t body = pc->cmd.size - sizeof(*pc);
    if ((uint64_t)pc->vertex_bytes + pc->fragment_bytes + pc->bindings_bytes > body) {
        lose(c, "bad program record");
        return;
    }
    Program *p = nullptr;
    CompileJob *j = nullptr;
    Program **slotp = SLOT(c, programs, pc->id);
    if (!slotp)
        goto failed;
    if (*slotp)
        program_destroy(c, pc->id);
    if (c->stages.failed && c->stages.id == pc->id)
        goto failed;
    p = calloc(1, sizeof(*p));
    j = calloc(1, sizeof(*j));
    if (!p || !j)
        goto failed;
    p->compute = compute;
    const char *data = (const char *)(pc + 1);
    j->c = c;
    j->p = p;
    j->compute = compute;
    j->vs = strndup(data, pc->vertex_bytes);
    j->fs = strndup(data + pc->vertex_bytes, pc->fragment_bytes);
    j->bindings = malloc((size_t)pc->bindings_bytes + 1);
    if (!j->vs || !j->fs || !j->bindings)
        goto failed;
    j->vs_len = strlen(j->vs);
    j->fs_len = strlen(j->fs);
    memcpy(j->bindings, data + pc->vertex_bytes + pc->fragment_bytes, pc->bindings_bytes);
    j->bindings_len = pc->bindings_bytes;
    j->result = pc->result;
    j->capacity = pc->result_capacity;
    if (pthread_mutex_init(&p->lock, nullptr))
        goto failed;
    if (pthread_cond_init(&p->cond, nullptr)) {
        pthread_mutex_destroy(&p->lock);
        goto failed;
    }
    if (c->stages.valid && c->stages.id == pc->id) {
        memcpy(j->extra, c->stages.extra, sizeof(j->extra));
        j->feedback = c->stages.feedback;
        j->feedback_len = c->stages.feedback_len;
        j->fragment = c->stages.fragment;
        j->fragment_len = c->stages.fragment_len;
        j->feedback_separate = c->stages.separate;
        memset(&c->stages, 0, sizeof(c->stages));
    } else {
        program_stages_clear(c);
    }
    *slotp = p;
    compile_async(j);
    return;

failed:
    compile_job_free(j);
    free(p);
    program_stages_clear(c);
    program_failed(c, &pc->result, pc->result_capacity);
}

static void program_stages(Channel *c, const MimeGpuProgramStages *ps)
{
    uint64_t body = ps->cmd.size - sizeof(*ps);
    uint64_t total = (uint64_t)ps->control_bytes + ps->evaluation_bytes + ps->geometry_bytes + ps->feedback_bytes +
                     ps->fragment_bytes;
    if (total > body) {
        lose(c, "bad program stages record");
        return;
    }
    program_stages_clear(c);
    const char *data = (const char *)(ps + 1);
    const uint32_t sizes[MIME_SHADER_EXTRAS] = {ps->control_bytes, ps->evaluation_bytes, ps->geometry_bytes};
    for (int x = 0; x < MIME_SHADER_EXTRAS; x++) {
        if (sizes[x]) {
            c->stages.extra[x] = strndup(data, sizes[x]);
            if (!c->stages.extra[x])
                goto failed;
        }
        data += sizes[x];
    }
    if (ps->feedback_bytes) {
        c->stages.feedback = malloc(ps->feedback_bytes);
        if (!c->stages.feedback)
            goto failed;
        memcpy(c->stages.feedback, data, ps->feedback_bytes);
        c->stages.feedback_len = ps->feedback_bytes;
    }
    if (ps->fragment_bytes) {
        c->stages.fragment = malloc(ps->fragment_bytes);
        if (!c->stages.fragment)
            goto failed;
        memcpy(c->stages.fragment, data + ps->feedback_bytes, ps->fragment_bytes);
        c->stages.fragment_len = ps->fragment_bytes;
    }
    c->stages.separate = ps->feedback_separate != 0;
    c->stages.id = ps->id;
    c->stages.valid = true;
    return;

failed:
    /* Only the following create record carries the guest result buffer. */
    program_stages_clear(c);
    c->stages.id = ps->id;
    c->stages.failed = true;
}

static Program *program_ready(Channel *c, uint32_t id_)
{
    if (id_ >= c->programs_cap || !c->programs[id_])
        return nullptr;
    Program *p = c->programs[id_];
    program_wait(p);
    return p->compiled ? p : nullptr;
}

static void program_destroy(Channel *c, uint32_t id_)
{
    if (id_ >= c->programs_cap || !c->programs[id_])
        return;
    commit(c, 0);
    wait_value(c, c->submitted);
    for (uint32_t i = 0; i < c->pipelines_cap; i++)
        if (c->pipelines[i].program == c->programs[id_])
            c->pipelines[i].program = nullptr;
    if (c->st.program == c->programs[id_])
        c->st.program = nullptr;
    program_free(c->programs[id_]);
    c->programs[id_] = nullptr;
}

/* ---------------------------------------------------------------- pipelines */

static const VkDynamicState g_dynamic[] = {
    VK_DYNAMIC_STATE_VIEWPORT,
    VK_DYNAMIC_STATE_SCISSOR,
    VK_DYNAMIC_STATE_LINE_WIDTH,
    VK_DYNAMIC_STATE_DEPTH_BIAS,
    VK_DYNAMIC_STATE_BLEND_CONSTANTS,
    VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
    VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
    VK_DYNAMIC_STATE_STENCIL_REFERENCE,
    VK_DYNAMIC_STATE_CULL_MODE,
    VK_DYNAMIC_STATE_FRONT_FACE,
    VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
    VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
    VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
    VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
    VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,
    VK_DYNAMIC_STATE_STENCIL_OP,
    VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
    VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
    VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE,
    VK_DYNAMIC_STATE_POLYGON_MODE_EXT,
    VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT,
};

static uint32_t dynamic_count(void)
{
    uint32_t n = 19;
    if (g_polygon_mode)
        n++;
    if (g_depth_clamp)
        n++;
    return n;
}

static const VkDynamicState *dynamic_states(VkDynamicState *buf)
{
    uint32_t n = 19;
    memcpy(buf, g_dynamic, sizeof(VkDynamicState) * 19);
    if (g_polygon_mode)
        buf[n++] = VK_DYNAMIC_STATE_POLYGON_MODE_EXT;
    if (g_depth_clamp)
        buf[n++] = VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT;
    return buf;
}

static VkPolygonMode vk_polygon_mode(uint32_t fill)
{
    if (!g_non_solid)
        return VK_POLYGON_MODE_FILL;
    return fill == 2 ? VK_POLYGON_MODE_POINT : fill == 1 ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
}

static VkPrimitiveTopology class_topology(uint32_t topology_class)
{
    return topology_class == 1 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST
           : topology_class == 2 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
                                 : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}

static VkPipeline build_pipeline(Pipeline *pl, uint32_t fill, bool clamp,
                                 bool zero_to_one, bool draw_uniforms,
                                 bool robust_vertex)
{
    const MimeGpuPipelineDesc *d = &pl->desc;
    Program *p = pl->program;
    VkSpecializationMapEntry spec_entries[MIME_GPU_MAX_ATTRIBS];
    uint32_t spec_data[MIME_GPU_MAX_ATTRIBS];
    uint32_t spec_count = 0;
    for (uint32_t i = 0; i < MIME_GPU_MAX_ATTRIBS; i++) {
      if (!(p->fetch.narrow & (1u << i)))
        continue;
      const MimeGpuVertexAttrib *a = &d->attribs[i];
      uint32_t comps = (a->format >= 120 && a->format <= 123) ?
                         (uint32_t)(a->format - 119) : 4u;
      spec_entries[spec_count] = (VkSpecializationMapEntry){
        p->fetch.spec_base + i,
        spec_count * (uint32_t)sizeof(uint32_t),
        sizeof(uint32_t)
      };
      spec_data[spec_count++] = comps;
    }
    VkSpecializationInfo spec = {
      spec_count, spec_entries, spec_count * sizeof(uint32_t), spec_data
    };
    VkPipelineShaderStageCreateInfo stages[5] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, p->module[0], "main",
         spec_count ? &spec : nullptr},
    };
    if (draw_uniforms)
        stages[0].module = p->draw_module[0];
    uint32_t stage_count = 1;
    static const VkShaderStageFlagBits extra_stage[MIME_SHADER_EXTRAS] = {
        VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_GEOMETRY_BIT};
    for (int x = 0; x < MIME_SHADER_EXTRAS; x++)
        if (p->extra[x])
            stages[stage_count++] = (VkPipelineShaderStageCreateInfo){
                VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, extra_stage[x], p->extra[x], "main"};
    stages[stage_count++] = (VkPipelineShaderStageCreateInfo){
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, p->module[1], "main"};
    if (draw_uniforms && p->draw_module[1])
        stages[stage_count - 1].module = p->draw_module[1];
    VkVertexInputBindingDescription binds[MIME_GPU_MAX_ATTRIBS];
    VkVertexInputBindingDivisorDescription divisors[MIME_GPU_MAX_ATTRIBS];
    VkVertexInputAttributeDescription attrs[MIME_GPU_MAX_ATTRIBS * 2];
    uint32_t nb = 0, na = 0, nd = 0;
    uint32_t used = 0;
    for (uint32_t i = 0; i < MIME_GPU_MAX_ATTRIBS; i++) {
        const MimeGpuVertexAttrib *a = &d->attribs[i];
        if (!a->format)
            continue;
        VkFormat format = vertex_format(a->format);
        if (p->fetch.packed & (1u << i)) {
          format = a->format == 120 ? VK_FORMAT_R32G32_UINT :
                                      VK_FORMAT_R32G32B32A32_UINT;
          if (p->fetch.high[i]) {
            uint32_t offset = a->offset + (a->format >= 122 ? 16 : 0);
            attrs[na++] = (VkVertexInputAttributeDescription){
              p->fetch.high[i] - 1u, a->slot,
              a->format == 123 ? VK_FORMAT_R32G32B32A32_UINT :
                                 VK_FORMAT_R32G32_UINT,
              offset
            };
          }
        }
        attrs[na++] = (VkVertexInputAttributeDescription){
          i, a->slot, format, a->offset
        };
        used |= 1u << a->slot;
    }
    for (uint32_t i = 0; i < MIME_GPU_MAX_ATTRIBS; i++) {
        if (!(used & (1u << i)))
            continue;
        const MimeGpuVertexLayout *l = &d->layouts[i];
        bool instanced = l->stride && l->instance_divisor;
        binds[nb++] = (VkVertexInputBindingDescription){i, l->stride,
                                                        instanced ? VK_VERTEX_INPUT_RATE_INSTANCE
                                                                  : VK_VERTEX_INPUT_RATE_VERTEX};
        if (instanced && l->instance_divisor != 1)
            divisors[nd++] = (VkVertexInputBindingDivisorDescription){i, l->instance_divisor};
    }
    VkPipelineVertexInputDivisorStateCreateInfo divisor = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO,
                                                          nullptr, nd, divisors};
    VkPipelineVertexInputStateCreateInfo vertex = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                                   nd ? &divisor : nullptr, 0, nb, binds, na, attrs};
    VkPrimitiveTopology topology = p->has_tess       ? VK_PRIMITIVE_TOPOLOGY_PATCH_LIST
                                   : p->has_geometry ? class_topology(p->geometry_class)
                                                     : class_topology(d->topology & 0xFF);
    VkPipelineInputAssemblyStateCreateInfo assembly = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                       nullptr, 0, topology, VK_FALSE};
    uint32_t patch_points = (d->topology >> 8) & 0xFF;
    VkPipelineTessellationStateCreateInfo tess = {VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, nullptr, 0,
                                                  patch_points ? patch_points : 3};
    VkPipelineViewportDepthClipControlCreateInfoEXT clip = {
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT, nullptr, !zero_to_one};
    VkPipelineViewportStateCreateInfo viewport = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                  g_clip_control ? &clip : nullptr, 0, g_viewports, nullptr, g_viewports,
                                                  nullptr};
    VkPipelineRasterizationProvokingVertexStateCreateInfoEXT pv = {
      .sType =
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT,
      .provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .pNext = g_provoking_last && d->provoking_last ? &pv : nullptr,
        .depthClampEnable = clamp,
        .polygonMode = vk_polygon_mode(fill),
        .lineWidth = 1.0f,
    };
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, nullptr, 0,
                                               (VkSampleCountFlagBits)(d->samples ? d->samples : 1)};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState blend[MIME_GPU_MAX_COLORS] = {};
    VkFormat colors[MIME_GPU_MAX_COLORS];
    for (int i = 0; i < MIME_GPU_MAX_COLORS; i++) {
        const MimeGpuColorTarget *t = &d->color[i];
        colors[i] = t->format ? pixel_format(t->format) : VK_FORMAT_UNDEFINED;
        if (!t->format)
            continue;
        blend[i] = (VkPipelineColorBlendAttachmentState){
            t->blend != 0,          blend_factor(t->src_rgb),   blend_factor(t->dst_rgb), (VkBlendOp)t->rgb_op,
            blend_factor(t->src_alpha), blend_factor(t->dst_alpha), (VkBlendOp)t->alpha_op, write_mask(t->write_mask)};
    }
    /* the logic operation is one for all the targets, the numbers of GL_CLEAR to GL_SET being the ones of Vulkan. */
    uint8_t logic = d->color[0].logic_op;
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, nullptr, 0,
                                              logic != 0 && g_logic_op, logic ? (VkLogicOp)(logic - 1) : VK_LOGIC_OP_COPY,
                                              MIME_GPU_MAX_COLORS, blend};
    VkDynamicState dyn[24];
    VkPipelineDynamicStateCreateInfo dynamic = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0,
                                                dynamic_count(), dynamic_states(dyn)};
    VkFormat depth = d->depth_format ? pixel_format(d->depth_format) : VK_FORMAT_UNDEFINED;
    VkFormat stencil = d->stencil_format ? pixel_format(d->stencil_format) : VK_FORMAT_UNDEFINED;
    VkPipelineRobustnessCreateInfoEXT robust_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT,
      .storageBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .uniformBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .vertexInputs = robust_vertex ?
        VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2_EXT :
        VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DISABLED_EXT
    };
    VkPipelineRenderingCreateInfo rendering = {
      VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
      g_pipeline_robustness ? &robust_info : nullptr, 0,
      MIME_GPU_MAX_COLORS, colors, depth, stencil
    };
    VkGraphicsPipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering,
        .stageCount = stage_count,
        .pStages = stages,
        .pVertexInputState = &vertex,
        .pInputAssemblyState = &assembly,
        .pTessellationState = p->has_tess ? &tess : nullptr,
        .pViewportState = &viewport,
        .pRasterizationState = &raster,
        .pMultisampleState = &ms,
        .pDepthStencilState = &ds,
        .pColorBlendState = &cb,
        .pDynamicState = &dynamic,
        .layout = p->layout,
    };
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkResult r = g_vk.fn.vkCreateGraphicsPipelines(g_vk.device, g_cache, 1, &info, nullptr, &pipeline);
    if (r != VK_SUCCESS)
        mime_warn("gpu: pipeline failed (%d)", (int)r);
    else
        pipeline_cache_built();
    return pipeline;
}

static void pipeline_drop(Channel *c, Pipeline *pl)
{
    for (int i = 0; i < PIPELINE_VARIANTS; i++)
        if (pl->variants[i])
            defer(c, (Garbage){.pipeline = pl->variants[i]});
    memset(pl, 0, sizeof(*pl));
}

static void pipeline_create(Channel *c, const MimeGpuPipelineCreate *pc)
{
    Pipeline *pl = SLOT(c, pipelines, pc->id);
    if (!pl) {
        lose(c, "cannot allocate pipeline state");
        return;
    }
    if (c->st.pipeline_id == pc->id) {
        c->st.pipeline_id = 0;
        c->st.bound = VK_NULL_HANDLE;
    }
    pipeline_drop(c, pl);
    Program *p = program_ready(c, pc->desc.program);
    if (!p)
        return;
    pl->desc = pc->desc;
    pl->program = p;
    pl->valid = true;
    /* prebuilds the most common pipeline variant. */
    pl->variants[0] = build_pipeline(pl, 0, false, false, false, false);
}

static VkPipeline pipeline_variant(Pipeline *pl, uint32_t fill, bool clamp,
                                   bool zero_to_one, bool draw_uniforms,
                                   bool robust_vertex)
{
    zero_to_one = zero_to_one && g_clip_control;
    clamp = clamp && !g_depth_clamp;
    uint32_t f = (!g_non_solid || g_polygon_mode || fill > 2) ? 0 : fill;
    robust_vertex = robust_vertex && g_pipeline_robustness;
    uint32_t i = f * 16 + (zero_to_one ? 8 : 0) + (clamp ? 4 : 0) +
                 (draw_uniforms ? 2 : 0) + (robust_vertex ? 1 : 0);
    if (!pl->variants[i] && pl->program)
        pl->variants[i] = build_pipeline(pl, f, clamp, zero_to_one,
                                         draw_uniforms, robust_vertex);
    return pl->variants[i];
}

static VkFilter filter(uint8_t f)
{
    return f ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
}

static void sampler_create(Channel *c, const MimeGpuSamplerCreate *s)
{
    VkSampler *slotp = SLOT(c, samplers, s->id);
    if (!slotp) {
        lose(c, "cannot allocate sampler state");
        return;
    }
    if (*slotp) {
        /* descriptor sets in flight may name it. */
        commit(c, 0);
        wait_value(c, c->submitted);
        g_vk.fn.vkDestroySampler(g_vk.device, *slotp, nullptr);
        *slotp = VK_NULL_HANDLE;
    }
    VkBorderColor border = s->border == 1 ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK
                           : s->border == 2 ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
                                            : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    if (s->integer) {
      border = s->border == 1 ? VK_BORDER_COLOR_INT_OPAQUE_BLACK :
               s->border == 2 ? VK_BORDER_COLOR_INT_OPAQUE_WHITE :
                                VK_BORDER_COLOR_INT_TRANSPARENT_BLACK;
    }
    float lod_max = s->lod_max;
    if (!s->mip_filter)
        lod_max = 0.25f; /* not mipmapped: the base level, as Metal samples it. */
    VkSamplerCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = filter(s->mag_filter),
        .minFilter = filter(s->min_filter),
        .mipmapMode = s->mip_filter == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = address_mode(s->address_s),
        .addressModeV = address_mode(s->address_t),
        .addressModeW = address_mode(s->address_r),
        .anisotropyEnable = s->max_anisotropy > 1,
        .maxAnisotropy = s->max_anisotropy > 1 ? s->max_anisotropy : 1,
        .compareEnable = s->compare != 0,
        .compareOp = (VkCompareOp)s->compare,
        .minLod = s->mip_filter ? s->lod_min : 0.0f,
        .maxLod = lod_max,
        .borderColor = border,
    };
    if (info.maxAnisotropy > g_props.limits.maxSamplerAnisotropy)
        info.maxAnisotropy = g_props.limits.maxSamplerAnisotropy;
    if (g_vk.fn.vkCreateSampler(g_vk.device, &info, nullptr, slotp) != VK_SUCCESS)
        *slotp = VK_NULL_HANDLE;
}

/* ---------------------------------------------------------------- surfaces */

static VkSemaphore surface_acquire(Channel *c, Surface *s)
{
    s->presented = false;
    return s->chain ? mvk_wsi_chain_acquire(&g_vk, s->chain) : VK_NULL_HANDLE;
}

/* a surface's back buffer the presenter had comes back to the general layout. */
static void use_surface(Channel *c, uint32_t id_, bool surface)
{
    if (!surface || id_ >= c->surfaces_cap)
        return;
    Surface *s = &c->surfaces[id_];
    if (!s->presented)
        return;
    VkSemaphore wait = surface_acquire(c, s);
    if (wait && c->wait_count < 8)
        c->waits[c->wait_count++] = wait;
    if (s->color.img && s->color.img->layout != VK_IMAGE_LAYOUT_GENERAL)
        transition_image(c, s->color.img, VK_IMAGE_LAYOUT_GENERAL,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                         VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                         false);
}

static void surface_release(Channel *c, Surface *s)
{
    if (s->chain) {
        /* the presenter goes idle first, whatever it still shows. */
        commit(c, 0);
        if (s->presented) {
            VkSemaphore wait = surface_acquire(c, s);
            if (wait) {
                VkSemaphoreSubmitInfo w = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, wait, 0,
                                           VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
                VkSubmitInfo2 submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, nullptr, 0, 1, &w};
                MvkQueueGuard guard = MvkQueueEnter(&g_vk, g_queue);
                g_vk.fn.vkQueueSubmit2(g_queue, 1, &submit, VK_NULL_HANDLE);
                MvkQueueLeave(&guard);
            }
        }
        mvk_wsi_chain_destroy(&g_vk, s->chain);
        s->chain = nullptr;
    }
    texture_free(c, &s->color);
    texture_free(c, &s->depth);
}

static void surface_config(Channel *c, const MimeGpuSurfaceConfig *sc)
{
    Surface *s = SLOT(c, surfaces, sc->id);
    uint32_t w = sc->width ? sc->width : 1, h = sc->height ? sc->height : 1;
    uint32_t samples = sc->samples ? sc->samples : 1;
    if (!s->live || s->width != w || s->height != h || s->samples != samples || s->depth_format != sc->depth_format ||
        s->stencil_format != sc->stencil_format) {
        end_rendering(c);
        surface_release(c, s);
        s->live = true;
        if (!texture_make_ex(&s->color, samples > 1 ? TEXTURE_2D_MS : TEXTURE_2D,
                             PIXEL_BGRA8, w, h, 1, 1, samples, true, true)) {
            mime_warn("gpu: surface %u (%ux%u) failed", sc->id, w, h);
            s->live = false;
            return;
        }
        s->color.swizzle = 0x05040302;
        s->color.sampled = sampled_view(&s->color);
        uint32_t ds = sc->depth_format && sc->stencil_format ?
                        (sc->depth_format == 255 && sc->stencil_format == 255 ?
                           255 : PIXEL_D32S8) :
                      sc->depth_format ? sc->depth_format : sc->stencil_format;
        if (ds)
          texture_make_ex(&s->depth, samples > 1 ? TEXTURE_2D_MS : TEXTURE_2D,
                          ds, w, h, 1, 1, samples, true, true);
        s->width = w;
        s->height = h;
        s->samples = samples;
        s->depth_format = sc->depth_format;
        s->stencil_format = sc->stencil_format;
        if (samples == 1)
            s->chain = mvk_wsi_chain_create(&g_vk, s->color.image, s->color.format, (VkExtent2D){w, h});
        if (!s->rendered) {
            VkSemaphoreCreateInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            g_vk.fn.vkCreateSemaphore(g_vk.device, &info, nullptr, &s->rendered);
        }
    }
    /* the guest holds what a window that shrank left for its layer, and the image stretches over that. */
    MimeRect client = {sc->x, sc->y, MIME_MAX(sc->x + (int32_t)w, sc->visible[2]),
                       MIME_MAX(sc->y + (int32_t)h, sc->visible[3])};
    s->target = (MvkTarget){sc->window_id, sc->source, sc->order, client,
                            {sc->visible[0], sc->visible[1], sc->visible[2], sc->visible[3]}, sc->stamp};
    s->sync = sc->sync != 0;
}

static void surface_destroy(Channel *c, uint32_t id_)
{
    if (id_ >= c->surfaces_cap)
        return;
    Surface *s = &c->surfaces[id_];
    if (in_pass(c, id_, true))
        end_rendering(c);
    surface_release(c, s);
    if (s->rendered) {
        commit(c, 0);
        wait_value(c, c->submitted);
        g_vk.fn.vkDestroySemaphore(g_vk.device, s->rendered, nullptr);
    }
    memset(s, 0, sizeof(*s));
}

static void present(Channel *c, uint32_t id_, uint64_t fence)
{
    Surface *s = id_ < c->surfaces_cap ? &c->surfaces[id_] : nullptr;
    if (!s || !s->live || !s->chain || !s->target.window) {
        commit(c, fence);
        return;
    }
    end_rendering(c);
    use_surface(c, id_, true);
    if (!s->color.img) {
        commit(c, fence);
        return;
    }
    transition_image(c, s->color.img, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                     VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                     VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                     false);
    c->signal = s->rendered;
    commit(c, fence);
    mvk_wsi_chain_present(&g_vk, s->chain, g_queue, g_family, s->rendered, &s->target, s->sync);
    s->presented = true;
}

/* ---------------------------------------------------------------- passes */

static MimeGpuAttachment *pass_att(Channel *c, int i)
{
    return i < MIME_GPU_MAX_COLORS ? &c->pass.color[i] : i == MIME_GPU_MAX_COLORS ? &c->pass.depth : &c->pass.stencil;
}

static bool in_pass(Channel *c, uint32_t id_, bool surface)
{
    if (!c->pass_live)
        return false;
    for (int i = 0; i < ATTACHMENTS; i++) {
        MimeGpuAttachment *a = pass_att(c, i);
        if (a->id == id_ && !a->surface == !surface)
            return true;
    }
    return false;
}

static VkAttachmentLoadOp load_op(uint8_t load)
{
    return load == LOAD_LOAD ? VK_ATTACHMENT_LOAD_OP_LOAD
           : load == LOAD_CLEAR ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
}

/* Texture view dimensions already start at base_level; level is relative to the view. */
static void limit_render_extent(VkExtent2D *extent, const Texture *t, uint32_t level)
{
    uint32_t w = level < 32 ? t->width >> level : 0;
    uint32_t h = level < 32 ? t->height >> level : 0;
    extent->width = MIME_MIN(extent->width, MIME_MAX(w, 1u));
    extent->height = MIME_MIN(extent->height, MIME_MAX(h, 1u));
}

static VkRect2D bounded_scissor(VkExtent2D extent, const MimeGpuRect *sc)
{
    if (!sc)
        return (VkRect2D){{0, 0}, extent};
    int64_t x0 = MIME_MAX(sc->x, 0), y0 = MIME_MAX(sc->y, 0);
    int64_t x1 = MIME_MIN((int64_t)sc->x + sc->width, extent.width);
    int64_t y1 = MIME_MIN((int64_t)sc->y + sc->height, extent.height);
    if (x1 <= x0 || y1 <= y0)
        return (VkRect2D){{0, 0}, {0, 0}};
    return (VkRect2D){{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
}

static bool img_in_list(ImageState *const *list, uint32_t count,
                        const ImageState *img)
{
  for (uint32_t i = 0; i < count; i++)
    if (list[i] == img)
      return true;
  return false;
}

static bool can_discard_attachment(const Channel *c, const ImageState *img)
{
  return img->levels == 1 && img->layers == 1 && img->depth == 1 &&
         c->pass.width >= img->width && c->pass.height >= img->height;
}

static VkAttachmentStoreOp store_op(const MimeGpuAttachment *a, bool resolve,
                                    bool clear_only)
{
  if (clear_only && a->load != LOAD_CLEAR)
    return VK_ATTACHMENT_STORE_OP_NONE;
  if (a->store == 0 && !resolve)
    return VK_ATTACHMENT_STORE_OP_DONT_CARE;
  if (a->store == 2 && resolve)
    return VK_ATTACHMENT_STORE_OP_DONT_CARE;
  return VK_ATTACHMENT_STORE_OP_STORE;
}

/* begins rendering with the guest's load actions. */
static bool begin_rendering_ex(Channel *c, bool clear_only,
                               ImageState *const *feedback,
                               uint32_t feedback_count)
{
    if (c->rendering)
        return true;
    if (!c->pass_live)
        return false;
    VkRenderingAttachmentInfo colors[MIME_GPU_MAX_COLORS] = {}, depth = {}, stencil = {};
    VkRenderingAttachmentInfo *out[ATTACHMENTS];
    for (int i = 0; i < MIME_GPU_MAX_COLORS; i++)
        out[i] = &colors[i];
    out[MIME_GPU_MAX_COLORS] = &depth;
    out[MIME_GPU_MAX_COLORS + 1] = &stencil;
    Texture *att_tex[ATTACHMENTS] = {};
    Texture *res_tex[MIME_GPU_MAX_COLORS] = {};
    bool any_color = false, any_depth = false, any_stencil = false;
    VkExtent2D requested = {c->pass.width ? c->pass.width : 1, c->pass.height ? c->pass.height : 1};
    VkExtent2D extent = requested;
    for (int i = 0; i < ATTACHMENTS; i++) {
        VkRenderingAttachmentInfo *r = out[i];
        r->sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        MimeGpuAttachment *a = pass_att(c, i);
        if (!a->id)
            continue;
        Texture *t = texture_of(c, a->id, a->surface, i >= MIME_GPU_MAX_COLORS);
        if (!t || a->level >= t->levels) {
            c->pass_live = false;
            return false;
        }
        use_surface(c, a->id, a->surface);
        att_tex[i] = t;
        r->imageView = attachment_view(t, a->level, a->slice);
        if (r->imageView)
            limit_render_extent(&extent, t, a->level);
        r->loadOp = load_op(a->load);
        if (i < MIME_GPU_MAX_COLORS) {
            any_color = true;
            memcpy(r->clearValue.color.float32, c->pass.clear_color[i], sizeof(float) * 4);
            Texture *resolve = a->resolve ? texture_of(c, a->resolve, false, false) : nullptr;
            bool use_resolve = resolve && r->imageView;
            if (use_resolve) {
                r->resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
                r->resolveImageView = attachment_view(resolve, 0, 0);
                if (r->resolveImageView)
                    limit_render_extent(&extent, resolve, 0);
                else
                    use_resolve = false;
            }
            res_tex[i] = use_resolve ? resolve : nullptr;
            r->storeOp = store_op(a, use_resolve, clear_only);
        }
        else {
            r->storeOp = store_op(a, false, clear_only);
            r->clearValue.depthStencil.depth = c->pass.clear_depth;
            r->clearValue.depthStencil.stencil = c->pass.clear_stencil;
            if (i == MIME_GPU_MAX_COLORS)
                any_depth = true;
            else
                any_stencil = true;
        }
    }
    /* depth and stencil must use the same image view when both are attached. */
    if (any_depth && any_stencil && depth.imageView != stencil.imageView)
        any_stencil = false;
    if (!any_depth && any_stencil && !(c->pass_stencil))
        any_stencil = false;
    if (!c->warned_render_extent && (extent.width != requested.width || extent.height != requested.height)) {
        mime_warn("gpu: channel %u clamped render area %ux%u to %ux%u", c->id, requested.width, requested.height,
                  extent.width, extent.height);
        c->warned_render_extent = true;
    }
    c->render_extent = extent;
    bool use_depth = any_depth && c->pass_depth;
    bool use_stencil = any_stencil && c->pass_stencil;

    ImageBarrierBatch barriers = {};
    bool any_general = false;
    for (int i = 0; i < MIME_GPU_MAX_COLORS; i++) {
      Texture *t = att_tex[i];
      if (!t)
        continue;
      MimeGpuAttachment *a = &c->pass.color[i];
      bool fb = img_in_list(feedback, feedback_count, t->img);
      VkImageLayout want = fb ? VK_IMAGE_LAYOUT_GENERAL :
                                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      bool discard = !fb && a->load != LOAD_LOAD &&
                     can_discard_attachment(c, t->img);
      push_image_barrier(
        c, &barriers, t->img, want,
        fb ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT :
             VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        fb ? VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT :
             VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
               VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        discard
      );
      colors[i].imageLayout = t->img->layout;
      if (t->img->layout == VK_IMAGE_LAYOUT_GENERAL)
        any_general = true;

      Texture *resolve = res_tex[i];
      if (resolve) {
        bool rfb = img_in_list(feedback, feedback_count, resolve->img);
        VkImageLayout rwant = rfb ? VK_IMAGE_LAYOUT_GENERAL :
                                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        bool rdiscard = !rfb && can_discard_attachment(c, resolve->img);
        push_image_barrier(
          c, &barriers, resolve->img, rwant,
          rfb ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT :
                VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
          rfb ? VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT :
                VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
          rdiscard
        );
        colors[i].resolveImageLayout = resolve->img->layout;
        if (resolve->img->layout == VK_IMAGE_LAYOUT_GENERAL)
          any_general = true;
      }
    }
    Texture *ds_tex = use_depth ? att_tex[MIME_GPU_MAX_COLORS] :
                      use_stencil ? att_tex[MIME_GPU_MAX_COLORS + 1] : nullptr;
    if (ds_tex) {
      bool fb = img_in_list(feedback, feedback_count, ds_tex->img);
      VkImageLayout want = fb ? VK_IMAGE_LAYOUT_GENERAL :
                                VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
      bool depth_disc = !use_depth || c->pass.depth.load != LOAD_LOAD;
      bool stencil_disc = !use_stencil || c->pass.stencil.load != LOAD_LOAD;
      bool both_aspects = (ds_tex->img->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) &&
                          (ds_tex->img->aspect & VK_IMAGE_ASPECT_STENCIL_BIT);
      bool discard = !fb && can_discard_attachment(c, ds_tex->img) &&
                     (both_aspects ? (depth_disc && stencil_disc &&
                                      use_depth && use_stencil) :
                                     (use_depth ? depth_disc : stencil_disc));
      push_image_barrier(
        c, &barriers, ds_tex->img, want,
        fb ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT :
             VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
               VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
        fb ? VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT :
             VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
               VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        discard
      );
      if (use_depth)
        depth.imageLayout = ds_tex->img->layout;
      if (use_stencil)
        stencil.imageLayout = ds_tex->img->layout;
      if (ds_tex->img->layout == VK_IMAGE_LAYOUT_GENERAL)
        any_general = true;
    }
    flush_image_barriers(c, &barriers);
    pass_barrier(c);

    VkRenderingInfo info = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = {{0, 0}, extent},
        .layerCount = 1,
        .colorAttachmentCount = MIME_GPU_MAX_COLORS,
        .pColorAttachments = colors,
        .pDepthAttachment = use_depth ? &depth : nullptr,
        .pStencilAttachment = use_stencil ? &stencil : nullptr,
    };
    g_vk.fn.vkCmdBeginRendering(cbuf(c), &info);
    c->rendering = true;
    for (int i = 0; i < MIME_GPU_MAX_COLORS; i++) {
      if (att_tex[i] && (!clear_only || c->pass.color[i].load == LOAD_CLEAR)) {
        att_tex[i]->img->write_stage |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        att_tex[i]->img->write_access |= VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        att_tex[i]->img->read_stages = 0;
      }
      if (res_tex[i]) {
        res_tex[i]->img->write_stage |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        res_tex[i]->img->write_access |= VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        res_tex[i]->img->read_stages = 0;
      }
    }
    if (ds_tex && (!clear_only ||
                   (use_depth && c->pass.depth.load == LOAD_CLEAR) ||
                   (use_stencil && c->pass.stencil.load == LOAD_CLEAR))) {
      ds_tex->img->write_stage |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                  VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
      ds_tex->img->write_access |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
      ds_tex->img->read_stages = 0;
    }
    if (any_general)
      c->writes |= WRITE_ALL;
    else {
      if (any_color)
        c->writes |= WRITE_COLOR;
      if (use_depth || use_stencil)
        c->writes |= WRITE_DEPTH;
    }
    scopes_resume(c);
    return true;
}

static bool begin_rendering(Channel *c)
{
  return begin_rendering_ex(c, false, nullptr, 0);
}

static void preserve_attachments(Channel *c)
{
  for (int i = 0; i < ATTACHMENTS; i++)
    pass_att(c, i)->load = LOAD_LOAD;
}

static bool pass_has_clear(Channel *c)
{
  if (!c->pass_live)
    return false;
  for (int i = 0; i < ATTACHMENTS; i++)
    if (pass_att(c, i)->id && pass_att(c, i)->load == LOAD_CLEAR)
      return true;
  return false;
}

static void end_rendering(Channel *c)
{
    if (!c->rendering) {
        if (!pass_has_clear(c) || !begin_rendering_ex(c, true, nullptr, 0))
            return;
    }
    scopes_suspend(c);
    g_vk.fn.vkCmdEndRendering(cbuf(c));
    c->rendering = false;
    preserve_attachments(c);
}

static VkFormat format_of(Channel *c, const MimeGpuAttachment *a, bool depth)
{
    if (!a->id)
        return VK_FORMAT_UNDEFINED;
    Texture *t = texture_of(c, a->id, a->surface, depth);
    return t ? t->format : VK_FORMAT_UNDEFINED;
}

static void pass_begin(Channel *c, const MimeGpuPass *p)
{
    end_rendering(c);
    c->pass = *p;
    c->pass_live = true;
    c->pass_samples = 0;
    for (int i = 0; i < ATTACHMENTS; i++) {
        MimeGpuAttachment *a = pass_att(c, i);
        VkFormat f = format_of(c, a, i >= MIME_GPU_MAX_COLORS);
        if (i < MIME_GPU_MAX_COLORS)
            c->pass_color[i] = f;
        else if (i == MIME_GPU_MAX_COLORS)
            c->pass_depth = (format_aspects(f) & VK_IMAGE_ASPECT_DEPTH_BIT) ?
                              f : VK_FORMAT_UNDEFINED;
        else
            c->pass_stencil = (format_aspects(f) & VK_IMAGE_ASPECT_STENCIL_BIT) ?
                                f : VK_FORMAT_UNDEFINED;
        Texture *t = a->id ? texture_of(c, a->id, a->surface, i >= MIME_GPU_MAX_COLORS) : nullptr;
        if (t && !c->pass_samples)
            c->pass_samples = t->samples;
    }
    if (!c->pass_samples)
        c->pass_samples = 1;
    c->st.dirty |= DIRTY_DEPTH | DIRTY_SCISSOR;
}

/* ---------------------------------------------------------------- state */

static VkDescriptorSet allocate_set(Channel *c, VkDescriptorSetLayout layout)
{
    Batch *b = batch(c);
    for (int attempt = 0; attempt < 2; attempt++) {
        if (b->pool_count) {
            VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr,
                                              b->pools[b->pool_count - 1], 1, &layout};
            VkDescriptorSet set;
            if (g_vk.fn.vkAllocateDescriptorSets(g_vk.device, &ai, &set) == VK_SUCCESS)
                return set;
        }
        if (b->pool_count == 16) {
            /* submits the batch and starts another when descriptor capacity is exhausted. */
            commit(c, 0);
            b = batch(c);
        }
        VkDescriptorPool pool = VK_NULL_HANDLE;
        if (c->spare_count) {
            pool = c->spare_pools[--c->spare_count];
        } else {
            VkDescriptorPoolSize sizes[] = {
                {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, SETS_PER_POOL * 4},
                {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, SETS_PER_POOL * 4},
                {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SETS_PER_POOL * 16},
                {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, SETS_PER_POOL * 4},
                {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, SETS_PER_POOL * 4},
                {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, SETS_PER_POOL * 4},
                {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, SETS_PER_POOL * 4},
            };
            VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, SETS_PER_POOL, 7,
                                             sizes};
            if (g_vk.fn.vkCreateDescriptorPool(g_vk.device, &pi, nullptr, &pool) != VK_SUCCESS)
                return VK_NULL_HANDLE;
        }
        b->pools[b->pool_count++] = pool;
    }
    return VK_NULL_HANDLE;
}

/* the texel buffers a sampler or an image of buffer type reads when nothing is bound: zeros. */
static VkBufferView g_dummy_texel[3]; /* float, signed and unsigned. */
static VkBuffer g_dummy_texel_buffer;

static VkBufferView dummy_texel_for(uint32_t gl_type)
{
    switch (gl_type) {
    case 0x8DD0: case 0x905C: return g_dummy_texel[1];
    case 0x8DD8: case 0x9067: return g_dummy_texel[2];
    default: return g_dummy_texel[0];
    }
}

static Texture *dummy_for(uint32_t gl_type)
{
    switch (gl_type) {
    case 0x8B5D: case 0x8B61: case 0x8DC9: case 0x8DD1: return &g_dummy[TEXTURE_1D];
    case 0x8DC0: case 0x8DC3: case 0x8DCE: case 0x8DD6: return &g_dummy[TEXTURE_1D_ARRAY];
    case 0x8DC1: case 0x8DC4: case 0x8DCF: case 0x8DD7: return &g_dummy[TEXTURE_2D_ARRAY];
    case 0x8B60: case 0x8DC5: case 0x8DCC: case 0x8DD4: return &g_dummy[TEXTURE_CUBE];
    case 0x900C: case 0x900D: case 0x900E: case 0x900F: return &g_dummy[TEXTURE_CUBE_ARRAY];
    case 0x8B5F: case 0x8DCB: case 0x8DD3: return &g_dummy[TEXTURE_3D];
    case 0x9108: case 0x9109: case 0x910A: return &g_dummy[TEXTURE_2D_MS];
    default: return &g_dummy[TEXTURE_2D];
    }
}

static VkPipelineStageFlags2 shader_stage_mask(const Program *p,
                                               uint32_t stages)
{
  if (p->compute)
    return VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
  VkPipelineStageFlags2 s = 0;
  if (stages & MIME_SHADER_BIT_VERTEX)
    s |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
  if (stages & MIME_SHADER_BIT_FRAGMENT)
    s |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
  if (stages & MIME_SHADER_BIT_CONTROL)
    s |= VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT;
  if (stages & MIME_SHADER_BIT_EVALUATION)
    s |= VK_PIPELINE_STAGE_2_TESSELLATION_EVALUATION_SHADER_BIT;
  if (stages & MIME_SHADER_BIT_GEOMETRY)
    s |= VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT;
  return s ? s : VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
}

static void prepare_images(Channel *c, Program *p, bool for_graphics,
                           ImageState **feedback, uint32_t *feedback_count)
{
  ImageState *att_imgs[ATTACHMENTS + MIME_GPU_MAX_COLORS];
  uint32_t att_count = 0;
  if (for_graphics && c->pass_live) {
    for (int i = 0; i < ATTACHMENTS; i++) {
      MimeGpuAttachment *a = pass_att(c, i);
      if (!a->id)
        continue;
      Texture *t = texture_of(c, a->id, a->surface, i >= MIME_GPU_MAX_COLORS);
      if (t && t->img && !img_in_list(att_imgs, att_count, t->img))
        att_imgs[att_count++] = t->img;
      if (i < MIME_GPU_MAX_COLORS && a->resolve) {
        Texture *r = texture_of(c, a->resolve, false, false);
        if (r && r->img && !img_in_list(att_imgs, att_count, r->img))
          att_imgs[att_count++] = r->img;
      }
    }
  }

  ImageState *storage_imgs[MIME_GPU_MAX_IMAGES];
  uint32_t storage_count = 0;
  uint32_t fb_count = 0;
  for (uint32_t i = 0; i < p->binding_count; i++) {
    const MimeShaderBinding *m = &p->bindings[i];
    if (m->kind != MIME_SHADER_IMAGE || is_image_buffer(m->gl_type))
      continue;
    for (uint32_t e = 0; e < m->count; e++) {
      uint32_t unit = m->slot + e;
      if (unit >= MIME_GPU_MAX_IMAGES || !c->st.images[unit].id)
        continue;
      Texture *t = texture_of(c, c->st.images[unit].id, false, false);
      if (!t || !t->img || !(t->aspect & VK_IMAGE_ASPECT_COLOR_BIT))
        continue;
      if (!t->img->has_storage) {
        if (c->rendering)
          end_rendering(c);
        texture_upgrade(c, t, true, false);
      }
      if (!img_in_list(storage_imgs, storage_count, t->img) &&
          storage_count < MIME_GPU_MAX_IMAGES)
        storage_imgs[storage_count++] = t->img;
      if (feedback && img_in_list(att_imgs, att_count, t->img) &&
          !img_in_list(feedback, fb_count, t->img))
        feedback[fb_count++] = t->img;
    }
  }

  bool sampled_general = false;
  for (uint32_t i = 0; i < p->binding_count; i++) {
    const MimeShaderBinding *m = &p->bindings[i];
    if (m->kind != MIME_SHADER_TEXTURE)
      continue;
    int stage = (int)(m->binding - 16) / MIME_GPU_MAX_TEXTURES;
    for (uint32_t e = 0; e < m->count; e++) {
      uint32_t unit = m->slot + e;
      if (unit >= MIME_GPU_MAX_TEXTURES)
        continue;
      Binding *b = &c->st.tex[stage][unit];
      if (!b->id)
        continue;
      Texture *t = texture_of(c, b->id, b->surface, false);
      if (!t || !t->img || !t->sampled)
        continue;
      if (feedback && img_in_list(att_imgs, att_count, t->img) &&
          !img_in_list(feedback, fb_count, t->img))
        feedback[fb_count++] = t->img;
      if (img_in_list(storage_imgs, storage_count, t->img) ||
          (feedback && img_in_list(feedback, fb_count, t->img)))
        sampled_general = true;
    }
  }

  if (c->rendering) {
    bool split = false;
    for (uint32_t i = 0; i < storage_count && !split; i++)
      if (storage_imgs[i]->layout != VK_IMAGE_LAYOUT_GENERAL)
        split = true;
    for (uint32_t i = 0; i < fb_count && !split; i++)
      if (feedback[i]->layout != VK_IMAGE_LAYOUT_GENERAL)
        split = true;
    for (uint32_t i = 0; i < p->binding_count && !split; i++) {
      const MimeShaderBinding *m = &p->bindings[i];
      if (m->kind != MIME_SHADER_TEXTURE)
        continue;
      VkPipelineStageFlags2 stage_mask = shader_stage_mask(p, m->stages);
      int stage = (int)(m->binding - 16) / MIME_GPU_MAX_TEXTURES;
      for (uint32_t e = 0; e < m->count && !split; e++) {
        uint32_t unit = m->slot + e;
        if (unit >= MIME_GPU_MAX_TEXTURES)
          continue;
        Binding *b = &c->st.tex[stage][unit];
        if (!b->id)
          continue;
        Texture *t = texture_of(c, b->id, b->surface, false);
        if (!t || !t->img || !t->sampled)
          continue;
        if (img_in_list(storage_imgs, storage_count, t->img) ||
            (feedback && img_in_list(feedback, fb_count, t->img)))
          continue;
        if (t->img->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
            (t->img->write_stage &&
             (t->img->read_stages & stage_mask) != stage_mask))
          split = true;
      }
    }
    if (split)
      end_rendering(c);
  }

  if (!c->rendering) {
    ImageBarrierBatch barriers = {};
    for (uint32_t i = 0; i < storage_count; i++) {
      push_image_barrier(
        c, &barriers, storage_imgs[i], VK_IMAGE_LAYOUT_GENERAL,
        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, false
      );
    }
    for (uint32_t i = 0; i < fb_count; i++) {
      push_image_barrier(
        c, &barriers, feedback[i], VK_IMAGE_LAYOUT_GENERAL,
        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, false
      );
    }
    for (uint32_t i = 0; i < p->binding_count; i++) {
      const MimeShaderBinding *m = &p->bindings[i];
      if (m->kind != MIME_SHADER_TEXTURE)
        continue;
      VkPipelineStageFlags2 stage_mask = shader_stage_mask(p, m->stages);
      int stage = (int)(m->binding - 16) / MIME_GPU_MAX_TEXTURES;
      for (uint32_t e = 0; e < m->count; e++) {
        uint32_t unit = m->slot + e;
        if (unit >= MIME_GPU_MAX_TEXTURES)
          continue;
        Binding *b = &c->st.tex[stage][unit];
        if (!b->id)
          continue;
        Texture *t = texture_of(c, b->id, b->surface, false);
        if (!t || !t->img || !t->sampled)
          continue;
        if (img_in_list(storage_imgs, storage_count, t->img) ||
            (feedback && img_in_list(feedback, fb_count, t->img)))
          continue;
        push_image_barrier(
          c, &barriers, t->img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
          stage_mask, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, false
        );
      }
    }
    flush_image_barriers(c, &barriers);
  }

  VkPipelineStageFlags2 img_write_stage = p->compute ?
    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT :
    VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
  for (uint32_t i = 0; i < storage_count; i++) {
    storage_imgs[i]->write_stage |= img_write_stage;
    storage_imgs[i]->write_access |= VK_ACCESS_2_SHADER_WRITE_BIT;
    storage_imgs[i]->read_stages = 0;
  }
  if (sampled_general || c->st.set_has_general)
    c->st.dirty |= DIRTY_TEXTURES;
  if (feedback_count)
    *feedback_count = fb_count;
}

/* binds textures and named blocks; loose uniforms use a dynamic offset. */
static bool write_set(Channel *c, Program *p, VkBuffer storage)
{
    VkDescriptorSet set = allocate_set(c, p->set_layout);
    if (!set)
        return false;
    VkWriteDescriptorSet writes[1 + MIME_GPU_MAX_UNIFORM_BLOCKS + MIME_GPU_STAGES * MIME_GPU_MAX_TEXTURES +
                                MIME_GPU_MAX_STORAGE_BLOCKS + MIME_GPU_MAX_IMAGES + MIME_GPU_MAX_COUNTER_BUFFERS];
    VkDescriptorBufferInfo buffers[1 + MIME_GPU_MAX_UNIFORM_BLOCKS + MIME_GPU_MAX_STORAGE_BLOCKS +
                                   MIME_GPU_MAX_COUNTER_BUFFERS];
    VkDescriptorImageInfo images[MIME_GPU_STAGES * MIME_GPU_MAX_TEXTURES + MIME_GPU_MAX_IMAGES];
    VkBufferView texels[MIME_GPU_STAGES * MIME_GPU_MAX_TEXTURES + MIME_GPU_MAX_IMAGES];
    uint32_t nw = 0, nb = 0, ni = 0, nt = 0;
    bool any_general = false;
    for (uint32_t i = 0; i < p->binding_count; i++) {
        const MimeShaderBinding *m = &p->bindings[i];
        if (nw == sizeof(writes) / sizeof(writes[0]))
            break;
        VkWriteDescriptorSet *w = &writes[nw];
        *w = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, m->binding, 0, m->count};
        if (m->kind == MIME_SHADER_STORAGE || m->kind == MIME_SHADER_COUNTER) {
            /* a storage buffer nothing is bound to is left unwritten: a program that reads it is undefined as in GL. */
            if (m->slot >= MIME_GPU_MAX_STORAGE_BLOCKS || !c->st.storage[m->slot].size)
                continue;
            uint64_t off, range = c->st.storage[m->slot].size;
            VkBuffer buf = heap(c, &c->st.storage[m->slot].mem, range, &off);
            if (!buf)
                continue;
            if (storage) {
              buf = storage;
              off = c->storage_offsets[m->slot];
            }
            w->descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            buffers[nb] = (VkDescriptorBufferInfo){buf, off, range};
            w->pBufferInfo = &buffers[nb++];
            nw++;
            continue;
        }
        if (m->kind == MIME_SHADER_TEXEL || (m->kind == MIME_SHADER_IMAGE && is_image_buffer(m->gl_type))) {
            bool sampler = m->kind == MIME_SHADER_TEXEL;
            w->descriptorType = sampler ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
            w->pTexelBufferView = &texels[nt];
            int stage = sampler ? (int)(m->binding - 16) / MIME_GPU_MAX_TEXTURES : 0;
            uint32_t first = nt;
            bool any = false;
            for (uint32_t e = 0; e < m->count; e++) {
                uint32_t unit = m->slot + e;
                uint32_t id = 0;
                if (sampler && unit < MIME_GPU_MAX_TEXTURES)
                    id = c->st.tex[stage][unit].id;
                else if (!sampler && unit < MIME_GPU_MAX_IMAGES)
                    id = c->st.images[unit].id;
                Texture *t = id && id < c->textures_cap ? &c->textures[id] : nullptr;
                VkBufferView view = t ? t->buffer_view : VK_NULL_HANDLE;
                any |= view != VK_NULL_HANDLE;
                texels[nt++] = view ? view : dummy_texel_for(m->gl_type);
            }
            if (!sampler && !any) {
                nt = first;
                continue;
            }
            nw++;
            continue;
        }
        if (m->kind == MIME_SHADER_IMAGE) {
            w->descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            w->pImageInfo = &images[ni];
            uint32_t first = ni;
            bool any = false;
            for (uint32_t e = 0; e < m->count; e++) {
                uint32_t unit = m->slot + e;
                VkImageView view = VK_NULL_HANDLE;
                if (unit < MIME_GPU_MAX_IMAGES && c->st.images[unit].id) {
                    const MimeGpuSetImage *im = &c->st.images[unit];
                    Texture *t = texture_of(c, im->id, false, false);
                    if (t && (t->aspect & VK_IMAGE_ASPECT_COLOR_BIT))
                        view = storage_view(t, im->level, im->layer, im->layered != 0);
                }
                any |= view != VK_NULL_HANDLE;
                images[ni++] = (VkDescriptorImageInfo){VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
            }
            if (!any) {
                ni = first;
                continue;
            }
            nw++;
            continue;
        }
        nw++;
        if (m->kind == MIME_SHADER_UNIFORMS) {
            w->descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            buffers[nb] = (VkDescriptorBufferInfo){
              c->uniforms, 0, c->st.uniform_range
            };
            w->pBufferInfo = &buffers[nb++];
        } else if (m->kind == MIME_SHADER_BLOCK) {
            w->descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            /* the stage that uses the block holds its buffer; both stages share the slot. */
            uint32_t index = m->binding - 1;
            const MimeGpuMem *mem = nullptr;
            /* the stages after the vertex one read the buffer the vertex stage has. */
            uint32_t stages = (m->stages & 3) | ((m->stages & ~3u) ? 1u : 0);
            for (int s = 0; s < MIME_GPU_STAGES && !mem; s++)
                if ((stages & (1u << s)) && (c->st.uniform_buffer_mask[s] & (1u << index)))
                    mem = &c->st.uniform_buffers[s][index];
            uint64_t off = 0, range = m->bytes ? m->bytes : 16;
            VkBuffer buf = mem ? heap(c, mem, range, &off) : VK_NULL_HANDLE;
            if (!buf) {
                /* nothing bound reads zeros of the ring's start, as Metal would read nothing defined. */
                buf = c->uniforms;
                off = 0;
            }
            if (index < p->dynamic_blocks) {
              c->st.dynamic[index].buffer = buf;
              c->st.dynamic[index].stages = stages;
              c->st.dynamic[index].range = (uint32_t)range;
              c->st.offsets[index + 1] = (uint32_t)off;
              w->descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
              off = 0;
            }
            buffers[nb] = (VkDescriptorBufferInfo){buf, off, range};
            w->pBufferInfo = &buffers[nb++];
        } else {
            w->descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w->pImageInfo = &images[ni];
            int stage = (m->binding - 16) / MIME_GPU_MAX_TEXTURES;
            for (uint32_t e = 0; e < m->count; e++) {
                uint32_t unit = m->slot + e;
                Binding *b = unit < MIME_GPU_MAX_TEXTURES ? &c->st.tex[stage][unit] : nullptr;
                Texture *t = b && b->id ? texture_of(c, b->id, b->surface, false) : nullptr;
                VkSampler smp = b && b->sampler < c->samplers_cap && c->samplers[b->sampler] ? c->samplers[b->sampler]
                                                                                            : g_default_sampler;
                if (!t || !t->sampled)
                    t = dummy_for(m->gl_type);
                VkImageLayout layout = t->img ? t->img->layout :
                                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                if (layout != VK_IMAGE_LAYOUT_GENERAL)
                  layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                else
                  any_general = true;
                images[ni++] = (VkDescriptorImageInfo){smp, t->sampled, layout};
            }
        }
    }
    g_vk.fn.vkUpdateDescriptorSets(g_vk.device, nw, writes, 0, nullptr);
    c->st.set = set;
    c->st.set_has_general = any_general;
    return true;
}

static bool place_uniforms(Channel *c, Program *p)
{
  if (!p->uniform_size || (c->st.uniforms_placed && c->st.program == p))
    return true;

  uint32_t used = (c->st.uniform_bytes + 15) & ~15u;
  uint32_t need = c->st.draw_uniforms ? p->draw_slots * p->draw_stride :
                                        p->uniform_size;
  if (used < p->uniform_size)
    used = p->uniform_size;
  uint32_t range = MIME_MAX(used, need);
  if (c->st.set && c->st.program == p && c->st.uniform_range >= range)
    range = c->st.uniform_range;
  uint32_t offset;
  uint8_t *dst = ring_alloc_range(c, used, range, &offset, false);
  if (!dst)
    return false;

  memcpy(dst, c->st.uniforms, c->st.uniform_bytes);
  if (used > c->st.uniform_bytes)
    memset(dst + c->st.uniform_bytes, 0, used - c->st.uniform_bytes);
  c->st.offsets[0] = offset;
  c->st.uniforms_placed = true;
  c->st.dirty |= DIRTY_UNIFORMS;

  /* A new dynamic offset can reuse the set if its range still fits. */
  if (c->st.uniform_range != range) {
    c->st.uniform_range = range;
    c->st.dirty |= DIRTY_SET;
  }
  return true;
}

/* Either allocation may start a new batch and invalidate earlier bindings. */
static bool place_resources(Channel *c, Program *p, VkBuffer storage)
{
  for (int attempt = 0; attempt < 3; attempt++) {
    Batch *b = batch(c);
    if (!place_uniforms(c, p))
      continue;

    if ((c->st.dirty & (DIRTY_SET | DIRTY_TEXTURES)) ||
        c->st.program != p || !c->st.set) {
      if (!write_set(c, p, storage))
        return false;
      c->st.program = p;
      c->st.dirty &= ~(DIRTY_SET | DIRTY_TEXTURES);
      c->st.dirty |= DIRTY_BIND;
    }
    if (c->batch == b)
      return true;
  }
  return false;
}

static void bind_resources(Channel *c, VkCommandBuffer cb, Program *p,
                           VkPipelineBindPoint point)
{
  if (p->writes_guest && !c->resident)
    c->batch->writes_guest = true;
  if (p->writes_guest || p->writes_images)
    c->writes |= point == VK_PIPELINE_BIND_POINT_COMPUTE ?
                   WRITE_COMPUTE : WRITE_SHADER;
  uint32_t count = p->dynamic_blocks + (p->uniform_size != 0);
  const uint32_t *offsets = c->st.offsets + !p->uniform_size;
  g_vk.fn.vkCmdBindDescriptorSets(cb, point, p->layout, 0, 1, &c->st.set,
                                  count, offsets);
}

/* reacquires sampled and attached surfaces from the presenter before recording. */
static void prepare_surfaces(Channel *c)
{
    bool acquire = false;
    if (c->pass_live) {
        for (int i = 0; i < ATTACHMENTS; i++) {
            MimeGpuAttachment *a = pass_att(c, i);
            if (a->id && a->surface && a->id < c->surfaces_cap && c->surfaces[a->id].presented)
                acquire = true;
        }
    }
    for (int s = 0; s < MIME_GPU_STAGES; s++)
        for (uint32_t m = c->st.tex_mask[s], i; m; m &= m - 1) {
            i = (uint32_t)__builtin_ctz(m);
            Binding *b = &c->st.tex[s][i];
            if (b->surface && b->id < c->surfaces_cap && c->surfaces[b->id].presented)
                acquire = true;
        }
    /* a layout transition cannot touch an active render pass's attachments. */
    if (acquire && c->rendering)
        end_rendering(c);
    if (c->pass_live) {
        for (int i = 0; i < ATTACHMENTS; i++) {
            MimeGpuAttachment *a = pass_att(c, i);
            if (a->id)
                use_surface(c, a->id, a->surface);
        }
    }
    for (int s = 0; s < MIME_GPU_STAGES; s++)
        for (uint32_t m = c->st.tex_mask[s], i; m; m &= m - 1) {
            i = (uint32_t)__builtin_ctz(m);
            Binding *b = &c->st.tex[s][i];
            if (b->surface && b->id < c->surfaces_cap && c->surfaces[b->id].presented)
                use_surface(c, b->id, true);
        }
}

static bool flush_state(Channel *c)
{
    Pipeline *pl = &c->pipelines[c->st.pipeline_id];
    if (!pl->valid || !pl->program)
        return false;
    prepare_surfaces(c);
    bool clamp = !(c->st.raster.depth_clip & 1);
    VkPipeline pipeline = pipeline_variant(
      pl, c->st.raster.fill, clamp, c->st.raster.zero_to_one,
      c->st.draw_uniforms, c->st.robust_vertex
    );
    if (!pipeline)
        return false;
    ImageState *feedback[ATTACHMENTS + MIME_GPU_MAX_COLORS];
    uint32_t feedback_count = 0;
    prepare_images(c, pl->program, true, feedback, &feedback_count);
    /* A full uniform ring or descriptor pool can end rendering here. */
    if (!place_resources(c, pl->program, VK_NULL_HANDLE) ||
        !begin_rendering_ex(c, false, feedback, feedback_count))
        return false;
    VkCommandBuffer cb = cbuf(c);
    uint32_t d = c->st.dirty;
    if (pipeline != c->st.bound) {
        g_vk.fn.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        c->st.bound = pipeline;
        c->st.bound_robust = c->st.robust_vertex;
        c->st.topology = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
        c->st.program = pl->program;
        d |= DIRTY_BIND;
        /* A masked clear unbinds the draw pipeline. Resume only at the
         * next draw so consecutive clears cannot consume the query pool. */
        if (c->active_query_count)
            scopes_resume(c);
    }
    xfb_enter(c);
    if (d & (DIRTY_DEPTH | DIRTY_PIPELINE)) {
        const MimeGpuDepthStencilCreate *ds = &c->st.depth;
        bool has_depth = c->pass_depth != VK_FORMAT_UNDEFINED, has_stencil = c->pass_stencil != VK_FORMAT_UNDEFINED;
        g_vk.fn.vkCmdSetDepthTestEnable(cb, has_depth && c->st.has_depth);
        g_vk.fn.vkCmdSetDepthWriteEnable(cb, has_depth && c->st.has_depth && ds->depth_write);
        g_vk.fn.vkCmdSetDepthCompareOp(cb, c->st.has_depth ? (VkCompareOp)ds->depth_func : VK_COMPARE_OP_ALWAYS);
        bool stencil = has_stencil && c->st.has_depth && ds->stencil;
        g_vk.fn.vkCmdSetStencilTestEnable(cb, stencil);
        const MimeGpuStencilFace *faces[2] = {&ds->front, &ds->back};
        for (int f = 0; f < 2; f++) {
            VkStencilFaceFlags face = f ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT;
            const MimeGpuStencilFace *s = faces[f];
            g_vk.fn.vkCmdSetStencilOp(cb, face, (VkStencilOp)s->fail, (VkStencilOp)s->pass, (VkStencilOp)s->depth_fail,
                                      stencil ? (VkCompareOp)s->func : VK_COMPARE_OP_ALWAYS);
            g_vk.fn.vkCmdSetStencilCompareMask(cb, face, s->read_mask);
            g_vk.fn.vkCmdSetStencilWriteMask(cb, face, stencil ? s->write_mask : 0);
        }
        g_vk.fn.vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_BIT, c->st.front_ref);
        g_vk.fn.vkCmdSetStencilReference(cb, VK_STENCIL_FACE_BACK_BIT, c->st.back_ref);
    }
    if (d & DIRTY_RASTER) {
        const MimeGpuSetRaster *r = &c->st.raster;
        g_vk.fn.vkCmdSetCullMode(cb, (VkCullModeFlags)r->cull);
        /* both count windings on the framebuffer, where rows run the same way here. */
        g_vk.fn.vkCmdSetFrontFace(cb, r->winding ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE);
        g_vk.fn.vkCmdSetRasterizerDiscardEnable(cb, (r->depth_clip & 2) != 0);
        float lw = 1.0f;
        if (g_wide_lines && r->line_width > 0.0f) {
            lw = r->line_width;
            if (lw < g_props.limits.lineWidthRange[0])
                lw = g_props.limits.lineWidthRange[0];
            if (lw > g_props.limits.lineWidthRange[1])
                lw = g_props.limits.lineWidthRange[1];
        }
        g_vk.fn.vkCmdSetLineWidth(cb, lw);
        bool bias = r->depth_bias != 0.0f || r->slope_scale != 0.0f;
        g_vk.fn.vkCmdSetDepthBiasEnable(cb, bias);
        if (bias)
            g_vk.fn.vkCmdSetDepthBias(cb, r->depth_bias, r->bias_clamp, r->slope_scale);
        if (g_polygon_mode)
            g_vk.fn.vkCmdSetPolygonModeEXT(cb, vk_polygon_mode(r->fill));
        if (g_depth_clamp)
            g_vk.fn.vkCmdSetDepthClampEnableEXT(cb, clamp);
    }
    if (pl->program->uses_clip_mask && (d & (DIRTY_RASTER | DIRTY_SET | DIRTY_BIND))) {
        uint32_t mask = c->st.raster.clip_mask;
        g_vk.fn.vkCmdPushConstants(cb, pl->program->layout, pl->program->clip_stage, 0, sizeof(mask), &mask);
    }
    if (d & DIRTY_VIEWPORT) {
        VkViewport vs[MIME_GPU_MAX_VIEWPORTS];
        for (uint32_t i = 0; i < g_viewports; i++) {
            vs[i] = (c->st.viewport_own_mask & (1u << i)) ? c->st.viewport_own[i] : c->st.viewport;
            if (vs[i].width <= 0)
                vs[i].width = 1;
            if (vs[i].height == 0)
                vs[i].height = 1;
        }
        g_vk.fn.vkCmdSetViewport(cb, 0, g_viewports, vs);
    }
    if (d & DIRTY_SCISSOR) {
        VkRect2D rects[MIME_GPU_MAX_VIEWPORTS];
        for (uint32_t i = 0; i < g_viewports; i++) {
            bool own = (c->st.scissor_own_mask & (1u << i)) != 0;
            const MimeGpuRect *sc = own ? &c->st.scissor_own[i] : &c->st.scissor;
            rects[i] = bounded_scissor(c->render_extent, (own || c->st.has_scissor) ? sc : nullptr);
        }
        g_vk.fn.vkCmdSetScissor(cb, 0, g_viewports, rects);
    }
    if (d & DIRTY_BLEND)
        g_vk.fn.vkCmdSetBlendConstants(cb, c->st.blend);
    if (d & DIRTY_VB) {
        for (uint32_t m = c->st.vb_mask, i; m; m &= m - 1) {
            i = (uint32_t)__builtin_ctz(m);
            uint64_t off;
            VkBuffer buf = geometry_buffer(c, &c->st.vb[i], 0, &off);
            if (buf) {
                VkDeviceSize o = off;
                g_vk.fn.vkCmdBindVertexBuffers(cb, i, 1, &buf, &o);
            }
        }
    }
    if (d & (DIRTY_BIND | DIRTY_UNIFORMS))
      bind_resources(c, cb, pl->program, VK_PIPELINE_BIND_POINT_GRAPHICS);
    c->st.dirty = 0;
    return true;
}

/* ---------------------------------------------------------------- clears */

static VkPipeline clear_pipeline(Channel *c, uint32_t color_mask, bool depth, bool stencil)
{
    uint64_t key = (uint64_t)c->pass_depth | (uint64_t)c->pass_stencil << 12 | (uint64_t)c->pass_samples << 24 |
                   (uint64_t)color_mask << 32 | (uint64_t)depth << 40 | (uint64_t)stencil << 41;
    for (int i = 0; i < MIME_GPU_MAX_COLORS; i++)
        key ^= (uint64_t)c->pass_color[i] * (0x9E3779B97F4A7C15ull >> i);
    for (int i = 0; i < 16; i++)
        if (c->clear_pipelines[i] && c->clear_keys[i] == key)
            return c->clear_pipelines[i];
    if (!c->clear_layout) {
        VkPushConstantRange range = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32};
        VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 0, nullptr, 1, &range};
        if (g_vk.fn.vkCreatePipelineLayout(g_vk.device, &li, nullptr, &c->clear_layout) != VK_SUCCESS)
            return VK_NULL_HANDLE;
    }
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, g_clear_vs, "main"},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, g_clear_fs, "main"},
    };
    VkPipelineVertexInputStateCreateInfo vertex = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                       nullptr, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportDepthClipControlCreateInfoEXT clip = {
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT, nullptr, VK_FALSE};
    VkPipelineViewportStateCreateInfo viewport = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                  g_clip_control ? &clip : nullptr, 0, 1, nullptr, 1, nullptr};
    VkPipelineRasterizationStateCreateInfo raster = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                     .lineWidth = 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, nullptr, 0,
                                               (VkSampleCountFlagBits)c->pass_samples};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState blend[MIME_GPU_MAX_COLORS] = {};
    for (int i = 0; i < MIME_GPU_MAX_COLORS; i++)
        blend[i].colorWriteMask = c->pass_color[i] ? write_mask((uint8_t)color_mask) : 0;
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, nullptr, 0,
                                              VK_FALSE, VK_LOGIC_OP_COPY, MIME_GPU_MAX_COLORS, blend};
    VkDynamicState dyn[24];
    VkPipelineDynamicStateCreateInfo dynamic = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0,
                                                dynamic_count(), dynamic_states(dyn)};
    VkPipelineRobustnessCreateInfoEXT robust_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT,
      .storageBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .uniformBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .vertexInputs = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DISABLED_EXT
    };
    VkPipelineRenderingCreateInfo rendering = {
      VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
      g_pipeline_robustness ? &robust_info : nullptr, 0,
      MIME_GPU_MAX_COLORS, c->pass_color, c->pass_depth, c->pass_stencil
    };
    VkGraphicsPipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering,
        .stageCount = 2,
        .pStages = stages,
        .pVertexInputState = &vertex,
        .pInputAssemblyState = &assembly,
        .pViewportState = &viewport,
        .pRasterizationState = &raster,
        .pMultisampleState = &ms,
        .pDepthStencilState = &ds,
        .pColorBlendState = &cb,
        .pDynamicState = &dynamic,
        .layout = c->clear_layout,
    };
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (g_vk.fn.vkCreateGraphicsPipelines(g_vk.device, g_cache, 1, &info, nullptr, &pipeline) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    pipeline_cache_built();
    int victim = (int)(key % 16);
    if (c->clear_pipelines[victim])
        defer(c, (Garbage){.pipeline = c->clear_pipelines[victim]});
    c->clear_pipelines[victim] = pipeline;
    c->clear_keys[victim] = key;
    return pipeline;
}

static void clear(Channel *c, const MimeGpuClear *cl)
{
    if (!c->pass_live)
        return;
    uint32_t mask = cl->mask;
    bool any_color = false;
    for (int i = 0; i < MIME_GPU_MAX_COLORS; i++)
        any_color |= c->pass_color[i] != VK_FORMAT_UNDEFINED;
    if (!any_color || !cl->color_mask)
        mask &= ~MIME_GPU_CLEAR_COLOR;
    if (!c->pass_depth)
        mask &= ~MIME_GPU_CLEAR_DEPTH;
    if (!c->pass_stencil)
        mask &= ~MIME_GPU_CLEAR_STENCIL;
    if (!mask)
        return;
    bool whole = !c->st.has_scissor || (c->st.scissor.x <= 0 && c->st.scissor.y <= 0 &&
                                        (int64_t)c->st.scissor.x + c->st.scissor.width >= c->pass.width &&
                                        (int64_t)c->st.scissor.y + c->st.scissor.height >= c->pass.height);
    bool full_color = !(mask & MIME_GPU_CLEAR_COLOR) || (cl->color_mask & 0xF) == 0xF;
    bool full_stencil = !(mask & MIME_GPU_CLEAR_STENCIL) || (cl->stencil_write_mask & 0xFF) == 0xFF;
    /* before rendering opens, a clear of whole attachments is their load action. */
    if (!c->rendering && whole && full_color && full_stencil) {
        for (int i = 0; i < MIME_GPU_MAX_COLORS; i++) {
            if ((mask & MIME_GPU_CLEAR_COLOR) && c->pass.color[i].id) {
                c->pass.color[i].load = LOAD_CLEAR;
                memcpy(c->pass.clear_color[i], cl->color, sizeof(cl->color));
            }
        }
        if (mask & MIME_GPU_CLEAR_DEPTH) {
            c->pass.depth.load = LOAD_CLEAR;
            c->pass.clear_depth = cl->depth;
        }
        if (mask & MIME_GPU_CLEAR_STENCIL) {
            c->pass.stencil.load = LOAD_CLEAR;
            c->pass.clear_stencil = cl->stencil;
        }
        return;
    }
    if (!begin_rendering(c))
        return;
    VkCommandBuffer cb = cbuf(c);
    VkClearRect rect = {bounded_scissor(c->render_extent, c->st.has_scissor ? &c->st.scissor : nullptr), 0, 1};
    if (!rect.rect.extent.width || !rect.rect.extent.height)
        return;
    if (full_color && full_stencil) {
        VkClearAttachment atts[ATTACHMENTS];
        uint32_t n = 0;
        if (mask & MIME_GPU_CLEAR_COLOR)
            for (uint32_t i = 0; i < MIME_GPU_MAX_COLORS; i++)
                if (c->pass_color[i]) {
                    atts[n] = (VkClearAttachment){VK_IMAGE_ASPECT_COLOR_BIT, i};
                    memcpy(atts[n++].clearValue.color.float32, cl->color, sizeof(cl->color));
                }
        VkImageAspectFlags ds = ((mask & MIME_GPU_CLEAR_DEPTH) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
                                ((mask & MIME_GPU_CLEAR_STENCIL) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        if (ds) {
            atts[n] = (VkClearAttachment){ds, 0};
            atts[n].clearValue.depthStencil = (VkClearDepthStencilValue){cl->depth, cl->stencil};
            n++;
        }
        if (n)
            g_vk.fn.vkCmdClearAttachments(cb, n, atts, 1, &rect);
        return;
    }
    /* a masked clear draws through the scissor. */
    VkPipeline ps = clear_pipeline(c, (mask & MIME_GPU_CLEAR_COLOR) ? cl->color_mask : 0, (mask & MIME_GPU_CLEAR_DEPTH) != 0,
                                   (mask & MIME_GPU_CLEAR_STENCIL) != 0);
    if (!ps)
        return;
    /* Stop feedback before rebinding the pipeline. No query counts a clear. */
    bool interrupted_xfb = c->xfb.inside;
    scopes_suspend(c);
    g_vk.fn.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, ps);
    c->st.bound = VK_NULL_HANDLE;
    VkViewport vp = {0, 0, (float)c->render_extent.width, (float)c->render_extent.height, 0, 1};
    g_vk.fn.vkCmdSetViewport(cb, 0, 1, &vp);
    g_vk.fn.vkCmdSetScissor(cb, 0, 1, &rect.rect);
    g_vk.fn.vkCmdSetCullMode(cb, VK_CULL_MODE_NONE);
    g_vk.fn.vkCmdSetFrontFace(cb, VK_FRONT_FACE_COUNTER_CLOCKWISE);
    g_vk.fn.vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    g_vk.fn.vkCmdSetPrimitiveRestartEnable(cb, VK_FALSE);
    g_vk.fn.vkCmdSetRasterizerDiscardEnable(cb, VK_FALSE);
    g_vk.fn.vkCmdSetLineWidth(cb, 1.0f);
    g_vk.fn.vkCmdSetDepthBiasEnable(cb, VK_FALSE);
    g_vk.fn.vkCmdSetDepthTestEnable(cb, (mask & MIME_GPU_CLEAR_DEPTH) != 0);
    g_vk.fn.vkCmdSetDepthWriteEnable(cb, (mask & MIME_GPU_CLEAR_DEPTH) != 0);
    g_vk.fn.vkCmdSetDepthCompareOp(cb, VK_COMPARE_OP_ALWAYS);
    g_vk.fn.vkCmdSetStencilTestEnable(cb, (mask & MIME_GPU_CLEAR_STENCIL) != 0);
    g_vk.fn.vkCmdSetStencilOp(cb, VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE,
                              VK_STENCIL_OP_REPLACE, VK_COMPARE_OP_ALWAYS);
    g_vk.fn.vkCmdSetStencilCompareMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
    g_vk.fn.vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, cl->stencil_write_mask);
    g_vk.fn.vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, cl->stencil);
    if (g_polygon_mode)
        g_vk.fn.vkCmdSetPolygonModeEXT(cb, VK_POLYGON_MODE_FILL);
    if (g_depth_clamp)
        g_vk.fn.vkCmdSetDepthClampEnableEXT(cb, VK_FALSE);
    float push[8] = {cl->color[0], cl->color[1], cl->color[2], cl->color[3], cl->depth};
    g_vk.fn.vkCmdPushConstants(cb, c->clear_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                               sizeof(push), push);
    g_vk.fn.vkCmdDraw(cb, 3, 1, 0, 0);
    c->st.dirty |= DIRTY_STATE | DIRTY_BIND;
    /* The next pass_barrier must cover counter and vertex reads outside rendering. */
    if (interrupted_xfb)
        end_rendering(c);
}

/* ---------------------------------------------------------------- blits */

static bool local_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *out, Alloc *allocation);

static bool can_blit(VkFormat format, VkFormatFeatureFlags need)
{
    VkFormatProperties props;
    g_vk.fn.vkGetPhysicalDeviceFormatProperties(g_vk.physical_device, format, &props);
    return (props.optimalTilingFeatures & need) == need;
}

static bool blit_images(Channel *c, const MimeGpuBlit *b, Texture *src, Texture *dst, VkImageAspectFlags aspect)
{
    bool depth = !(aspect & VK_IMAGE_ASPECT_COLOR_BIT);
    int32_t sw = b->src_x1 - b->src_x0, sh = b->src_y1 - b->src_y0;
    int32_t dw = b->dst_x1 - b->dst_x0, dh = b->dst_y1 - b->dst_y0;
    bool copy = sw == dw && sh == dh && sw > 0 && sh > 0 && src->format == dst->format;
    if (g_wave4_formats && !copy && (dst->samples != 1 ||
        !can_blit(src->format, VK_FORMAT_FEATURE_BLIT_SRC_BIT |
                  (b->linear && !depth ? VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT : 0)) ||
        !can_blit(dst->format, VK_FORMAT_FEATURE_BLIT_DST_BIT)))
        return false;
    bool same_img = src->img == dst->img;
    VkImageLayout src_layout = same_img ? VK_IMAGE_LAYOUT_GENERAL :
                                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkImageLayout dst_layout = same_img ? VK_IMAGE_LAYOUT_GENERAL :
                                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ImageBarrierBatch barriers = {};
    if (same_img) {
      push_image_barrier(
        c, &barriers, src->img, VK_IMAGE_LAYOUT_GENERAL,
        VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
        VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT, false
      );
    }
    else {
      push_image_barrier(
        c, &barriers, src->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
        false
      );
      push_image_barrier(
        c, &barriers, dst->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        false
      );
    }
    flush_image_barriers(c, &barriers);
    VkImageSubresourceLayers ss = {aspect, src->base_level + b->src.level, src->base_layer + b->src.slice, 1},
                             ds = {aspect, dst->base_level + b->dst.level, dst->base_layer + b->dst.slice, 1};
    /* A 3D subresource has a single array layer. Its slice is a Z offset. */
    int32_t sz = 0, dz = 0;
    if (g_wave4_formats && src->type == TEXTURE_3D) {
        ss.baseArrayLayer = 0;
        sz = (int32_t)b->src.slice;
    }
    if (g_wave4_formats && dst->type == TEXTURE_3D) {
        ds.baseArrayLayer = 0;
        dz = (int32_t)b->dst.slice;
    }
    VkCommandBuffer cb = cbuf(c);
    if (sw == dw && sh == dh && sw > 0 && sh > 0 && src->samples == dst->samples && src->format == dst->format) {
        VkImageCopy region = {ss, {b->src_x0, b->src_y0, sz}, ds, {b->dst_x0, b->dst_y0, dz}, {(uint32_t)sw, (uint32_t)sh, 1}};
        g_vk.fn.vkCmdCopyImage(cb, src->image, src_layout, dst->image, dst_layout, 1, &region);
    }
    else if (src->samples > 1 && dst->samples == 1 && !depth) {
        if (!sw || !sh || dw <= 0 || dh <= 0 || (!g_wave4_formats && (sw < 0 || sh < 0)))
            return false;
        if (src->format == dst->format && sw == dw && sh == dh) {
            /* resolve into the destination rectangle, whose offset need not be zero. */
            VkImageResolve region = {ss, {b->src_x0, b->src_y0, sz}, ds, {b->dst_x0, b->dst_y0, dz},
                                     {(uint32_t)sw, (uint32_t)sh, 1}};
            g_vk.fn.vkCmdResolveImage(cb, src->image, src_layout, dst->image, dst_layout, 1, &region);
        }
        else {
            /*
             * Vulkan resolves only matching formats and extents; resolve the source rectangle to a temporary
             * source-format image, then convert and scale it with a blit.
             */
            Texture tmp;
            int32_t w = abs(sw), h = abs(sh);
            int32_t x = MIME_MIN(b->src_x0, b->src_x1), y = MIME_MIN(b->src_y0, b->src_y1);
            if (!texture_make(&tmp, TEXTURE_2D, src->mtl_format, (uint32_t)w, (uint32_t)h, 1, 1, 1, false))
                return false;
            transition_image(c, tmp.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                             VK_ACCESS_2_TRANSFER_WRITE_BIT, true);
            VkImageSubresourceLayers whole = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            VkImageResolve region = {ss, {x, y, 0}, whole, {0, 0, 0}, {(uint32_t)w, (uint32_t)h, 1}};
            g_vk.fn.vkCmdResolveImage(cb, src->image, src_layout, tmp.image,
                                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            tmp.img->write_stage = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
            tmp.img->write_access = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            transition_image(c, tmp.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                             VK_ACCESS_2_TRANSFER_READ_BIT, false);
            VkImageBlit copy = {whole, {{b->src_x0 - x, b->src_y0 - y, 0},
                                         {b->src_x1 - x, b->src_y1 - y, 1}}, ds,
                                {{b->dst_x0, b->dst_y0, dz}, {b->dst_x1, b->dst_y1, dz + 1}}};
            g_vk.fn.vkCmdBlitImage(cb, tmp.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   dst->image, dst_layout, 1, &copy,
                                   !b->linear ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
            texture_free(c, &tmp);
        }
    }
    else if (src->samples == 1 && dst->samples == 1) {
        /* a stretch, mirrored when the rectangles run opposite ways. */
        VkImageBlit region = {ss, {{b->src_x0, b->src_y0, sz}, {b->src_x1, b->src_y1, sz + 1}}, ds,
                              {{b->dst_x0, b->dst_y0, dz}, {b->dst_x1, b->dst_y1, dz + 1}}};
        g_vk.fn.vkCmdBlitImage(cb, src->image, src_layout, dst->image, dst_layout, 1, &region,
                               depth || !b->linear ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    }
    else {
        return false;
    }
    dst->img->write_stage = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    dst->img->write_access = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    dst->img->read_stages = 0;
    c->writes |= WRITE_TRANSFER;
    return true;
}

typedef struct Region {
  int32_t x, y;
  uint32_t width, height;
} Region;

/* The first sample of every pixel. */
static bool depth_resolve(Channel *c, Texture *src,
                          const MimeGpuAttachment *from, Texture *dst,
                          const MimeGpuAttachment *to, VkImageAspectFlags aspect,
                          Region area)
{
  if (!g_ds_resolve)
      return false;
  VkImageView view = attachment_view(src, from->level, from->slice);
  VkImageView result = attachment_view(dst, to->level, to->slice);
  if (!view || !result)
    return false;

  VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
  VkAccessFlags2 access = VK_ACCESS_2_MEMORY_READ_BIT |
                          VK_ACCESS_2_MEMORY_WRITE_BIT;
  ImageBarrierBatch barriers = {};
  push_image_barrier(c, &barriers, src->img, VK_IMAGE_LAYOUT_GENERAL,
                     stages, access, false);
  push_image_barrier(c, &barriers, dst->img, VK_IMAGE_LAYOUT_GENERAL,
                     stages, access, false);
  flush_image_barriers(c, &barriers);

  VkRenderingAttachmentInfo part = {
    .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
    .imageView = view,
    .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
    .resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT,
    .resolveImageView = result,
    .resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL,
    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
    .storeOp = VK_ATTACHMENT_STORE_OP_STORE
  };
  VkRenderingInfo info = {
    .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
    .renderArea = {{area.x, area.y}, {area.width, area.height}},
    .layerCount = 1,
    .pDepthAttachment = aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? &part : nullptr,
    .pStencilAttachment = aspect & VK_IMAGE_ASPECT_STENCIL_BIT ? &part :
                                                                 nullptr
  };
  g_vk.fn.vkCmdBeginRendering(cbuf(c), &info);
  g_vk.fn.vkCmdEndRendering(cbuf(c));
  dst->img->write_stage = stages;
    dst->img->write_access = VK_ACCESS_2_MEMORY_WRITE_BIT;
    dst->img->read_stages = 0;
    c->writes |= WRITE_ALL;
  barrier(c);
    return true;
}

/* Copy only matching numeric representations. A packed depth aspect
 * occupies four bytes in a buffer, while its stencil occupies one. */
static VkFormat depth_plane(VkFormat format)
{
    if (format == VK_FORMAT_D24_UNORM_S8_UINT) return VK_FORMAT_X8_D24_UNORM_PACK32;
    if (format == VK_FORMAT_D32_SFLOAT_S8_UINT) return VK_FORMAT_D32_SFLOAT;
    return format;
}

static bool copy_planes(Channel *c, Texture *src, const MimeGpuAttachment *from,
                        Texture *dst, VkImageAspectFlags aspects, Region area)
{
    if ((aspects & VK_IMAGE_ASPECT_DEPTH_BIT) && depth_plane(src->format) != depth_plane(dst->format))
        return false;
    uint64_t row = (uint64_t)area.width * ((aspects & VK_IMAGE_ASPECT_DEPTH_BIT) ? 4 : 1);
    if (!row || row > LARGE_BYTES)
        return false;
    uint32_t rows = (uint32_t)MIME_MIN(LARGE_BYTES / row, area.height);
    VkBuffer buffer;
    Alloc memory;
    if (!local_buffer(row * rows, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                      &buffer, &memory))
        return false;
    transition_image(c, src->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, false);
    transition_image(c, dst->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                     aspects == dst->aspect);
    for (unsigned i = 0; i < 2; i++) {
        VkImageAspectFlags bit = i ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
        if (!(aspects & bit))
            continue;
        for (uint32_t y = 0; y < area.height; y += rows) {
            VkBufferImageCopy region = {
                .imageSubresource = {bit, src->base_level + from->level, src->base_layer + from->slice, 1},
                .imageOffset = {area.x, area.y + (int32_t)y, 0},
                .imageExtent = {area.width, MIME_MIN(rows, area.height - y), 1}
            };
            if (src->type == TEXTURE_3D) {
                region.imageSubresource.baseArrayLayer = 0;
                region.imageOffset.z = (int32_t)from->slice;
            }
            barrier(c);
            g_vk.fn.vkCmdCopyImageToBuffer(cbuf(c), src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                           buffer, 1, &region);
            c->writes |= WRITE_TRANSFER;
            barrier(c);
            region.imageSubresource = (VkImageSubresourceLayers){bit, 0, 0, 1};
            region.imageOffset = (VkOffset3D){0, (int32_t)y, 0};
            g_vk.fn.vkCmdCopyBufferToImage(cbuf(c), buffer, dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                           1, &region);
            c->writes |= WRITE_TRANSFER;
        }
    }
    dst->img->write_stage = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    dst->img->write_access = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    dst->img->read_stages = 0;
    defer(c, (Garbage){.buffer = buffer, .mem = memory});
    return true;
}

static bool depth_blit(Channel *c, const MimeGpuBlit *b, Texture *src, Texture *dst, VkImageAspectFlags aspects)
{
    int32_t x = MIME_MIN(b->src_x0, b->src_x1), y = MIME_MIN(b->src_y0, b->src_y1);
    Region area = {x, y, (uint32_t)abs(b->src_x1 - b->src_x0), (uint32_t)abs(b->src_y1 - b->src_y0)};
    MimeGpuBlit move = *b;
    Texture resolved = {}, converted = {};
    bool ok = false;
    if (src->samples > 1) {
        if (src->format == dst->format && b->src_x0 == b->dst_x0 && b->src_x1 == b->dst_x1 &&
            b->src_y0 == b->dst_y0 && b->src_y1 == b->dst_y1)
            return depth_resolve(c, src, &b->src, dst, &b->dst, aspects, area);
        if (!texture_make(&resolved, TEXTURE_2D, src->mtl_format, src->width, src->height, 1, 1, 1, true))
            return false;
        move.src = (MimeGpuAttachment){};
        if (!depth_resolve(c, src, &b->src, &resolved, &move.src, aspects, area))
            goto done;
        src = &resolved;
    }
    if (src->format != dst->format) {
        if (!texture_make(&converted, TEXTURE_2D, dst->mtl_format, area.width, area.height, 1, 1, 1, false) ||
            !copy_planes(c, src, &move.src, &converted, aspects, area))
            goto done;
        src = &converted;
        move.src = (MimeGpuAttachment){};
        move.src_x0 -= x;
        move.src_x1 -= x;
        move.src_y0 -= y;
        move.src_y1 -= y;
    }
    ok = blit_images(c, &move, src, dst, aspects);
done:
    if (resolved.img) texture_free(c, &resolved);
    if (converted.img) texture_free(c, &converted);
    return ok;
}

static bool valid_rectangle(Texture *t, MimeGpuAttachment a, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    if (!t || !t->img || a.level >= t->levels || a.level >= 32 ||
        a.slice >= (t->type == TEXTURE_3D ? MIME_MAX(1u, t->depth >> a.level) : t->layers) ||
        x0 < 0 || x1 < 0 || y0 < 0 || y1 < 0 || x0 == x1 || y0 == y1)
        return false;
    return (uint32_t)MIME_MAX(x0, x1) <= MIME_MAX(1u, t->width >> a.level) &&
           (uint32_t)MIME_MAX(y0, y1) <= MIME_MAX(1u, t->height >> a.level);
}

static bool blit(Channel *c, const MimeGpuBlit *b)
{
    end_rendering(c);
    bool depth = (b->mask & (MIME_GPU_CLEAR_DEPTH | MIME_GPU_CLEAR_STENCIL)) != 0;
    Texture *src = texture_of(c, b->src.id, b->src.surface, depth);
    Texture *dst = texture_of(c, b->dst.id, b->dst.surface, depth);
    if (!g_wave4_formats) {
        if (!src || !dst || b->src.level >= src->levels || b->dst.level >= dst->levels)
            return false;
        use_surface(c, b->src.id, b->src.surface);
        use_surface(c, b->dst.id, b->dst.surface);
        barrier(c);
        VkImageAspectFlags planes = VK_IMAGE_ASPECT_COLOR_BIT;
        if (depth) {
            planes = ((b->mask & MIME_GPU_CLEAR_DEPTH ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
                      (b->mask & MIME_GPU_CLEAR_STENCIL ? VK_IMAGE_ASPECT_STENCIL_BIT : 0)) &
                     src->aspect & dst->aspect;
        }
        return planes && blit_images(c, b, src, dst, planes);
    }
    if (!valid_rectangle(src, b->src, b->src_x0, b->src_y0, b->src_x1, b->src_y1) ||
        !valid_rectangle(dst, b->dst, b->dst_x0, b->dst_y0, b->dst_x1, b->dst_y1))
        return false;
    VkImageAspectFlags aspect = depth ?
        ((b->mask & MIME_GPU_CLEAR_DEPTH ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
         (b->mask & MIME_GPU_CLEAR_STENCIL ? VK_IMAGE_ASPECT_STENCIL_BIT : 0)) : VK_IMAGE_ASPECT_COLOR_BIT;
    if ((aspect & src->aspect & dst->aspect) != aspect ||
        (dst->samples > 1 && (dst->samples != src->samples || src->format != dst->format)))
        return false;
    if (src->img == dst->img && src->base_level + b->src.level == dst->base_level + b->dst.level &&
        src->base_layer + b->src.slice == dst->base_layer + b->dst.slice &&
        MIME_MIN(b->src_x0, b->src_x1) < MIME_MAX(b->dst_x0, b->dst_x1) &&
        MIME_MIN(b->dst_x0, b->dst_x1) < MIME_MAX(b->src_x0, b->src_x1) &&
        MIME_MIN(b->src_y0, b->src_y1) < MIME_MAX(b->dst_y0, b->dst_y1) &&
        MIME_MIN(b->dst_y0, b->dst_y1) < MIME_MAX(b->src_y0, b->src_y1))
        return false;
    use_surface(c, b->src.id, b->src.surface);
    use_surface(c, b->dst.id, b->dst.surface);
    barrier(c);
    if (depth && dst->samples == 1 && (src->samples > 1 || src->format != dst->format))
        return depth_blit(c, b, src, dst, aspect);
    return blit_images(c, b, src, dst, aspect);
}

/* ---------------------------------------------------------------- execution */

static bool draw_ready(Channel *c)
{
    if (!c->pass_live || !c->st.pipeline_id)
        return false;
    if (c->rendering && !c->st.dirty && c->st.bound && !c->xfb.requested &&
        c->st.bound_robust == c->st.robust_vertex)
        return true;
    return flush_state(c);
}

static void set_topology(Channel *c, uint32_t primitive)
{
  VkPrimitiveTopology t = primitive <= 10 ? (VkPrimitiveTopology)primitive
                                        : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  if (c->st.topology == t)
    return;

  c->st.topology = t;
  VkCommandBuffer cb = cbuf(c);
  g_vk.fn.vkCmdSetPrimitiveTopology(cb, t);
  bool strip = t == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP ||
               t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP ||
               t == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY ||
               t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
  g_vk.fn.vkCmdSetPrimitiveRestartEnable(cb, strip);
}

typedef struct DrawGroup {
  uint32_t step, limit;
  uint32_t uniform_bytes, stride;
} DrawGroup;

/* The only intervening state allowed is a complete uniform update. */
static DrawGroup draw_group(Channel *c, const MimeGpuCmd *cmd,
                            uint32_t available, uint32_t size)
{
  DrawGroup group = {size, 1};
  if (cmd->size != size || available < 2 * size || c->xfb.requested ||
      !c->st.pipeline_id || !c->pass_live)
    return group;

  Program *p = c->pipelines[c->st.pipeline_id].program;
  if (!p || p->max_draws < 2)
    return group;
  const MimeGpuCmd *next = (const MimeGpuCmd *)((const uint8_t *)cmd + size);
  if (next->op == cmd->op) {
    group.limit = MIME_MIN(available / size, p->max_draws);
  }
  else if (next->op == MIME_GPU_SET_UNIFORMS && p->draw_module[0] &&
           c->st.uniform_bytes && c->st.uniform_bytes <= p->draw_stride) {
    group.stride = p->draw_stride;
    group.uniform_bytes = c->st.uniform_bytes;
    uint32_t padded = (group.uniform_bytes + 7) & ~7u;
    group.step += sizeof(MimeGpuSetUniforms) + padded;
    group.limit = MIME_MIN(1 + (available - size) / group.step, p->draw_slots);
  }
  return group;
}

static const void *next_draw(const MimeGpuCmd *cmd, const DrawGroup *group,
                             uint32_t i)
{
  const uint8_t *at = (const uint8_t *)cmd + i * group->step;
  const MimeGpuCmd *next = (const MimeGpuCmd *)at;
  if (next->op != cmd->op || next->size != cmd->size)
    return nullptr;
  if (group->stride) {
    uint32_t gap = group->step - cmd->size;
    const MimeGpuSetUniforms *u = (const MimeGpuSetUniforms *)(at - gap);
    if (u->cmd.op != MIME_GPU_SET_UNIFORMS || u->cmd.size != gap ||
        u->bytes != group->uniform_bytes)
      return nullptr;
  }
  return next;
}

static bool bind_draw_table(Channel *c, const DrawGroup *group, uint32_t n)
{
  if (!group->stride)
    return draw_ready(c);

  c->st.draw_uniforms = true;
  c->st.uniforms_placed = false;
  c->st.uniform_bytes = n * group->stride;
  c->st.dirty |= DIRTY_UNIFORMS;
  bool ready = draw_ready(c);
  c->st.draw_uniforms = false;
  c->st.uniforms_placed = false;
  c->st.uniform_bytes = group->uniform_bytes;
  c->st.dirty |= DIRTY_UNIFORMS;
  return ready;
}

/* A later draw may reuse the last value without another update. */
static void keep_last_uniforms(Channel *c, const DrawGroup *group, uint32_t n)
{
  if (group->stride)
    memcpy(c->st.uniforms, c->st.uniforms + (n - 1) * group->stride,
           group->uniform_bytes);
}

static bool prepare_group(Channel *c, const MimeGpuCmd *cmd,
                          const DrawGroup *group, uint32_t *count)
{
  if (!group->stride)
    return draw_ready(c);

  if (*count >= MIN_UNIFORM_DRAWS) {
    uint32_t bytes = group->uniform_bytes;
    uint32_t stride = group->stride;
    const uint8_t *data = (const uint8_t *)cmd + cmd->size +
                          sizeof(MimeGpuSetUniforms);
    for (uint32_t i = 1; i < *count; i++) {
      const uint8_t *src = data + (i - 1) * group->step;
      memcpy(c->st.uniforms + i * stride, src, bytes);
    }

    if (bind_draw_table(c, group, *count)) {
      keep_last_uniforms(c, group, *count);
      return true;
    }
  }

  *count = 1;
  return draw_ready(c);
}

static bool local_range(const CachedRange *storage,
                        const MimeGpuMem *mem, uint64_t bytes)
{
  uint64_t offset = mem->offset - storage->src.offset;
  return mem->block == storage->src.block && offset <= storage->size &&
         bytes <= storage->size - offset;
}

/* A command crossing a staged range needs the whole buffer resolved. */
static bool indirect_source(Channel *c, const MimeGpuMem *mem, uint64_t size,
                            VkBuffer *buffer, uint64_t *offset)
{
  for (uint32_t i = 0; i < c->resident; i++) {
    const CachedRange *r = &c->ranges[i];
    if (r->src.block != mem->block || mem->offset >= r->src.offset + r->size ||
        r->src.offset >= mem->offset + size)
      continue;
    if (!local_range(r, mem, size))
      return false;
    *buffer = c->scratch;
    *offset = r->start + mem->offset - r->src.offset;
    break;
  }
  return true;
}

static void multi_draw(Channel *c, const MimeGpuDrawIndirect *d)
{
  uint32_t n = d->count, size = d->index_size, stride = d->stride;
  uint32_t cmd = size ? sizeof(VkDrawIndexedIndirectCommand) :
                        sizeof(VkDrawIndirectCommand);
  if (!n || n > g_indirect || stride < cmd || (stride & 3) ||
      (size && size != 2 && size != 4)) {
    lose(c, "invalid draw list");
    return;
  }
  uint64_t bytes = (uint64_t)(n - 1) * stride + cmd;
  uint64_t start;
  VkBuffer list = heap(c, &d->commands, bytes, &start);
  if (!list || (start & 3))
    return;

  uint64_t at;
  VkBuffer parameter = VK_NULL_HANDLE;
  if (d->counted) {
    parameter = heap(c, &d->parameter, sizeof(uint32_t), &at);
    if (!g_indirect_count || !parameter || (at & 3))
      return;
  }
  if (c->resident) {
    VkBuffer source = list;
    uint64_t offset = start;
    if (d->local &&
        indirect_source(c, &d->commands, bytes, &source, &offset) &&
        (!parameter ||
         indirect_source(c, &d->parameter, 4, &parameter, &at))) {
      list = source;
      start = offset;
    }
    else {
      resolve_scratch(c);
    }
  }
  c->st.robust_vertex = g_pipeline_robustness;
  bool ready = draw_ready(c);
  c->st.robust_vertex = false;
  if (!ready)
    return;
  set_topology(c, d->primitive);
  VkCommandBuffer cb = cbuf(c);
  if (!size) {
    if (parameter)
      g_vk.fn.vkCmdDrawIndirectCount(cb, list, start, parameter, at, n, stride);
    else
      g_vk.fn.vkCmdDrawIndirect(cb, list, start, n, stride);
    return;
  }

  uint64_t off;
  VkBuffer buf = geometry_buffer(c, &d->indices, d->index_bytes, &off);
  if (!buf || !d->index_bytes || off % size)
    return;
  VkIndexType type = size == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
  g_vk.fn.vkCmdBindIndexBuffer(cb, buf, off, type);
  c->st.index_buffer = VK_NULL_HANDLE;
  if (parameter)
    g_vk.fn.vkCmdDrawIndexedIndirectCount(cb, list, start, parameter, at, n,
                                          stride);
  else
    g_vk.fn.vkCmdDrawIndexedIndirect(cb, list, start, n, stride);
}

/* Large groups can be consumed as a single indirect list. Never stall
 * the current render pass to allocate space for it. */
static void *draw_commands(Channel *c, uint32_t n, uint32_t stride,
                           uint32_t *offset)
{
  if (n < 64 || n > g_indirect)
    return nullptr;
  return ring_alloc(c, n * stride, offset, true);
}

/* Short strips and triangle lists can share an index buffer. Preserve
 * the provoking vertex and winding of each triangle, including odd ones. */
static bool triangle_indices(Channel *c, const MimeGpuCmd *cmd,
                             uint32_t *out, uint32_t room,
                             VkDrawIndexedIndirectCommand *entry)
{
  if (cmd->op == MIME_GPU_DRAW && cmd->size == sizeof(MimeGpuDraw)) {
    const MimeGpuDraw *d = (const MimeGpuDraw *)cmd;
    if (d->count < 3 || d->count > 128)
      return false;
    uint32_t n = d->count;
    if (d->primitive == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP) {
      n = (d->count - 2) * 3;
      if (n > room)
        return false;
      bool last = g_provoking_last &&
                  c->pipelines[c->st.pipeline_id].desc.provoking_last;
      for (uint32_t i = 0; i < d->count - 2; i++) {
        uint32_t a = d->first + i;
        uint32_t left = last ? i & 1 : 0;
        uint32_t right = last ? 0 : i & 1;
        out[3 * i] = a + left;
        out[3 * i + 1] = a + 1 - left + right;
        out[3 * i + 2] = a + 2 - right;
      }
    }
    else if (d->primitive == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST &&
             n <= room) {
      for (uint32_t i = 0; i < n; i++)
        out[i] = d->first + i;
    }
    else {
      return false;
    }
    *entry = (VkDrawIndexedIndirectCommand){
      n, d->instances ? d->instances : 1, 0, 0, d->base_instance
    };
    return true;
  }
  if (cmd->op != MIME_GPU_DRAW_INDEXED ||
      cmd->size != sizeof(MimeGpuDrawIndexed))
    return false;

  const MimeGpuDrawIndexed *d = (const MimeGpuDrawIndexed *)cmd;
  /* Only static buffers with an unmodified CPU copy have a cache ID. */
  if (d->primitive != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ||
      !d->indices.cache_id || !d->count || d->count > 128 || d->count > room)
    return false;

  uint32_t bytes = d->index_type ? 4 : 2;
  const void *src = heap_ptr(c, &d->indices, d->count * bytes);
  if (!src || d->indices.offset % bytes)
    return false;
  if (bytes == 4)
    memcpy(out, src, d->count * bytes);
  else {
    const uint16_t *indices = src;
    for (uint32_t i = 0; i < d->count; i++)
      out[i] = indices[i];
  }
  *entry = (VkDrawIndexedIndirectCommand){
    d->count, d->instances ? d->instances : 1, 0,
    d->base_vertex, d->base_instance
  };
  return true;
}

static uint32_t mixed_draws(Channel *c, const MimeGpuCmd *first,
                            const DrawGroup *group, uint32_t available)
{
  enum { minimum = 16, capacity = 256, words = 4096 };
  if (available < minimum * sizeof(MimeGpuDraw) || g_indirect < minimum ||
      c->active_query_count || c->xfb.requested ||
      !c->pass_live || !c->st.pipeline_id)
    return 0;
  Program *p = c->pipelines[c->st.pipeline_id].program;
  if (!p || p->max_draws < minimum || p->has_tess || p->has_geometry ||
      p->writes_guest)
    return 0;

  uint32_t indices[words];
  VkDrawIndexedIndirectCommand list[capacity];
  uint32_t limit = MIME_MIN(g_indirect, capacity);
  if (group->stride)
    limit = MIME_MIN(limit, p->draw_slots);
  uint32_t n = 0, total = 0, used = 0;
  const uint8_t *base = (const uint8_t *)first;
  for (; n < limit; n++) {
    uint32_t gap = n ? group->step - first->size : 0;
    if (available - used < gap + sizeof(MimeGpuCmd))
      break;
    const uint8_t *at = base + used;
    if (gap) {
      const MimeGpuSetUniforms *u = (const MimeGpuSetUniforms *)at;
      if (u->cmd.op != MIME_GPU_SET_UNIFORMS || u->cmd.size != gap ||
          u->bytes != group->uniform_bytes)
        break;
      memcpy(c->st.uniforms + n * group->stride, u + 1, u->bytes);
    }
    const MimeGpuCmd *cmd = (const MimeGpuCmd *)(at + gap);
    if (cmd->size > available - used - gap ||
        !triangle_indices(c, cmd, indices + total, words - total, &list[n]))
      break;
    list[n].firstIndex = total;
    total += list[n].indexCount;
    used += gap + cmd->size;
  }
  if (n < minimum || !bind_draw_table(c, group, n))
    return 0;

  uint32_t offset, size = n * sizeof(*list);
  uint8_t *dst = ring_alloc(c, size + total * 4, &offset, true);
  if (!dst)
    return 0;
  memcpy(dst, list, size);
  memcpy(dst + size, indices, total * 4);
  keep_last_uniforms(c, group, n);
  set_topology(c, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
  VkCommandBuffer cb = cbuf(c);
  g_vk.fn.vkCmdBindIndexBuffer(cb, c->uniforms, offset + size,
                               VK_INDEX_TYPE_UINT32);
  c->st.index_buffer = VK_NULL_HANDLE;
  g_vk.fn.vkCmdDrawIndexedIndirect(cb, c->uniforms, offset, n, sizeof(*list));
  return used;
}

static uint32_t draw(Channel *c, const MimeGpuDraw *d, uint32_t available)
{
  if (!d->count)
    return d->cmd.size;

  DrawGroup group = draw_group(c, &d->cmd, available, sizeof(*d));
  uint32_t n = 1;
  for (; n < group.limit; n++) {
    const MimeGpuDraw *r = next_draw(&d->cmd, &group, n);
    if (!r || r->primitive != d->primitive || r->instances != d->instances ||
        r->base_instance != d->base_instance)
      break;
  }
  if (n < MIN_UNIFORM_DRAWS) {
    uint32_t used = mixed_draws(c, &d->cmd, &group, available);
    if (used)
      return used;
  }
  if (!prepare_group(c, &d->cmd, &group, &n))
    return d->cmd.size;

  set_topology(c, d->primitive);
  uint32_t instances = d->instances ? d->instances : 1;
  if (n == 1) {
    g_vk.fn.vkCmdDraw(cbuf(c), d->count, instances, d->first,
                      d->base_instance);
  }
  else {
    static_assert(offsetof(MimeGpuDraw, count) ==
                  offsetof(MimeGpuDraw, first) + sizeof(uint32_t));
    uint32_t offset;
    VkDrawIndirectCommand *list = draw_commands(c, n, sizeof(*list), &offset);
    if (list) {
      for (uint32_t i = 0; i < n; i++) {
        const uint8_t *at = (const uint8_t *)d + i * group.step;
        const MimeGpuDraw *r = (const MimeGpuDraw *)at;
        list[i] = (VkDrawIndirectCommand){
          r->count, instances, r->first, d->base_instance
        };
      }
      g_vk.fn.vkCmdDrawIndirect(cbuf(c), c->uniforms, offset, n, sizeof(*list));
    }
    else {
      const VkMultiDrawInfoEXT *info = (const VkMultiDrawInfoEXT *)&d->first;
      g_vk.fn.vkCmdDrawMultiEXT(cbuf(c), n, info, instances,
                                d->base_instance, group.step);
    }
  }
  return d->cmd.size + (n - 1) * group.step;
}

static uint32_t draw_indexed(Channel *c, const MimeGpuDrawIndexed *d,
                             uint32_t available)
{
  if (!d->count)
    return d->cmd.size;

  uint32_t size = d->index_type ? 4 : 2;
  VkIndexType type = d->index_type ? VK_INDEX_TYPE_UINT32
                                    : VK_INDEX_TYPE_UINT16;
  uint64_t off;
  VkBuffer buf = geometry_buffer(c, &d->indices, (uint64_t)d->count * size,
                                 &off);
  if (!buf)
    return d->cmd.size;

  uint64_t base = off / size > UINT32_MAX ? off & ~(uint64_t)(size - 1) : 0;
  uint32_t first = (uint32_t)((off - base) / size);
  VkMultiDrawIndexedInfoEXT info[256];
  DrawGroup group = draw_group(c, &d->cmd, available, sizeof(*d));
  uint32_t n = 1;
  for (; !base && n < group.limit && n < 256; n++) {
    const MimeGpuDrawIndexed *r = next_draw(&d->cmd, &group, n);
    if (!r || r->primitive != d->primitive || r->index_type != d->index_type ||
        r->instances != d->instances ||
        r->base_instance != d->base_instance ||
        geometry_buffer(c, &r->indices,
                        (uint64_t)r->count * size, &off) != buf ||
        off / size > UINT32_MAX)
      break;

    info[n] = (VkMultiDrawIndexedInfoEXT){
      (uint32_t)(off / size), r->count, r->base_vertex
    };
  }
  if (n < MIN_UNIFORM_DRAWS) {
    uint32_t used = mixed_draws(c, &d->cmd, &group, available);
    if (used)
      return used;
  }
  if (!prepare_group(c, &d->cmd, &group, &n))
    return d->cmd.size;

  set_topology(c, d->primitive);
  if (base || c->st.index_buffer != buf || c->st.index_type != type) {
    g_vk.fn.vkCmdBindIndexBuffer(cbuf(c), buf, base, type);
    c->st.index_buffer = base ? VK_NULL_HANDLE : buf;
    c->st.index_type = type;
  }

  uint32_t instances = d->instances ? d->instances : 1;
  if (n == 1) {
    g_vk.fn.vkCmdDrawIndexed(cbuf(c), d->count, instances, first,
                             d->base_vertex, d->base_instance);
  }
  else {
    info[0] = (VkMultiDrawIndexedInfoEXT){first, d->count, d->base_vertex};
    uint32_t offset;
    VkDrawIndexedIndirectCommand *list =
      draw_commands(c, n, sizeof(*list), &offset);
    if (list) {
      for (uint32_t i = 0; i < n; i++) {
        list[i] = (VkDrawIndexedIndirectCommand){
          info[i].indexCount, instances, info[i].firstIndex,
          info[i].vertexOffset, d->base_instance
        };
      }
      g_vk.fn.vkCmdDrawIndexedIndirect(cbuf(c), c->uniforms, offset, n,
                                       sizeof(*list));
    }
    else {
      g_vk.fn.vkCmdDrawMultiIndexedEXT(cbuf(c), n, info, instances,
                                       d->base_instance, sizeof(*info),
                                       nullptr);
    }
  }
  return d->cmd.size + (n - 1) * group.step;
}

/* ---------------------------------------------------------------- queries and transform feedback */

/*
 * a query or transform feedback the guest has begun lives across the host's rendering instances: each one ends it when
 * it ends and begins it again when it resumes. a query gets a slot of the pool for each stretch, and the guest's result
 * is their sum, written once the batch of the last stretch has completed. transform feedback ends the same way, saving
 * the byte counters of its buffers, and resumes from them.
 */
#define QUERY_SLOTS 2048

/* A segment keeps its pool until the last batch of the query retires. */
typedef struct QueryPool {
    struct QueryPool *next;
    VkQueryPool handle;
    uint32_t free_count, slots[QUERY_SLOTS];
} QueryPool;

typedef struct QuerySlot {
    QueryPool *pool;
    uint32_t index;
} QuerySlot;

typedef struct HostQuery {
    bool used, active, inside;
    uint32_t type, stream;
    QuerySlot *slots;
    uint32_t slot_count, slot_cap;
} HostQuery;

typedef struct QueryDone {
    uint64_t value; /* the batch whose completion makes the result final. */
    uint32_t type, kind;
    QuerySlot *slots;
    uint32_t slot_count;
    MimeGpuMem result;
} QueryDone;

/* 0 occlusion, 1 captured vertices, 2 generated primitives: Vulkan allows one active query of a type and stream. */
static int query_kind(uint32_t type)
{
    return type == MIME_GPU_QUERY_SAMPLES || type == MIME_GPU_QUERY_ANY_SAMPLES ? 0
           : type == MIME_GPU_QUERY_PRIMITIVES && g_generated_query                ? 2
                                                                                   : 1;
}

/* Only the recording thread grows this list. Retirements return indices
 * to their original pool under query_lock. */
static QueryPool *query_pool_create(Channel *c, int kind)
{
    VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0,
                                kind == 2   ? VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT
                                : kind == 1 ? VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT
                                            : VK_QUERY_TYPE_OCCLUSION,
                                QUERY_SLOTS};
    if (!g_queries || (kind && !g_xfb))
        return nullptr;
    QueryPool *pool = malloc(sizeof(*pool));
    if (!pool)
        return nullptr;
    if (g_vk.fn.vkCreateQueryPool(g_vk.device, &qi, nullptr, &pool->handle) != VK_SUCCESS) {
        free(pool);
        return nullptr;
    }
    for (uint32_t i = 0; i < QUERY_SLOTS; i++)
        pool->slots[i] = QUERY_SLOTS - 1 - i;
    pool->free_count = QUERY_SLOTS;
    pool->next = c->query_pools[kind];
    c->query_pools[kind] = pool;
    return pool;
}

/* begins a slot inside the rendering that is open. */
static void query_enter(Channel *c, uint32_t id)
{
    HostQuery *q = &c->queries[id]; /* only IDs registered by query_begin */
    if (q->inside || !c->rendering)
        return;
    int kind = query_kind(q->type);
    /* A resumed query needs a fresh slot. Reserve space before beginning it. */
    if (q->slot_count == q->slot_cap) {
        if (q->slot_cap > UINT32_MAX / 2) {
            lose(c, "too many query segments");
            return;
        }
        uint32_t cap = q->slot_cap ? q->slot_cap * 2 : 8;
        QuerySlot *slots = realloc(q->slots, cap * sizeof(*slots));
        if (!slots) {
            lose(c, "cannot allocate query segments");
            return;
        }
        q->slots = slots;
        q->slot_cap = cap;
    }
    pthread_mutex_lock(&c->query_lock);
    /* Reserve one completion per active query before starting its first
     * slot. Ending a query must not depend on another allocation. */
    if (!q->slot_count && c->query_done_count + c->active_query_count > c->query_done_cap) {
        uint32_t cap = c->query_done_cap ? c->query_done_cap * 2 : 16;
        QueryDone *done = realloc(c->query_done, cap * sizeof(*done));
        if (!done) {
            pthread_mutex_unlock(&c->query_lock);
            lose(c, "cannot reserve query completion");
            return;
        }
        c->query_done = done;
        c->query_done_cap = cap;
    }
    QueryPool *pool = c->query_pools[kind];
    while (pool && !pool->free_count)
        pool = pool->next;
    if (!pool) {
        pthread_mutex_unlock(&c->query_lock);
        pool = query_pool_create(c, kind);
        if (!pool) {
            lose(c, "cannot allocate query pool");
            return;
        }
        pthread_mutex_lock(&c->query_lock);
    }
    uint32_t slot = pool->slots[--pool->free_count];
    pthread_mutex_unlock(&c->query_lock);
    g_vk.fn.vkResetQueryPool(g_vk.device, pool->handle, slot, 1);
    if (kind != 1)
        g_vk.fn.vkCmdBeginQuery(cbuf(c), pool->handle, slot,
                                q->type == MIME_GPU_QUERY_SAMPLES ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    else
        g_vk.fn.vkCmdBeginQueryIndexedEXT(cbuf(c), pool->handle, slot, 0, q->stream);
    q->slots[q->slot_count++] = (QuerySlot){pool, slot};
    q->inside = true;
}

static void query_leave(Channel *c, uint32_t id)
{
    HostQuery *q = &c->queries[id];
    if (!q->inside)
        return;
    int kind = query_kind(q->type);
    QuerySlot slot = q->slots[q->slot_count - 1];
    if (kind != 1)
        g_vk.fn.vkCmdEndQuery(cbuf(c), slot.pool->handle, slot.index);
    else
        g_vk.fn.vkCmdEndQueryIndexedEXT(cbuf(c), slot.pool->handle, slot.index, q->stream);
    q->inside = false;
}

static void xfb_leave(Channel *c)
{
    if (!c->xfb.inside)
        return;
    VkBuffer counters[MIME_GPU_MAX_XFB_BUFFERS];
    VkDeviceSize offsets[MIME_GPU_MAX_XFB_BUFFERS];
    for (uint32_t i = 0; i < c->xfb.count; i++) {
        counters[i] = c->xfb.counters;
        offsets[i] = ((VkDeviceSize)c->xfb.object * MIME_GPU_MAX_XFB_BUFFERS + i) * 16;
    }
    g_vk.fn.vkCmdEndTransformFeedbackEXT(cbuf(c), 0, c->xfb.count, counters, offsets);
    c->xfb.inside = false;
    c->xfb.has_counter = true;
}

static void scopes_suspend(Channel *c)
{
    for (uint32_t i = 0; i < c->active_query_count; i++)
        query_leave(c, c->active_queries[i]);
    xfb_leave(c);
}

static void scopes_resume(Channel *c)
{
    for (uint32_t i = 0; i < c->active_query_count; i++)
        query_enter(c, c->active_queries[i]);
}

static bool xfb_counters_ready(Channel *c)
{
    if (c->xfb.counters)
        return true;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, 256ull * MIME_GPU_MAX_XFB_BUFFERS * 16,
                             VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT, VK_SHARING_MODE_EXCLUSIVE};
    if (g_vk.fn.vkCreateBuffer(g_vk.device, &bi, nullptr, &c->xfb.counters) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    g_vk.fn.vkGetBufferMemoryRequirements(g_vk.device, c->xfb.counters, &req);
    int32_t t = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (t < 0)
        t = memory_type(req.memoryTypeBits, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, (uint32_t)t};
    if (t < 0 || g_vk.fn.vkAllocateMemory(g_vk.device, &ai, nullptr, &c->xfb.counters_memory) != VK_SUCCESS ||
        g_vk.fn.vkBindBufferMemory(g_vk.device, c->xfb.counters, c->xfb.counters_memory, 0) != VK_SUCCESS) {
        g_vk.fn.vkDestroyBuffer(g_vk.device, c->xfb.counters, nullptr);
        c->xfb.counters = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

/* the first draw after a begin or a resume starts the capture, inside the rendering and after the pipeline is bound. */
static void xfb_enter(Channel *c)
{
    if (!c->xfb.requested || c->xfb.inside || !g_xfb || !xfb_counters_ready(c))
        return;
    VkBuffer buffers[MIME_GPU_MAX_XFB_BUFFERS], counters[MIME_GPU_MAX_XFB_BUFFERS];
    VkDeviceSize offsets[MIME_GPU_MAX_XFB_BUFFERS], sizes[MIME_GPU_MAX_XFB_BUFFERS],
        counter_offsets[MIME_GPU_MAX_XFB_BUFFERS];
    uint32_t n = 0;
    for (uint32_t i = 0; i < c->xfb.count; i++) {
        uint64_t off = 0;
        VkBuffer b = c->xfb.buffer[i].size ? heap(c, &c->xfb.buffer[i].mem, c->xfb.buffer[i].size, &off) : VK_NULL_HANDLE;
        if (!b) {
            /* an empty binding still needs a buffer: the first block, one word of it. */
            b = c->blocks[0];
            off = 0;
            sizes[i] = 4;
        } else {
            sizes[i] = c->xfb.buffer[i].size;
        }
        buffers[i] = b;
        offsets[i] = off;
        counters[i] = c->xfb.has_counter ? c->xfb.counters : VK_NULL_HANDLE;
        counter_offsets[i] = ((VkDeviceSize)c->xfb.object * MIME_GPU_MAX_XFB_BUFFERS + i) * 16;
        n++;
    }
    if (!n)
        return;
    g_vk.fn.vkCmdBindTransformFeedbackBuffersEXT(cbuf(c), 0, n, buffers, offsets, sizes);
    c->batch->writes_guest = true;
    g_vk.fn.vkCmdBeginTransformFeedbackEXT(cbuf(c), 0, n, c->xfb.has_counter ? counters : nullptr,
                                           c->xfb.has_counter ? counter_offsets : nullptr);
    c->xfb.inside = true;
    c->writes |= WRITE_SHADER;
}

static void xfb_buffers(Channel *c, const MimeGpuXfbBuffers *b)
{
    c->xfb.count = b->count > MIME_GPU_MAX_XFB_BUFFERS ? MIME_GPU_MAX_XFB_BUFFERS : b->count;
    for (uint32_t i = 0; i < MIME_GPU_MAX_XFB_BUFFERS; i++) {
        c->xfb.buffer[i].mem = b->buffer[i].mem;
        c->xfb.buffer[i].size = b->buffer[i].size;
    }
}

static void xfb_control(Channel *c, const MimeGpuXfbControl *x)
{
    switch (x->action) {
    case MIME_GPU_XFB_BEGIN:
        c->xfb.object = x->object < 256 ? x->object : 0;
        c->xfb.has_counter = false;
        c->xfb.requested = true;
        break;
    case MIME_GPU_XFB_RESUME:
        c->xfb.object = x->object < 256 ? x->object : 0;
        c->xfb.requested = true;
        break;
    case MIME_GPU_XFB_PAUSE:
    case MIME_GPU_XFB_END:
        c->xfb.requested = false;
        /* what was captured is read by later draws and copies: the rendering ends so a barrier can separate them. */
        if (c->xfb.inside)
            end_rendering(c);
        break;
    }
}

static void query_begin(Channel *c, const MimeGpuQuery *m)
{
    HostQuery *q = SLOT(c, queries, m->id);
    if (!q || c->active_query_count >= 16) {
        lose(c, "cannot register active query");
        return;
    }
    if (q->active)
        return;
    q->used = true;
    q->active = true;
    q->inside = false;
    q->type = m->type;
    q->stream = m->stream;
    q->slot_count = 0;
    c->active_queries[c->active_query_count++] = m->id;
    if (c->rendering)
        query_enter(c, m->id);
}

static void query_write(Channel *c, const MimeGpuMem *mem, uint64_t value)
{
    uint64_t *p = heap_ptr(c, mem, 16);
    if (!p)
        return;
    p[0] = value;
    __atomic_store_n(&p[1], 1, __ATOMIC_RELEASE);
}

static TimerBlock *timer_block(Channel *c)
{
  pthread_mutex_lock(&c->query_lock);
  TimerBlock *t = c->free_timers;
  if (t)
    c->free_timers = t->next;
  pthread_mutex_unlock(&c->query_lock);

  if (!t) {
    t = calloc(1, sizeof(*t));
    if (!t)
      return nullptr;
    VkQueryPoolCreateInfo info = {
      VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0,
      VK_QUERY_TYPE_TIMESTAMP, TIMER_SLOTS
    };
    if (g_vk.fn.vkCreateQueryPool(g_vk.device, &info, nullptr, &t->pool) !=
        VK_SUCCESS) {
      free(t);
      return nullptr;
    }
  }
  g_vk.fn.vkResetQueryPool(g_vk.device, t->pool, 0, TIMER_SLOTS);
  t->count = 0;
  t->next = nullptr;
  return t;
}

static void timestamp(Channel *c, const MimeGpuMem *result)
{
  if (!g_clock_bits)
    return;

  /* A deferred clear must have run before its timestamp. */
  if (!c->rendering)
    end_rendering(c);
  if (c->timers && c->timers->count == TIMER_SLOTS)
    commit(c, 0);
  if (!c->timers)
    c->timers = timer_block(c);
  TimerBlock *t = c->timers;
  if (!t) {
    lose(c, "cannot allocate timer queries");
    return;
  }

  uint32_t slot = t->count++;
  t->result[slot] = *result;
  g_vk.fn.vkCmdWriteTimestamp2(cbuf(c), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                t->pool, slot);
}

/* Read the whole block after timeline completion. No GPU wait per marker. */
static void finish_timers(Channel *c, TimerBlock *t)
{
  uint64_t ticks[TIMER_SLOTS];
  VkResult r = g_vk.fn.vkGetQueryPoolResults(
    g_vk.device, t->pool, 0, t->count, sizeof(ticks), ticks, sizeof(*ticks),
    VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT
  );
  if (r != VK_SUCCESS)
    lose(c, "cannot read timer queries");
  else {
    for (uint32_t i = 0; i < t->count; i++) {
      uint64_t value = (ticks[i] - g_clock_origin) & g_clock_mask;
      query_write(c, &t->result[i], value);
    }
  }
  pthread_mutex_lock(&c->query_lock);
  t->next = c->free_timers;
  c->free_timers = t;
  pthread_mutex_unlock(&c->query_lock);
}

static void query_end(Channel *c, const MimeGpuQuery *m)
{
    HostQuery *q = m->id < c->queries_cap ? &c->queries[m->id] : nullptr;
    if (!q || !q->active) {
        query_write(c, &m->result, 0);
        return;
    }
    query_leave(c, m->id);
    q->active = false;
    for (uint32_t i = 0; i < c->active_query_count; i++) {
        if (c->active_queries[i] == m->id) {
            c->active_queries[i] = c->active_queries[--c->active_query_count];
            break;
        }
    }
    if (!q->slot_count) {
        query_write(c, &m->result, 0);
        return;
    }
    /* The slots are read once the batch holding the last stretch finishes. */
    uint64_t ready_val = c->batch ? c->submitted + 1 : c->submitted;
    pthread_mutex_lock(&c->query_lock);
    c->query_done[c->query_done_count++] = (QueryDone){ready_val, q->type, (uint32_t)query_kind(q->type), q->slots,
                                                       q->slot_count, m->result};
    pthread_mutex_unlock(&c->query_lock);
    q->slots = nullptr;
    q->slot_cap = q->slot_count = 0;
    if (!c->batch &&
        __atomic_load_n(&c->completed, __ATOMIC_ACQUIRE) >= ready_val)
      queries_finish(c, ready_val);
}

/* sums the slots of every query that is final and hands the result to the guest. */
static void queries_finish(Channel *c, uint64_t completed)
{
    for (;;) {
        QueryDone d;
        pthread_mutex_lock(&c->query_lock);
        TimerBlock *t = c->timer_head;
        if (t && t->value <= completed) {
          c->timer_head = t->next;
          if (!c->timer_head)
            c->timer_tail = nullptr;
          pthread_mutex_unlock(&c->query_lock);
          finish_timers(c, t);
          continue;
        }
        uint32_t i = 0;
        while (i < c->query_done_count && c->query_done[i].value > completed)
            i++;
        if (i == c->query_done_count) {
            pthread_mutex_unlock(&c->query_lock);
            return;
        }
        d = c->query_done[i];
        c->query_done[i] = c->query_done[--c->query_done_count];
        pthread_mutex_unlock(&c->query_lock);
        uint64_t sum = 0;
        bool valid = true;
        for (uint32_t k = 0; k < d.slot_count; k++) {
            QuerySlot slot = d.slots[k];
            uint64_t r[2] = {0, 0};
            if (g_vk.fn.vkGetQueryPoolResults(g_vk.device, slot.pool->handle, slot.index, 1, sizeof(r), r, sizeof(r),
                                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) != VK_SUCCESS) {
                lose(c, "cannot read query segment");
                valid = false;
                break;
            }
            /* a feedback stream query answers written, then needed. */
            if (d.type == MIME_GPU_QUERY_OVERFLOW)
                sum |= r[1] > r[0];
            else
                sum += d.type == MIME_GPU_QUERY_PRIMITIVES && d.kind == 1 ? r[1] : r[0];
        }
        if (d.type == MIME_GPU_QUERY_ANY_SAMPLES)
            sum = sum != 0;
        if (valid)
            query_write(c, &d.result, sum);
        pthread_mutex_lock(&c->query_lock);
        for (uint32_t k = 0; k < d.slot_count; k++) {
            QuerySlot slot = d.slots[k];
            slot.pool->slots[slot.pool->free_count++] = slot.index;
        }
        pthread_mutex_unlock(&c->query_lock);
        free(d.slots);
    }
}

static void destroy_queries(Channel *c)
{
  TimerBlock *lists[] = {c->timers, c->timer_head, c->free_timers};
  for (size_t i = 0; i < sizeof(lists) / sizeof(*lists); i++) {
    TimerBlock *t = lists[i];
    while (t) {
      TimerBlock *next = t->next;
      g_vk.fn.vkDestroyQueryPool(g_vk.device, t->pool, nullptr);
      free(t);
      t = next;
    }
  }
  for (int i = 0; i < 3; i++) {
    QueryPool *pool = c->query_pools[i];
    while (pool) {
      QueryPool *next = pool->next;
      g_vk.fn.vkDestroyQueryPool(g_vk.device, pool->handle, nullptr);
      free(pool);
      pool = next;
    }
  }
  for (uint32_t i = 0; i < c->queries_cap; i++)
    free(c->queries[i].slots);
  for (uint32_t i = 0; i < c->query_done_count; i++)
    free(c->query_done[i].slots);
  free(c->queries);
  free(c->query_done);
  pthread_mutex_destroy(&c->query_lock);
}

static void draw_xfb(Channel *c, const MimeGpuDrawXfb *d)
{
    if (!g_xfb || !xfb_counters_ready(c) || !draw_ready(c))
        return;
    set_topology(c, d->primitive);
    VkDeviceSize offset = ((VkDeviceSize)(d->object < 256 ? d->object : 0) * MIME_GPU_MAX_XFB_BUFFERS +
                           (d->buffer < MIME_GPU_MAX_XFB_BUFFERS ? d->buffer : 0)) * 16;
    g_vk.fn.vkCmdDrawIndirectByteCountEXT(cbuf(c), d->instances ? d->instances : 1, 0, c->xfb.counters, offset, 0,
                                          d->stride ? d->stride : 4);
}

static bool local_buffer(VkDeviceSize size, VkBufferUsageFlags usage,
                         VkBuffer *out, Alloc *allocation)
{
  VkBufferCreateInfo info = {
    .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
    .size = size,
    .usage = usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT
  };
  VkBuffer buffer;
  VkResult r = g_vk.fn.vkCreateBuffer(g_vk.device, &info, nullptr, &buffer);
  if (r != VK_SUCCESS)
    return false;

  VkMemoryRequirements req;
  Alloc memory = {};
  g_vk.fn.vkGetBufferMemoryRequirements(g_vk.device, buffer, &req);
  /* The allocator can share a block with tiled images. */
  VkDeviceSize alignment = g_props.limits.bufferImageGranularity;
  req.alignment = MIME_MAX(req.alignment, alignment);
  req.size = (req.size + alignment - 1) & ~(alignment - 1);
  if (!allocate(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &memory) ||
      g_vk.fn.vkBindBufferMemory(g_vk.device, buffer, memory.memory,
                                memory.offset) != VK_SUCCESS) {
    g_vk.fn.vkDestroyBuffer(g_vk.device, buffer, nullptr);
    release_alloc(&memory);
    return false;
  }

  *out = buffer;
  *allocation = memory;
  return true;
}

static void cache_geometry(Channel *c, const MimeGpuBufferRange *cmd)
{
  if (!cmd->size || cmd->size > MIME_GPU_MAX_GEOMETRY || !cmd->mem.cache_id)
    return;

  uint64_t offset;
  VkBuffer src = heap(c, &cmd->mem, cmd->size, &offset);
  if (!src)
    return;
  /* A mesh must fit on one page. Evicted meshes keep their heap backing. */
  uint64_t start = c->geometry_head;
  uint64_t dest = start % MIME_GPU_MAX_GEOMETRY;
  if (dest + cmd->size > MIME_GPU_MAX_GEOMETRY) {
    start += MIME_GPU_MAX_GEOMETRY - dest;
    dest = 0;
  }
  GeometryPage *page = geometry_page(c, start);
  VkBufferUsageFlags usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                             VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
  if (!page->buffer && !local_buffer(MIME_GPU_MAX_GEOMETRY, usage,
                                     &page->buffer, &page->memory))
    return;

  if (c->rendering)
    end_rendering(c);
  VkCommandBuffer cb = cbuf(c);
  barrier(c);
  VkBufferCopy copy = {offset, dest, cmd->size};
  g_vk.fn.vkCmdCopyBuffer(cb, src, page->buffer, 1, &copy);
  c->writes |= WRITE_TRANSFER;
  uint32_t slot = cmd->mem.cache_id % GEOMETRY_SLOTS;
  c->cached[slot] = (CachedRange){cmd->mem, start, cmd->size};
  c->geometry_head = start + ((cmd->size + 15) & ~15ull);
  c->st.dirty |= DIRTY_VB;
}

static bool storage_scratch(Channel *c, VkDeviceSize bytes)
{
  if (bytes <= c->scratch_size)
    return true;

  VkDeviceSize size = 1u << 20;
  while (size < bytes)
    size *= 2;

  VkBuffer buffer;
  Alloc memory;
  if (!local_buffer(size, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                          VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &buffer, &memory))
    return false;

  if (c->scratch)
    defer(c, (Garbage){.buffer = c->scratch, .mem = c->scratch_memory});
  c->scratch = buffer;
  c->scratch_size = size;
  c->scratch_memory = memory;
  return true;
}

static void dispatch_barrier(Channel *c)
{
  /* Shader storage accesses between dispatches use the application's
   * memory barriers. Other consumers still take the full barrier. */
  if (c->writes == (WRITE_COMPUTE | WRITE_COMPUTE_SYNC) ||
      c->writes == WRITE_COMPUTE_SYNC) {
    VkMemoryBarrier2 mb = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
      .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
      .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
      .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT |
                       VK_ACCESS_2_SHADER_WRITE_BIT |
                       VK_ACCESS_2_UNIFORM_READ_BIT
    };
    VkDependencyInfo dep = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .memoryBarrierCount = 1,
      .pMemoryBarriers = &mb
    };
    g_vk.fn.vkCmdPipelineBarrier2(cbuf(c), &dep);
    c->writes = WRITE_COMPUTE;
  }
  else if (c->writes != WRITE_COMPUTE) {
    barrier(c);
  }
}

static bool mip_pipeline(Channel *c)
{
  MipPass *p = &c->mip;
  if (p->tried)
    return p->pipeline != VK_NULL_HANDLE;
  p->tried = true;

  VkDevice device = g_vk.device;
  VkSamplerCreateInfo filter = {
    .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
    .minFilter = VK_FILTER_LINEAR,
    .magFilter = VK_FILTER_LINEAR,
    .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
  };
  if (g_vk.fn.vkCreateSampler(device, &filter, nullptr, &p->sampler) !=
      VK_SUCCESS) {
    p->sampler = VK_NULL_HANDLE;
    return false;
  }

  VkDescriptorSetLayoutBinding bindings[] = {
    {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
     VK_SHADER_STAGE_COMPUTE_BIT, &p->sampler},
    {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT}
  };
  VkDescriptorSetLayoutCreateInfo set = {
    VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
    2, bindings
  };
  if (g_vk.fn.vkCreateDescriptorSetLayout(device, &set, nullptr, &p->set) !=
      VK_SUCCESS) {
    p->set = VK_NULL_HANDLE;
    return false;
  }
  VkPipelineLayoutCreateInfo layout = {
    VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &p->set
  };
  if (g_vk.fn.vkCreatePipelineLayout(device, &layout, nullptr, &p->layout) !=
      VK_SUCCESS) {
    p->layout = VK_NULL_HANDLE;
    return false;
  }

  VkShaderModule module = internal_module(GLSLANG_STAGE_COMPUTE,
    "#version 450\n"
    "layout(local_size_x=16, local_size_y=8) in;\n"
    "layout(binding=0) uniform sampler2D src;\n"
    "layout(binding=1, rgba8) writeonly uniform image2D dst;\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_GlobalInvocationID.xy);\n"
    "  ivec2 size = imageSize(dst);\n"
    "  if (any(greaterThanEqual(p, size))) return;\n"
    "  vec2 uv = (vec2(p) + 0.5) / vec2(size);\n"
    "  imageStore(dst, p, textureLod(src, uv, 0.0));\n"
    "}\n");
  if (!module)
    return false;

  VkPipelineRobustnessCreateInfoEXT robust_info = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT,
    .storageBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
    .uniformBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
    .vertexInputs = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
    .images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DISABLED_EXT
  };
  VkComputePipelineCreateInfo info = {
    .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
    .pNext = g_pipeline_robustness ? &robust_info : nullptr,
    .stage = {
      VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
      VK_SHADER_STAGE_COMPUTE_BIT, module, "main"
    },
    .layout = p->layout
  };
  VkResult r = g_vk.fn.vkCreateComputePipelines(
    device, VK_NULL_HANDLE, 1, &info, nullptr, &p->pipeline
  );
  g_vk.fn.vkDestroyShaderModule(device, module, nullptr);
  if (r != VK_SUCCESS)
    p->pipeline = VK_NULL_HANDLE;
  return r == VK_SUCCESS;
}

static bool mip_level(Channel *c, Texture *t, uint32_t level,
                      uint32_t width, uint32_t height)
{
  if (!mip_pipeline(c))
    return false;

  VkImageView src = storage_view(t, level - 1, 0, false);
  VkImageView dst = storage_view(t, level, 0, false);
  if (!src || !dst)
    return false;
  VkDescriptorSet set = allocate_set(c, c->mip.set);
  if (!set)
    return false;

  VkDescriptorImageInfo images[] = {
    {VK_NULL_HANDLE, src, VK_IMAGE_LAYOUT_GENERAL},
    {VK_NULL_HANDLE, dst, VK_IMAGE_LAYOUT_GENERAL}
  };
  VkWriteDescriptorSet writes[] = {
    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 1,
     VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &images[0]},
    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 1, 0, 1,
     VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &images[1]}
  };
  g_vk.fn.vkUpdateDescriptorSets(g_vk.device, 2, writes, 0, nullptr);

  VkCommandBuffer cmd = cbuf(c);
  dispatch_barrier(c);
  g_vk.fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                            c->mip.pipeline);
  g_vk.fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                                  c->mip.layout, 0, 1, &set, 0, nullptr);
  g_vk.fn.vkCmdDispatch(cmd, (width + 15) / 16, (height + 7) / 8, 1);
  c->st.compute_bound = VK_NULL_HANDLE;
  c->st.program = nullptr;
  c->st.dirty |= DIRTY_SET;
  c->writes |= WRITE_COMPUTE | WRITE_COMPUTE_SYNC;
  return true;
}

/* Some drivers repeat the preceding layer in a 1D array copy or blit.
 * Power of two layer counts keep each layer coordinate exact. */
static uint32_t copy_layers(uint32_t type, uint32_t count)
{
  return type == TEXTURE_1D_ARRAY ? count & -count : count;
}

static void texture_mipmaps(Channel *c, uint32_t id_)
{
  Texture *t = texture_of(c, id_, false, false);
  if (!t || t->levels < 2 || !(t->aspect & VK_IMAGE_ASPECT_COLOR_BIT) ||
      is_compressed(t->format))
    return;

  end_rendering(c);
  barrier(c);
  ImageState *img = t->img;
  bool full_blit = !t->mip_storage && !t->is_view && img->refs == 1 &&
                   t->base_level == 0 && t->levels == img->levels &&
                   t->base_layer == 0 && t->layers == img->layers;
  if (full_blit) {
    VkCommandBuffer cb = cbuf(c);
    VkPipelineStageFlags2 src_stage;
    VkAccessFlags2 src_access;
    layout_src_masks(img, &src_stage, &src_access);
    VkImageMemoryBarrier2 start_b[2] = {
      {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = src_stage,
        .srcAccessMask = src_access,
        .dstStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT,
        .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
        .oldLayout = img->layout,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = img->image,
        .subresourceRange = {img->aspect, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS}
      },
      {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = src_stage,
        .srcAccessMask = src_access,
        .dstStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT,
        .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = img->image,
        .subresourceRange = {
          img->aspect, 1, img->levels - 1, 0, VK_REMAINING_ARRAY_LAYERS
        }
      }
    };
    VkDependencyInfo dep = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .imageMemoryBarrierCount = 2,
      .pImageMemoryBarriers = start_b
    };
    g_vk.fn.vkCmdPipelineBarrier2(cb, &dep);
    c->batch->had_layout_transition = true;
    if (img->layout == VK_IMAGE_LAYOUT_GENERAL)
      c->st.dirty |= DIRTY_SET;

    int32_t w = t->width, h = t->height, d = t->depth;
    for (uint32_t level = 1; level < t->levels; level++) {
      int32_t nw = MIME_MAX(w / 2, 1);
      int32_t nh = MIME_MAX(h / 2, 1);
      int32_t nd = MIME_MAX(d / 2, 1);
      for (uint32_t i = 0; i < t->layers;) {
        uint32_t count = copy_layers(t->type, t->layers - i);
        VkImageBlit region = {
          .srcSubresource = {t->aspect, level - 1, i, count},
          .srcOffsets = {{0, 0, 0}, {w, h, d}},
          .dstSubresource = {t->aspect, level, i, count},
          .dstOffsets = {{0, 0, 0}, {nw, nh, nd}}
        };
        g_vk.fn.vkCmdBlitImage(cb, t->image,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                               &region, VK_FILTER_LINEAR);
        i += count;
      }
      VkImageMemoryBarrier2 step = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT,
        .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT,
        .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = img->image,
        .subresourceRange = {
          img->aspect, level, 1, 0, VK_REMAINING_ARRAY_LAYERS
        }
      };
      VkDependencyInfo step_dep = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &step
      };
      g_vk.fn.vkCmdPipelineBarrier2(cb, &step_dep);
      w = nw;
      h = nh;
      d = nd;
    }

    VkPipelineStageFlags2 dst_stage =
      VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT |
      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    VkImageMemoryBarrier2 done_b = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
      .srcStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT,
      .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
      .dstStageMask = dst_stage,
      .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = img->image,
      .subresourceRange = {
        img->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS
      }
    };
    VkDependencyInfo done_dep = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .imageMemoryBarrierCount = 1,
      .pImageMemoryBarriers = &done_b
    };
    g_vk.fn.vkCmdPipelineBarrier2(cb, &done_dep);
    img->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    img->write_stage = 0;
    img->write_access = 0;
    img->read_stages = dst_stage;
    return;
  }

  transition_image(c, img, VK_IMAGE_LAYOUT_GENERAL,
                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                   VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                   false);
  int32_t w = t->width, h = t->height, d = t->depth;
  bool blit = false;
  for (uint32_t level = 1; level < t->levels; level++) {
    int32_t nw = MIME_MAX(w / 2, 1);
    int32_t nh = MIME_MAX(h / 2, 1);
    int32_t nd = MIME_MAX(d / 2, 1);

    /* Large levels favor the blitter. Compute avoids its setup cost on
     * the smaller levels and samples the same texel centers. */
    if (t->mip_storage && !t->is_view && img->refs == 1 &&
        (uint64_t)w * h <= (4u << 20) && mip_level(c, t, level, nw, nh)) {
      blit = false;
    }
    else {
      if (blit) {
        VkMemoryBarrier2 mb = {
          VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr,
          VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
          VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT
        };
        VkDependencyInfo dep = {
          VK_STRUCTURE_TYPE_DEPENDENCY_INFO, nullptr, 0, 1, &mb
        };
        g_vk.fn.vkCmdPipelineBarrier2(cbuf(c), &dep);
      }
      else if (level > 1) {
        barrier(c);
      }
      for (uint32_t i = 0; i < t->layers;) {
        uint32_t count = copy_layers(t->type, t->layers - i);
        VkImageBlit region = {
          .srcSubresource = {t->aspect, t->base_level + level - 1,
                             t->base_layer + i, count},
          .srcOffsets = {{0, 0, 0}, {w, h, d}},
          .dstSubresource = {t->aspect, t->base_level + level,
                             t->base_layer + i, count},
          .dstOffsets = {{0, 0, 0}, {nw, nh, nd}}
        };
        g_vk.fn.vkCmdBlitImage(cbuf(c), t->image, VK_IMAGE_LAYOUT_GENERAL,
                               t->image, VK_IMAGE_LAYOUT_GENERAL, 1,
                               &region, VK_FILTER_LINEAR);
        i += count;
      }
      c->writes |= WRITE_TRANSFER;
      blit = true;
    }
    w = nw;
    h = nh;
    d = nd;
  }
  barrier(c);
}

static void set_uniforms(Channel *c, const MimeGpuSetUniforms *u, uint32_t n)
{
  memcpy(c->st.uniforms, u + 1, n);
  c->st.uniform_bytes = n;
  c->st.uniforms_placed = false;
  c->st.dirty |= DIRTY_UNIFORMS;
}

/* A single pass is faster in place. Look for another dispatch or a
 * shader barrier before a flush, without looking past published records. */
static bool more_compute(const MimeGpuDispatch *d, uint32_t available,
                         uint64_t *reserve)
{
  const uint8_t *at = (const uint8_t *)d + d->cmd.size;
  available -= d->cmd.size;
  if (available < sizeof(MimeGpuCmd))
    return false;
  const MimeGpuCmd *next = (const MimeGpuCmd *)at;
  if (next->op == MIME_GPU_MEMORY_BARRIER) {
    if (available < 2 * sizeof(*next))
      return false;
    next++;
    available -= sizeof(*next);
    if (next->op == MIME_GPU_FENCE || next->op == MIME_GPU_FLUSH)
      return true;
  }
  if (next->op == MIME_GPU_BUFFER_COPY &&
      available >= sizeof(MimeGpuBufferCopy)) {
    const MimeGpuBufferCopy *copy = (const MimeGpuBufferCopy *)next;
    if (copy->local)
      *reserve = copy->size;
    return true;
  }
  return next->op == MIME_GPU_SET_UNIFORMS ||
         next->op == MIME_GPU_SET_STORAGE_BUFFER ||
         next->op == MIME_GPU_DISPATCH ||
         next->op == MIME_GPU_DISPATCH_INDIRECT;
}

/* Ping-pong dispatches swap the bindings without moving the data. */
static bool reuse_storage(Channel *c, uint32_t slots)
{
  if (slots == c->bound_slots)
    return true;
  if ((uint32_t)__builtin_popcount(slots) > c->resident)
    return false;

  uint32_t used = 0;
  for (uint32_t mask = slots; mask; mask &= mask - 1) {
    uint32_t slot = __builtin_ctz(mask);
    const MimeGpuSetStorageBuffer *b = &c->st.storage[slot];
    if (!b->staging)
      return false;
    uint32_t i;
    for (i = 0; i < c->resident; i++) {
      const CachedRange *p = &c->ranges[i];
      if (b->mem.block == p->src.block && b->mem.offset == p->src.offset &&
          b->size == p->size && !(used & (1u << i))) {
        c->storage_offsets[slot] = p->start;
        used |= 1u << i;
        break;
      }
    }
    if (i == c->resident)
      return false;
  }
  c->bound_slots = slots;
  return true;
}

static VkBuffer local_storage(Channel *c, Program *p, const MimeGpuDispatch *d,
                              uint32_t available)
{
  if (c->resident) {
    if (p->local_threads && reuse_storage(c, p->local_slots))
      return c->scratch;
    resolve_scratch(c);
  }
  if (!p->local_threads || d->cmd.op == MIME_GPU_DISPATCH_INDIRECT)
    return VK_NULL_HANDLE;

  const MimeGpuCmd *next =
    (const MimeGpuCmd *)((const uint8_t *)d + d->cmd.size);
  bool commands = available - d->cmd.size >= sizeof(*next) &&
                  next->op == MIME_GPU_COMMAND_BARRIER;
  uint64_t threads = (uint64_t)d->x * d->y * d->z * p->local_threads;
  uint64_t align = g_props.limits.minStorageBufferOffsetAlignment;
  uint64_t total = 0, largest = 0;
  uint32_t count = 0;

  /* Overlapping bindings must keep a common backing store. */
  for (uint32_t mask = p->local_slots; mask; mask &= mask - 1) {
    uint32_t slot = __builtin_ctz(mask);
    const MimeGpuSetStorageBuffer *b = &c->st.storage[slot];
    uint64_t offset;
    total = (total + align - 1) & -align;
    if (!b->staging || !b->size || b->size > MIME_GPU_MAX_BLOCK_SIZE - total ||
        !heap(c, &b->mem, b->size, &offset))
      return VK_NULL_HANDLE;
    commands |= b->staging == MIME_GPU_STORAGE_COMMANDS;
    largest = MIME_MAX(largest, b->size);

    for (uint32_t i = 0; i < count; i++) {
      const CachedRange *r = &c->ranges[i];
      if (b->mem.block == r->src.block && r->src.offset < offset + b->size &&
          offset < r->src.offset + r->size)
        return VK_NULL_HANDLE;
    }
    c->storage_offsets[slot] = total;
    c->ranges[count++] = (CachedRange){b->mem, total, b->size};
    total += b->size;
  }
  if (largest < (64u << 10) || threads * (commands ? 64 : 4) < largest)
    return VK_NULL_HANDLE;
  uint64_t reserve = 0;
  if (!commands && !more_compute(d, available, &reserve) &&
      c->candidate != p->local_slots) {
    c->candidate = p->local_slots;
    return VK_NULL_HANDLE;
  }
  uint64_t start = (total + align - 1) & -align;
  if (reserve > MIME_GPU_MAX_BLOCK_SIZE - start)
    reserve = 0;
  if (!storage_scratch(c, start + reserve))
    return VK_NULL_HANDLE;

  VkCommandBuffer cb = cbuf(c);
  barrier(c);
  for (uint32_t i = 0; i < count; i++) {
    const CachedRange *r = &c->ranges[i];
    VkBufferCopy copy = {r->src.offset, r->start, r->size};
    VkBuffer src = c->blocks[r->src.block];
    g_vk.fn.vkCmdCopyBuffer(cb, src, c->scratch, 1, &copy);
  }
  c->writes |= WRITE_TRANSFER;
  c->st.dirty |= DIRTY_SET;
  c->resident = count;
  c->bound_slots = p->local_slots;
  return c->scratch;
}

/* Keep the producer in VRAM even when only a few bytes go to the CPU.
 * A copy that straddles a cached destination needs the original buffer. */
static bool copy_storage(Channel *c, const MimeGpuBufferCopy *b,
                         VkBufferCopy *region, VkBuffer *target)
{
  const CachedRange *src = nullptr, *dst = nullptr;
  for (uint32_t i = 0; i < c->resident; i++) {
    const CachedRange *r = &c->ranges[i];
    if (local_range(r, &b->src, b->size))
      src = r;
    if (r->src.block != b->dst.block ||
        r->src.offset + r->size <= b->dst.offset ||
        b->dst.offset + b->size <= r->src.offset)
      continue;
    if (!local_range(r, &b->dst, b->size))
      return false;
    dst = r;
  }
  if (!src || src == dst)
    return false;
  if (!dst && b->local && c->resident < MIME_GPU_MAX_STORAGE_BLOCKS) {
    const CachedRange *last = &c->ranges[c->resident - 1];
    uint64_t align = g_props.limits.minStorageBufferOffsetAlignment;
    uint64_t start = (last->start + last->size + align - 1) & -align;
    if (start + b->size <= c->scratch_size) {
      c->ranges[c->resident] = (CachedRange){b->dst, start, b->size};
      dst = &c->ranges[c->resident++];
    }
  }
  region->srcOffset = src->start + b->src.offset - src->src.offset;
  if (dst) {
    *target = c->scratch;
    region->dstOffset = dst->start + b->dst.offset - dst->src.offset;
  }
  return true;
}

static void buffer_copy(Channel *c, const MimeGpuBufferCopy *b)
{
  VkBufferCopy region = {.size = b->size};
  VkBuffer src = heap(c, &b->src, b->size, &region.srcOffset);
  VkBuffer dst = heap(c, &b->dst, b->size, &region.dstOffset);
  if (!src || !dst || !b->size)
    return;

  end_rendering(c);
  if (c->resident) {
    if (copy_storage(c, b, &region, &dst))
      src = c->scratch;
    else
      resolve_scratch(c);
  }
  barrier(c);
  g_vk.fn.vkCmdCopyBuffer(cbuf(c), src, dst, 1, &region);
  if (dst != c->scratch)
    c->batch->writes_guest = true;
  c->writes |= WRITE_TRANSFER;
}

static void dispatch(Channel *c, const MimeGpuDispatch *d, uint32_t available,
                     const MimeGpuMem *groups)
{
  Program *p = program_ready(c, d->program);
  if (!p || !p->compute || !p->compute_pipeline ||
      (!groups && (!d->x || !d->y || !d->z)))
    return;

  const uint32_t size = sizeof(VkDispatchIndirectCommand);
  uint64_t offset = 0;
  VkBuffer buffer = VK_NULL_HANDLE;
  if (groups) {
    buffer = heap(c, groups, size, &offset);
    if (!buffer || (offset & 3))
      return;
  }
  end_rendering(c);
  VkBuffer storage = local_storage(c, p, d, available);
  if (groups && !indirect_source(c, groups, size, &buffer, &offset)) {
    resolve_scratch(c);
    storage = VK_NULL_HANDLE;
  }
  prepare_surfaces(c);
  prepare_images(c, p, false, nullptr, nullptr);
  if (!place_resources(c, p, storage))
    return;

  /* The command processor reads the group counts before the shader runs. */
  if (groups)
    barrier(c);
  else
    dispatch_barrier(c);
  VkCommandBuffer cb = cbuf(c);
  if (c->st.compute_bound != p->compute_pipeline) {
    g_vk.fn.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE,
                              p->compute_pipeline);
    c->st.compute_bound = p->compute_pipeline;
    c->st.dirty |= DIRTY_BIND;
  }
  if (c->st.dirty & (DIRTY_BIND | DIRTY_UNIFORMS)) {
    bind_resources(c, cb, p, VK_PIPELINE_BIND_POINT_COMPUTE);
    c->st.dirty &= ~(DIRTY_BIND | DIRTY_UNIFORMS);
  }
  if (groups) {
    g_vk.fn.vkCmdDispatchIndirect(cb, buffer, offset);
    c->writes |= WRITE_COMPUTE | WRITE_COMPUTE_SYNC;
  }
  else {
    g_vk.fn.vkCmdDispatch(cb, d->x, d->y, d->z);
    c->writes = (c->writes & ~WRITE_COMPUTE_SYNC) | WRITE_COMPUTE;
  }
}

static void copy_image(Channel *c, const MimeGpuCopyImage *ci)
{
  end_rendering(c);
  Texture *src = texture_of(c, ci->src, false, false);
  Texture *dst = texture_of(c, ci->dst, false, false);
  if (!src || !dst || ci->src_level >= src->levels ||
      ci->dst_level >= dst->levels || src->samples != dst->samples ||
      src->format != dst->format)
    return;

  barrier(c);
  bool same_img = src->img == dst->img;
  VkImageLayout src_layout = same_img ? VK_IMAGE_LAYOUT_GENERAL :
                                        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  VkImageLayout dst_layout = same_img ? VK_IMAGE_LAYOUT_GENERAL :
                                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  ImageBarrierBatch barriers = {};
  if (same_img) {
    push_image_barrier(
      c, &barriers, src->img, VK_IMAGE_LAYOUT_GENERAL,
      VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
      VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT, false
    );
  }
  else {
    push_image_barrier(
      c, &barriers, src->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, false
    );
    push_image_barrier(
      c, &barriers, dst->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
      false
    );
  }
  flush_image_barriers(c, &barriers);
  bool s3 = src->type == TEXTURE_3D, d3 = dst->type == TEXTURE_3D;
  for (uint32_t i = 0; i < ci->depth;) {
    uint32_t count = copy_layers(src->type, ci->depth - i);
    uint32_t sz = ci->src_z + i, dz = ci->dst_z + i;
    VkImageCopy region = {
      {src->aspect, src->base_level + ci->src_level,
       src->base_layer + (s3 ? 0 : sz), s3 ? 1 : count},
      {(int32_t)ci->src_x, (int32_t)ci->src_y, s3 ? (int32_t)sz : 0},
      {dst->aspect, dst->base_level + ci->dst_level,
       dst->base_layer + (d3 ? 0 : dz), d3 ? 1 : count},
      {(int32_t)ci->dst_x, (int32_t)ci->dst_y, d3 ? (int32_t)dz : 0},
      {ci->width, ci->height, s3 || d3 ? count : 1}
    };
    g_vk.fn.vkCmdCopyImage(cbuf(c), src->image, src_layout,
                           dst->image, dst_layout, 1, &region);
    i += count;
  }
  dst->img->write_stage = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
  dst->img->write_access = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  dst->img->read_stages = 0;
  c->writes |= WRITE_TRANSFER;
}

static void memory_barrier(Channel *c)
{
  end_rendering(c);
  if (c->writes && !(c->writes & ~(WRITE_COMPUTE | WRITE_COMPUTE_SYNC))) {
    c->writes |= WRITE_COMPUTE_SYNC;
    return;
  }
  c->writes |= WRITE_ALL;
  barrier(c);
}

#define BODY(type) ((const type *)cmd)
#define NEED(type)                                \
  if (cmd->size < sizeof(type)) {                 \
    lose(c, "short record");                       \
    return cmd->size;                             \
  }

/* These commands cannot access the storage binding through another
 * buffer view. Compute and indirect draws check their own bindings. */
static bool keep_storage(uint32_t op)
{
  switch (op) {
  case MIME_GPU_TIMESTAMP:
  case MIME_GPU_CLOCK:
  case MIME_GPU_NOP:
  case MIME_GPU_FENCE:
  case MIME_GPU_FLUSH:
  case MIME_GPU_MEMORY_BARRIER:
  case MIME_GPU_COMMAND_BARRIER:
  case MIME_GPU_DISPATCH:
  case MIME_GPU_DISPATCH_INDIRECT:
  case MIME_GPU_DRAW_INDIRECT:
  case MIME_GPU_BUFFER_COPY:
  case MIME_GPU_TEXTURE_READ:
  case MIME_GPU_CACHE_GEOMETRY:
  case MIME_GPU_PIPELINE_CREATE:
  case MIME_GPU_DEPTH_STENCIL_CREATE:
  case MIME_GPU_SAMPLER_CREATE:
  case MIME_GPU_PASS_BEGIN:
  case MIME_GPU_PASS_END:
  case MIME_GPU_CLEAR:
  case MIME_GPU_BLIT:
  case MIME_GPU_SET_PIPELINE:
  case MIME_GPU_SET_DEPTH_STENCIL:
  case MIME_GPU_SET_RASTER:
  case MIME_GPU_SET_VIEWPORT:
  case MIME_GPU_SET_SCISSOR:
  case MIME_GPU_SET_BLEND_COLOR:
  case MIME_GPU_SET_VERTEX_BUFFER:
  case MIME_GPU_SET_STORAGE_BUFFER:
  case MIME_GPU_SET_UNIFORMS:
  case MIME_GPU_SET_TEXTURE:
    return true;
  default:
    return false;
  }
}

/* A synchronous draw or dispatch can keep its bindings and uniform slot.
 * Any new recording invalidates the batch, even in a different slot. */
static bool submit_single(Channel *c, const MimeGpuCmd *cmd,
                          uint32_t available)
{
  bool compute = cmd->op == MIME_GPU_DISPATCH;
  bool indexed = cmd->op == MIME_GPU_DRAW_INDEXED;
  uint32_t size = compute ? sizeof(MimeGpuDispatch) :
                  indexed ? sizeof(MimeGpuDrawIndexed) : sizeof(MimeGpuDraw);
  uint32_t span = size + (compute ? sizeof(MimeGpuCmd) : 0);
  if (cmd->size != size || available != span + sizeof(MimeGpuFence) ||
      c->rendering || c->deferred_fence || c->active_query_count ||
      c->xfb.requested || c->candidate || c->pixel_count ||
      c->submitted != __atomic_load_n(&c->completed, __ATOMIC_ACQUIRE))
    return false;

  if (compute) {
    if (pass_has_clear(c))
      return false;
    const MimeGpuCmd *after = (const void *)((const uint8_t *)cmd + size);
    if (after->op != MIME_GPU_MEMORY_BARRIER || after->size != sizeof(*after))
      return false;
  }
  else if (!c->pass_live || c->resident) {
    return false;
  }

  const MimeGpuFence *f = (const void *)((const uint8_t *)cmd + span);
  uint64_t fence = f->value;
  if (f->cmd.op != MIME_GPU_FENCE || f->cmd.size != sizeof(*f) || !fence ||
      fence != __atomic_load_n(&c->hdr->want_fence, __ATOMIC_ACQUIRE))
    return false;

  SavedCommand *s = &c->saved;
  uint64_t previous = c->submitted;
  if (s->batch && s->batch->value == previous &&
      s->uniform_bytes == c->st.uniform_bytes &&
      !memcmp(&s->work, cmd, size) &&
      !memcmp(&s->pass, &c->pass, sizeof(c->pass))) {
    if (c->st.program->uniform_size) {
      memcpy(c->uniforms_map + c->st.offsets[0], c->st.uniforms,
             s->uniform_bytes);
      c->st.uniforms_placed = true;
    }
    if (compute) {
      c->st.dirty &= ~DIRTY_UNIFORMS;
      c->writes |= WRITE_COMPUTE | WRITE_COMPUTE_SYNC;
    }
    else {
      c->st.dirty = 0;
      uint32_t w = WRITE_NONE;
      for (int i = 0; i < MIME_GPU_MAX_COLORS; i++)
        if (c->pass_color[i])
          w |= WRITE_COLOR;
      if (c->pass_depth || c->pass_stencil)
        w |= WRITE_DEPTH;
      c->writes |= w ? w : WRITE_ALL;
      preserve_attachments(c);
    }
    submit_batch(c, s->batch, fence);
    return true;
  }

  s->batch = nullptr;
  s->pass = c->pass;
  s->uniform_bytes = c->st.uniform_bytes;
  memcpy(&s->work, cmd, size);
  s->recording = true;
  uint32_t resident = c->resident, slots = c->bound_slots;
  if (compute) {
    dispatch(c, BODY(MimeGpuDispatch), available, nullptr);
    memory_barrier(c);
  }
  else if (indexed) {
    draw_indexed(c, &s->work.indexed, size);
  }
  else {
    draw(c, &s->work.arrays, size);
  }
  s->recording = false;

  Batch *b = c->batch;
  Program *p = c->st.program;
  bool reusable = b && p && !b->had_layout_transition && (!p->uniform_size ||
    (c->st.uniforms_placed && c->st.uniform_range >= s->uniform_bytes));
  if (compute) {
    /* Never repeat a copy into storage. It would undo the last dispatch. */
    reusable = reusable && p->compute && p->local_threads &&
      c->writes == (WRITE_COMPUTE | WRITE_COMPUTE_SYNC) && !c->candidate &&
      resident == c->resident &&
      (!resident || (slots == p->local_slots && slots == c->bound_slots));
  }
  else {
    reusable = reusable && !b->writes_guest && c->rendering && c->st.bound &&
               !c->st.dirty && !c->st.draw_uniforms;
  }
  commit(c, fence);
  if (reusable && !c->hdr->lost && b->value == previous + 1)
    s->batch = b;
  return true;
}

static uint32_t execute(Channel *c, const MimeGpuCmd *cmd, uint32_t available)
{
    if (!c->batch && (cmd->op == MIME_GPU_DRAW ||
                      cmd->op == MIME_GPU_DRAW_INDEXED ||
                      cmd->op == MIME_GPU_DISPATCH) &&
        submit_single(c, cmd, available))
      return available;

    /* Clears change the pass key. Uniforms are rewritten on submission. */
    if (c->saved.batch && cmd->op != MIME_GPU_CLEAR &&
        cmd->op != MIME_GPU_SET_UNIFORMS)
      c->saved.batch = nullptr;

    if (cmd->op == MIME_GPU_RESOLVE_STORAGE ||
        cmd->op == MIME_GPU_READ_STORAGE) {
      NEED(MimeGpuBufferRange);
      if (c->resident || c->pixel_count)
        resolve_ranges(c, BODY(MimeGpuBufferRange));
      c->candidate = 0;
      return cmd->size;
    }

    if (c->pixel_count && cmd->op != MIME_GPU_TEXTURE_UPLOAD &&
        (!keep_storage(cmd->op) || cmd->op == MIME_GPU_BUFFER_COPY ||
         cmd->op == MIME_GPU_DISPATCH ||
         cmd->op == MIME_GPU_DISPATCH_INDIRECT ||
         cmd->op == MIME_GPU_DRAW_INDIRECT))
      resolve_scratch(c);

    if ((c->resident || c->candidate) && !keep_storage(cmd->op)) {
      if (c->resident)
        resolve_scratch(c);
      c->candidate = 0;
    }

    switch (cmd->op) {
    case MIME_GPU_NOP:
        break;
    case MIME_GPU_FENCE: {
        NEED(MimeGpuFence);
        /* Consecutive fences cover the same work. A server wait orders
         * its own accesses, so we can signal on the next submission. */
        uint64_t value = BODY(MimeGpuFence)->value;
        const MimeGpuCmd *next =
          (const MimeGpuCmd *)((const uint8_t *)cmd + cmd->size);
        if (available - cmd->size >= sizeof(*next) &&
            (next->op == MIME_GPU_MEMORY_BARRIER ||
             next->op == MIME_GPU_FENCE))
          c->deferred_fence = value;
        else
          commit(c, value);
        break;
    }
    case MIME_GPU_FLUSH:
        commit(c, 0);
        break;
    case MIME_GPU_TEXTURE_CREATE:
        NEED(MimeGpuTextureCreate);
        texture_create(c, BODY(MimeGpuTextureCreate));
        break;
    case MIME_GPU_TEXTURE_DESTROY:
        NEED(MimeGpuObject);
        if (BODY(MimeGpuObject)->id < c->textures_cap) {
            if (in_pass(c, BODY(MimeGpuObject)->id, false))
                end_rendering(c);
            texture_free(c, &c->textures[BODY(MimeGpuObject)->id]);
        }
        break;
    case MIME_GPU_TEXTURE_BUFFER:
        NEED(MimeGpuTextureBuffer);
        texture_buffer_create(c, BODY(MimeGpuTextureBuffer));
        break;
    case MIME_GPU_TEXTURE_VIEW:
        NEED(MimeGpuTextureView);
        texture_view_create(c, BODY(MimeGpuTextureView));
        break;
    case MIME_GPU_TEXTURE_SWIZZLE:
        NEED(MimeGpuTextureSwizzle);
        texture_swizzle(c, BODY(MimeGpuTextureSwizzle)->id, BODY(MimeGpuTextureSwizzle)->swizzle);
        break;
    case MIME_GPU_TEXTURE_UPLOAD:
    case MIME_GPU_TEXTURE_READ:
        NEED(MimeGpuTextureCopy);
        texture_copy(c, BODY(MimeGpuTextureCopy), cmd->op == MIME_GPU_TEXTURE_UPLOAD);
        break;
    case MIME_GPU_TEXTURE_MIPMAPS:
        NEED(MimeGpuObject);
        texture_mipmaps(c, BODY(MimeGpuObject)->id);
        break;
    case MIME_GPU_BUFFER_COPY:
        NEED(MimeGpuBufferCopy);
        buffer_copy(c, BODY(MimeGpuBufferCopy));
        break;
    case MIME_GPU_PROGRAM_CREATE:
        NEED(MimeGpuProgramCreate);
        program_create(c, BODY(MimeGpuProgramCreate), false);
        break;
    case MIME_GPU_PROGRAM_STAGES:
        NEED(MimeGpuProgramStages);
        program_stages(c, BODY(MimeGpuProgramStages));
        break;
    case MIME_GPU_PROGRAM_DESTROY:
        NEED(MimeGpuObject);
        program_destroy(c, BODY(MimeGpuObject)->id);
        break;
    case MIME_GPU_PIPELINE_CREATE:
        NEED(MimeGpuPipelineCreate);
        pipeline_create(c, BODY(MimeGpuPipelineCreate));
        break;
    case MIME_GPU_DEPTH_STENCIL_CREATE: {
        NEED(MimeGpuDepthStencilCreate);
        const MimeGpuDepthStencilCreate *d = BODY(MimeGpuDepthStencilCreate);
        MimeGpuDepthStencilCreate *state = SLOT(c, depth_states, d->id);
        if (!state)
            lose(c, "cannot allocate depth stencil state");
        else
            *state = *d;
        break;
    }
    case MIME_GPU_SAMPLER_CREATE:
        NEED(MimeGpuSamplerCreate);
        sampler_create(c, BODY(MimeGpuSamplerCreate));
        break;
    case MIME_GPU_SURFACE_CONFIG:
        NEED(MimeGpuSurfaceConfig);
        surface_config(c, BODY(MimeGpuSurfaceConfig));
        break;
    case MIME_GPU_SURFACE_DESTROY:
        NEED(MimeGpuObject);
        surface_destroy(c, BODY(MimeGpuObject)->id);
        break;
    case MIME_GPU_PRESENT: {
        NEED(MimeGpuObject);
        uint32_t size = cmd->size;
        uint64_t fence = 0;
        if (available - size >= sizeof(MimeGpuFence)) {
          const MimeGpuFence *f =
              (const MimeGpuFence *)((const uint8_t *)cmd + size);
          if (f->cmd.op == MIME_GPU_FENCE && f->cmd.size == sizeof(*f)) {
            fence = f->value;
            size += sizeof(*f);
          }
        }
        present(c, BODY(MimeGpuObject)->id, fence);
        return size;
    }
    case MIME_GPU_PASS_BEGIN:
        NEED(MimeGpuPass);
        pass_begin(c, BODY(MimeGpuPass));
        break;
    case MIME_GPU_PASS_END:
        end_rendering(c);
        c->pass_live = false;
        break;
    case MIME_GPU_CLEAR:
        NEED(MimeGpuClear);
        clear(c, BODY(MimeGpuClear));
        break;
    case MIME_GPU_BLIT:
        NEED(MimeGpuBlit);
        if (!blit(c, BODY(MimeGpuBlit)) && g_wave4_formats)
            mime_warn("gpu: channel %u could not blit the requested framebuffer region", c->id);
        break;
    case MIME_GPU_SET_PIPELINE: {
        NEED(MimeGpuObject);
        uint32_t i = BODY(MimeGpuObject)->id;
        c->st.pipeline_id = i < c->pipelines_cap ? i : 0;
        c->st.dirty |= DIRTY_PIPELINE;
        break;
    }
    case MIME_GPU_SET_DEPTH_STENCIL: {
        NEED(MimeGpuSetDepthStencil);
        const MimeGpuSetDepthStencil *s = BODY(MimeGpuSetDepthStencil);
        c->st.has_depth = s->id < c->depth_states_cap;
        if (c->st.has_depth)
            c->st.depth = c->depth_states[s->id];
        c->st.front_ref = s->front_ref;
        c->st.back_ref = s->back_ref;
        c->st.dirty |= DIRTY_DEPTH;
        break;
    }
    case MIME_GPU_SET_RASTER:
        NEED(MimeGpuSetRaster);
        c->st.raster = *BODY(MimeGpuSetRaster);
        c->st.dirty |= DIRTY_RASTER;
        break;
    case MIME_GPU_SET_VIEWPORT: {
        NEED(MimeGpuSetViewport);
        const MimeGpuSetViewport *v = BODY(MimeGpuSetViewport);
        c->st.viewport = (VkViewport){v->x, v->y, v->width, v->height, v->znear, v->zfar};
        c->st.dirty |= DIRTY_VIEWPORT;
        break;
    }
    case MIME_GPU_SET_VIEWPORT_INDEXED: {
        NEED(MimeGpuSetViewportIndexed);
        const MimeGpuSetViewportIndexed *v = BODY(MimeGpuSetViewportIndexed);
        if (v->index < MIME_GPU_MAX_VIEWPORTS) {
            c->st.viewport_own[v->index] = (VkViewport){v->x, v->y, v->width, v->height, v->znear, v->zfar};
            c->st.viewport_own_mask |= 1u << v->index;
            c->st.dirty |= DIRTY_VIEWPORT;
        }
        break;
    }
    case MIME_GPU_SET_SCISSOR_INDEXED: {
        NEED(MimeGpuSetScissorIndexed);
        const MimeGpuSetScissorIndexed *v = BODY(MimeGpuSetScissorIndexed);
        if (v->index < MIME_GPU_MAX_VIEWPORTS) {
            c->st.scissor_own[v->index] = (MimeGpuRect){{}, v->x, v->y, v->width, v->height};
            c->st.scissor_own_mask |= 1u << v->index;
            c->st.dirty |= DIRTY_SCISSOR;
        }
        break;
    }
    case MIME_GPU_SET_SCISSOR:
        NEED(MimeGpuRect);
        c->st.scissor = *BODY(MimeGpuRect);
        c->st.has_scissor = true;
        c->st.dirty |= DIRTY_SCISSOR;
        break;
    case MIME_GPU_SET_BLEND_COLOR:
        NEED(MimeGpuSetBlendColor);
        memcpy(c->st.blend, BODY(MimeGpuSetBlendColor)->rgba, sizeof(c->st.blend));
        c->st.dirty |= DIRTY_BLEND;
        break;
    case MIME_GPU_CACHE_GEOMETRY:
        NEED(MimeGpuBufferRange);
        cache_geometry(c, BODY(MimeGpuBufferRange));
        break;
    case MIME_GPU_SET_VERTEX_BUFFER: {
        NEED(MimeGpuSetVertexBuffer);
        const MimeGpuSetVertexBuffer *v = BODY(MimeGpuSetVertexBuffer);
        if (v->slot < MIME_GPU_MAX_ATTRIBS) {
            c->st.vb[v->slot] = v->mem;
            c->st.vb_mask |= 1u << v->slot;
            c->st.dirty |= DIRTY_VB;
        }
        break;
    }
    case MIME_GPU_SET_UNIFORMS: {
        NEED(MimeGpuSetUniforms);
        const MimeGpuSetUniforms *u = BODY(MimeGpuSetUniforms);
        uint32_t n = u->bytes;
        if (n > sizeof(c->st.uniforms) || n > cmd->size - sizeof(*u)) {
            lose(c, "uniform record");
            return cmd->size;
        }
        set_uniforms(c, u, n);
        break;
    }
    case MIME_GPU_SET_UNIFORM_BUFFER: {
        NEED(MimeGpuSetUniformBuffer);
        const MimeGpuSetUniformBuffer *binding = BODY(MimeGpuSetUniformBuffer);
        if (binding->slot >= MIME_GPU_MAX_UNIFORM_BLOCKS) {
            lose(c, "uniform buffer slot");
            return cmd->size;
        }
        uint32_t stages = (binding->stages & 3) | ((binding->stages & ~3u) ? 1u : 0);
        bool changed = false;
        for (int stage = 0; stage < MIME_GPU_STAGES; stage++) {
            if (!(stages & (1u << stage)))
                continue;
            uint32_t bit = 1u << binding->slot;
            if (!(c->st.uniform_buffer_mask[stage] & bit) ||
                memcmp(&c->st.uniform_buffers[stage][binding->slot], &binding->mem, sizeof(MimeGpuMem)) != 0) {
                c->st.uniform_buffers[stage][binding->slot] = binding->mem;
                c->st.uniform_buffer_mask[stage] |= bit;
                changed = true;
            }
        }
        uint32_t slot = binding->slot;
        const Program *p = c->st.program;
        if (p && slot < p->dynamic_blocks &&
            c->st.dynamic[slot].stages == stages) {
          uint64_t offset;
          VkBuffer buf = heap(c, &binding->mem, c->st.dynamic[slot].range,
                              &offset);
          if (buf && buf == c->st.dynamic[slot].buffer) {
            c->st.offsets[slot + 1] = (uint32_t)offset;
            c->st.dirty |= DIRTY_UNIFORMS;
            break;
          }
        }
        if (changed)
            c->st.dirty |= DIRTY_SET;
        break;
    }
    case MIME_GPU_SET_TEXTURE: {
        NEED(MimeGpuSetTexture);
        const MimeGpuSetTexture *t = BODY(MimeGpuSetTexture);
        if (t->stage < MIME_GPU_STAGES && t->index < MIME_GPU_MAX_TEXTURES) {
            Binding want = {t->id, t->sampler, t->surface != 0};
            Binding *cur = &c->st.tex[t->stage][t->index];
            uint32_t mask = t->id ? (c->st.tex_mask[t->stage] | (1u << t->index))
                                  : (c->st.tex_mask[t->stage] & ~(1u << t->index));
            if (cur->id != want.id || cur->sampler != want.sampler || cur->surface != want.surface ||
                c->st.tex_mask[t->stage] != mask) {
                *cur = want;
                c->st.tex_mask[t->stage] = mask;
                c->st.dirty |= DIRTY_TEXTURES;
            }
        }
        break;
    }
    case MIME_GPU_COMPUTE_PROGRAM_CREATE:
        NEED(MimeGpuProgramCreate);
        program_create(c, BODY(MimeGpuProgramCreate), true);
        break;
    case MIME_GPU_DISPATCH:
        NEED(MimeGpuDispatch);
        dispatch(c, BODY(MimeGpuDispatch), available, nullptr);
        break;
    case MIME_GPU_DISPATCH_INDIRECT: {
      NEED(MimeGpuDispatchIndirect);
      const MimeGpuDispatchIndirect *d = BODY(MimeGpuDispatchIndirect);
      dispatch(c, &d->base, available, &d->groups);
      break;
    }
    case MIME_GPU_SET_STORAGE_BUFFER: {
        NEED(MimeGpuSetStorageBuffer);
        const MimeGpuSetStorageBuffer *b = BODY(MimeGpuSetStorageBuffer);
        if (b->slot >= MIME_GPU_MAX_STORAGE_BLOCKS) {
            lose(c, "storage buffer slot");
            return cmd->size;
        }
        c->bound_slots = 0;
        c->st.storage[b->slot] = *b;
        c->st.dirty |= DIRTY_SET;
        break;
    }
    case MIME_GPU_SET_IMAGE: {
        NEED(MimeGpuSetImage);
        const MimeGpuSetImage *im = BODY(MimeGpuSetImage);
        if (im->slot >= MIME_GPU_MAX_IMAGES) {
            lose(c, "image slot");
            return cmd->size;
        }
        c->st.images[im->slot] = *im;
        if (im->id) {
          Texture *t = texture_of(c, im->id, false, false);
          if (t && (t->aspect & VK_IMAGE_ASPECT_COLOR_BIT) &&
              !t->img->has_storage) {
            if (c->rendering)
              end_rendering(c);
            texture_upgrade(c, t, true, false);
          }
        }
        c->st.dirty |= DIRTY_SET;
        break;
    }
    case MIME_GPU_COMMAND_BARRIER:
    case MIME_GPU_MEMORY_BARRIER:
        memory_barrier(c);
        break;
    case MIME_GPU_COPY_IMAGE:
        NEED(MimeGpuCopyImage);
        copy_image(c, BODY(MimeGpuCopyImage));
        break;
    case MIME_GPU_DRAW_INDIRECT:
        NEED(MimeGpuDrawIndirect);
        multi_draw(c, BODY(MimeGpuDrawIndirect));
        break;
    case MIME_GPU_DRAW:
        NEED(MimeGpuDraw);
        return draw(c, BODY(MimeGpuDraw), available);
    case MIME_GPU_DRAW_INDEXED:
        NEED(MimeGpuDrawIndexed);
        return draw_indexed(c, BODY(MimeGpuDrawIndexed), available);
    case MIME_GPU_XFB_BUFFERS:
        NEED(MimeGpuXfbBuffers);
        xfb_buffers(c, BODY(MimeGpuXfbBuffers));
        break;
    case MIME_GPU_XFB_CONTROL:
        NEED(MimeGpuXfbControl);
        xfb_control(c, BODY(MimeGpuXfbControl));
        break;
    case MIME_GPU_TIMESTAMP:
      NEED(MimeGpuQuery);
      timestamp(c, &BODY(MimeGpuQuery)->result);
      break;
    case MIME_GPU_CLOCK: {
      uint64_t ticks;
      if (!g_clock_bits || !device_time(&ticks))
        lose(c, "cannot read the device clock");
      else
        c->hdr->clock_ticks = (ticks - g_clock_origin) & g_clock_mask;
      break;
    }
    case MIME_GPU_QUERY_BEGIN:
        NEED(MimeGpuQuery);
        query_begin(c, BODY(MimeGpuQuery));
        break;
    case MIME_GPU_QUERY_END:
        NEED(MimeGpuQuery);
        query_end(c, BODY(MimeGpuQuery));
        break;
    case MIME_GPU_DRAW_XFB:
        NEED(MimeGpuDrawXfb);
        draw_xfb(c, BODY(MimeGpuDrawXfb));
        break;
    default:
        lose(c, "unknown command");
        break;
    }
    return cmd->size;
}

/* spins a little before sleeping: a guest in the middle of a frame publishes again within microseconds. */
static bool channel_stopping(Channel *c)
{
    return __atomic_load_n(&c->stop, __ATOMIC_ACQUIRE);
}

static bool channel_ready(Channel *c, uint64_t get)
{
    return __atomic_load_n(&c->hdr->put, __ATOMIC_ACQUIRE) != get || channel_stopping(c) || channel_lost(c);
}

static bool wait_for_work(Channel *c, uint64_t get)
{
    /* submits pending work before sleeping unless the guest immediately supplies more. */
    if (c->batch) {
      uint64_t budget = __atomic_load_n(&c->batch_ns, __ATOMIC_RELAXED) < 500000
                          ? 60000ull
                          : 40000ull;
      uint64_t end = now_ns() + budget;
      for (;;) {
        for (int i = 0; i < 64; i++) {
          if (channel_ready(c, get))
            return !channel_stopping(c);
          cpu_relax();
        }
        if (now_ns() >= end)
          break;
      }
      commit(c, 0);
    }
    for (int i = 0; i < 1024; i++) {
        if (channel_ready(c, get))
            return !channel_stopping(c);
        cpu_relax();
    }
    __atomic_store_n(&c->hdr->host_idle, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&c->hdr->put, __ATOMIC_SEQ_CST) == get) {
        while (!channel_stopping(c) && !channel_lost(c) && !mime_wake_wait(c->kick, 100) &&
               __atomic_load_n(&c->hdr->put, __ATOMIC_ACQUIRE) == get)
            ;
    }
    __atomic_store_n(&c->hdr->host_idle, 0, __ATOMIC_SEQ_CST);
    return !channel_stopping(c);
}

static void *channel_main(void *arg)
{
    Channel *c = arg;
    mime_set_thread_name("mime-gpu");
    uint64_t get = c->hdr->get;
    for (;;) {
        for (int n = 0; n < 4096; n++) {
            uint64_t put = __atomic_load_n(&c->hdr->put, __ATOMIC_ACQUIRE);
            if (put == get || channel_lost(c))
                break;
            uint64_t pos = get % MIME_GPU_RING_SIZE;
            const MimeGpuCmd *cmd = (const MimeGpuCmd *)(c->ring + pos);
            if (put - get > MIME_GPU_RING_SIZE || cmd->size < sizeof(MimeGpuCmd) || (cmd->size & 7) ||
                cmd->size > put - get || pos + cmd->size > MIME_GPU_RING_SIZE) {
                lose(c, "bad ring record");
                break;
            }
            uint64_t available = put - get;
            if (available > MIME_GPU_RING_SIZE - pos)
                available = MIME_GPU_RING_SIZE - pos;
            get += execute(c, cmd, (uint32_t)available);
            if ((n & 127) == 127 || get == put)
                __atomic_store_n(&c->hdr->get, get, __ATOMIC_RELEASE);
        }
        if (c->deferred_fence)
            commit(c, 0);
        if (channel_lost(c)) {
            /* loss is terminal: discard unread records, wake the guest, and close join us. */
            __atomic_store_n(&c->hdr->get, __atomic_load_n(&c->hdr->put, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
            signal_fence(c, UINT64_MAX >> 1);
            break;
        }
        if (__atomic_load_n(&c->hdr->put, __ATOMIC_ACQUIRE) == get && !wait_for_work(c, get))
            break;
    }
    commit(c, 0);
    return nullptr;
}

/* ---------------------------------------------------------------- hypercalls */

static bool add_block(Channel *c, uint32_t index, uint64_t pa, uint64_t size)
{
  uint8_t *base = mime_vm_phys(c->vm, pa, size);
  if (!base || index >= MIME_GPU_MAX_BLOCKS || c->blocks[index] ||
      (uintptr_t)base % g_vk.import_alignment || size % g_vk.import_alignment)
    return false;

  const VkExternalMemoryHandleTypeFlagBits kind =
    VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
  VkMemoryHostPointerPropertiesEXT props = {
    VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT
  };
  if (!g_host_pointer ||
      g_host_pointer(g_vk.device, kind, base, &props) != VK_SUCCESS)
    return false;

  VkExternalMemoryBufferCreateInfo ext = {
    VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr, kind
  };
  VkBufferCreateInfo bi = {
    .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
    .pNext = &ext,
    .size = size,
    .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
             VK_BUFFER_USAGE_TRANSFER_DST_BIT |
             VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
             VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
             VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
             VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
             VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
             VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT,
    .sharingMode = VK_SHARING_MODE_EXCLUSIVE
  };
  if (g_xfb)
    bi.usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT;

  VkBuffer buffer;
  if (g_vk.fn.vkCreateBuffer(g_vk.device, &bi, nullptr, &buffer) != VK_SUCCESS)
    return false;

  VkMemoryRequirements req;
  g_vk.fn.vkGetBufferMemoryRequirements(g_vk.device, buffer, &req);
  uint32_t bits = req.memoryTypeBits & props.memoryTypeBits;
  int32_t type = memory_type(bits, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  if (type < 0)
    type = memory_type(bits, 0);
  if (type < 0 || req.size > size) {
    g_vk.fn.vkDestroyBuffer(g_vk.device, buffer, nullptr);
    return false;
  }

  bool large = size >= MIME_GPU_MAX_BLOCK_SIZE;
  if (large)
    mvk_prefault(base, size);

  VkImportMemoryHostPointerInfoEXT import = {
    VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, nullptr, kind, base
  };
  VkMemoryAllocateInfo ai = {
    VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &import, size, (uint32_t)type
  };
  VkDeviceMemory memory;
  if (g_vk.fn.vkAllocateMemory(g_vk.device, &ai, nullptr, &memory) !=
      VK_SUCCESS) {
    g_vk.fn.vkDestroyBuffer(g_vk.device, buffer, nullptr);
    return false;
  }
  if (g_vk.fn.vkBindBufferMemory(g_vk.device, buffer, memory, 0) !=
      VK_SUCCESS) {
    g_vk.fn.vkFreeMemory(g_vk.device, memory, nullptr);
    g_vk.fn.vkDestroyBuffer(g_vk.device, buffer, nullptr);
    return false;
  }
  if (large)
    mime_kvm_prefault(c->vm, pa, size);

  c->block_base[index] = base;
  c->block_size[index] = size;
  c->block_memory[index] = memory;
  __atomic_store_n(&c->blocks[index], buffer, __ATOMIC_RELEASE);
  return true;
}

/* the dummy textures unbound samplers read, one per view type: opaque black. */
static void init_dummies(Channel *c)
{
    static pthread_mutex_t once = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&once);
    if (g_default_sampler) {
        pthread_mutex_unlock(&once);
        return;
    }
    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .maxLod = 0.25f};
    g_vk.fn.vkCreateSampler(g_vk.device, &si, nullptr, &g_default_sampler);
    static const uint32_t types[] = {TEXTURE_1D, TEXTURE_1D_ARRAY, TEXTURE_2D, TEXTURE_2D_ARRAY,
                                     TEXTURE_2D_MS, TEXTURE_CUBE, TEXTURE_CUBE_ARRAY, TEXTURE_3D};
    for (int i = 0; i < 8; i++) {
        uint32_t t = types[i];
        uint32_t layers = t == TEXTURE_CUBE || t == TEXTURE_CUBE_ARRAY ? 6 : 1;
        if (!texture_make_ex(&g_dummy[t], t, 70, 1, 1, layers, 1,
                             t == TEXTURE_2D_MS ? 4 : 1, t == TEXTURE_2D_MS,
                             true))
            continue;
        g_dummy[t].swizzle = 0x05040302;
        g_dummy[t].sampled = sampled_view(&g_dummy[t]);
        if (t != TEXTURE_2D_MS) {
          transition_image(c, g_dummy[t].img,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                           VK_ACCESS_2_TRANSFER_WRITE_BIT, true);
          VkClearColorValue black = {{0, 0, 0, 1}};
          VkImageSubresourceRange all = {
            VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS
          };
          g_vk.fn.vkCmdClearColorImage(cbuf(c), g_dummy[t].image,
                                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                       &black, 1, &all);
          g_dummy[t].img->write_stage = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
          g_dummy[t].img->write_access = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        }
        VkPipelineStageFlags2 dst_stage =
          VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT |
          VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        transition_image(c, g_dummy[t].img,
                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, dst_stage,
                         VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, false);
        g_dummy[t].img->write_stage = 0;
        g_dummy[t].img->write_access = 0;
        g_dummy[t].img->read_stages = dst_stage;
    }
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, 64,
                             VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
                                 VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                             VK_SHARING_MODE_EXCLUSIVE};
    static Alloc texel_mem;
    if (g_vk.fn.vkCreateBuffer(g_vk.device, &bi, nullptr, &g_dummy_texel_buffer) == VK_SUCCESS) {
        VkMemoryRequirements req;
        g_vk.fn.vkGetBufferMemoryRequirements(g_vk.device, g_dummy_texel_buffer, &req);
        if (allocate(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &texel_mem) &&
            g_vk.fn.vkBindBufferMemory(g_vk.device, g_dummy_texel_buffer, texel_mem.memory, texel_mem.offset) == VK_SUCCESS) {
            g_vk.fn.vkCmdFillBuffer(cbuf(c), g_dummy_texel_buffer, 0, 64, 0);
            static const VkFormat formats[3] = {VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_SINT,
                                                VK_FORMAT_R32G32B32A32_UINT};
            for (int i = 0; i < 3; i++) {
                VkBufferViewCreateInfo vi = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, nullptr, 0, g_dummy_texel_buffer,
                                             formats[i], 0, 64};
                g_vk.fn.vkCreateBufferView(g_vk.device, &vi, nullptr, &g_dummy_texel[i]);
            }
        }
    }
    c->writes |= WRITE_TRANSFER;
    commit(c, 0);
    wait_value(c, c->submitted);
    c->writes = WRITE_NONE;
    pthread_mutex_unlock(&once);
}

static bool create_ring(Channel *c)
{
  VkBufferCreateInfo bi = {
    .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
    .size = RING_BYTES,
    .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
             VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
             VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
    .sharingMode = VK_SHARING_MODE_EXCLUSIVE
  };
  VkBuffer buffer;
  if (g_vk.fn.vkCreateBuffer(g_vk.device, &bi, nullptr, &buffer) != VK_SUCCESS)
    return false;
  c->uniforms = buffer;

  VkMemoryRequirements req;
  g_vk.fn.vkGetBufferMemoryRequirements(g_vk.device, buffer, &req);
  VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                  VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  VkMemoryPropertyFlags local = visible | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
  uint32_t types = req.memoryTypeBits;
  while (types) {
    int32_t type = memory_type(types, local);
    if (type < 0)
      type = memory_type(types, visible);
    if (type < 0)
      break;
    types &= ~(1u << type);

    VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = (uint32_t)type
    };
    VkDeviceMemory memory;
    if (g_vk.fn.vkAllocateMemory(g_vk.device, &ai, nullptr, &memory) !=
        VK_SUCCESS)
      continue;

    void *map;
    if (g_vk.fn.vkMapMemory(g_vk.device, memory, 0, VK_WHOLE_SIZE, 0, &map) !=
        VK_SUCCESS) {
      g_vk.fn.vkFreeMemory(g_vk.device, memory, nullptr);
      continue;
    }

    c->uniforms_mem = memory;
    c->uniforms_map = map;
    return g_vk.fn.vkBindBufferMemory(g_vk.device, buffer, memory, 0) ==
           VK_SUCCESS;
  }
  return false;
}

static void destroy_ring(Channel *c)
{
  if (c->uniforms)
    g_vk.fn.vkDestroyBuffer(g_vk.device, c->uniforms, nullptr);
  if (c->uniforms_mem)
    g_vk.fn.vkFreeMemory(g_vk.device, c->uniforms_mem, nullptr);
}

uint64_t mime_gpu_open(MimeVm *vm, uint64_t pa, uint64_t size, uint64_t *channel)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, init_device);
    if (!g_ok || size != MIME_GPU_CHANNEL_SIZE)
        return MIME_HC_STATUS_UNSUPPORTED;
    uint8_t *base = mime_vm_phys(vm, pa, size);
    if (!base)
        return MIME_HC_STATUS_INVALID;
    Channel *c = calloc(1, sizeof(Channel));
    if (!c)
      return MIME_HC_STATUS_NO_MEMORY;
    c->vm = vm;
    c->hdr = (MimeGpuHeader *)base;
    c->st.raster.line_width = 1.0f;
    c->hdr->vendor_id = g_props.vendorID;
    c->hdr->driver_version = g_props.driverVersion;
    snprintf(c->hdr->renderer, sizeof(c->hdr->renderer), "%s", g_props.deviceName);
    c->hdr->features = (g_storage ? MIME_GPU_FEATURE_COMPUTE : 0) | (g_clip_control ? MIME_GPU_FEATURE_CLIP_CONTROL : 0);
    c->hdr->features |= MIME_GPU_FEATURE_PIXEL_BUFFER;
    if (g_disable_ffp_variants)
        c->hdr->features |= MIME_GPU_FEATURE_DISABLE_FFP_VARIANTS;
    if (g_wave4_formats) {
        c->hdr->features |= MIME_GPU_FEATURE_GL_WAVE4;
        if (g_d24 && g_d24s8)
            c->hdr->features |= MIME_GPU_FEATURE_DEPTH24;
        if (g_ds_resolve)
            c->hdr->features |= MIME_GPU_FEATURE_DS_RESOLVE;
    }
    if (g_clock_bits) {
      c->hdr->features |= MIME_GPU_FEATURE_TIMER;
      c->hdr->timer_mask = g_clock_mask;
      c->hdr->timer_period = g_props.limits.timestampPeriod;
      c->hdr->timer_bits = g_clock_bits;
    }
    if (g_provoking_last)
      c->hdr->features |= MIME_GPU_FEATURE_PROVOKING_LAST;
    if (g_props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
      c->hdr->features |= MIME_GPU_FEATURE_GEOMETRY_CACHE;
      if (g_storage)
        c->hdr->features |= MIME_GPU_FEATURE_LOCAL_STORAGE;
    }
    /* Dispatch is independent of the multi-draw feature and its limit. */
    if (g_indirect || g_storage) {
      c->hdr->features |= MIME_GPU_FEATURE_INDIRECT;
      c->hdr->max_draws = g_indirect;
      if (g_indirect_count)
        c->hdr->features |= MIME_GPU_FEATURE_INDIRECT_COUNT;
    }
    c->ring = base + MIME_GPU_HEADER_SIZE;
    c->hdr->features |= (g_geometry ? MIME_GPU_FEATURE_GEOMETRY : 0) | (g_tessellation ? MIME_GPU_FEATURE_TESSELLATION : 0) |
                        (g_xfb && g_queries ? MIME_GPU_FEATURE_FEEDBACK : 0) |
                        (g_queries ? MIME_GPU_FEATURE_QUERY : 0) | (g_viewports > 1 ? MIME_GPU_FEATURE_VIEWPORTS : 0) |
                        (g_fp64 ? MIME_GPU_FEATURE_FP64 : 0) | (g_dual_blend ? MIME_GPU_FEATURE_DUAL_BLEND : 0) |
                        (g_cube_array ? MIME_GPU_FEATURE_CUBE_ARRAY : 0) | MIME_GPU_FEATURE_TEXEL_BUFFER |
                        MIME_GPU_FEATURE_TEXTURE_VIEW;
    pthread_mutex_init(&c->retire_lock, nullptr);
    pthread_mutex_init(&c->query_lock, nullptr);
    pthread_cond_init(&c->retire_cond, nullptr);
    bool ok = add_block(c, 0, pa, size);
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                  VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, g_family};
    ok = ok && g_vk.fn.vkCreateCommandPool(g_vk.device, &pi, nullptr, &c->pool) == VK_SUCCESS;
    VkSemaphoreTypeCreateInfo type = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
    ok = ok && g_vk.fn.vkCreateSemaphore(g_vk.device, &si, nullptr, &c->timeline) == VK_SUCCESS;
    ok = ok && create_ring(c);
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 1; ok && i < MAX_CHANNELS; i++) {
        if (!g_channels[i]) {
            c->kick = mime_wake_create_port(vm, MIME_GPU_KICK_PORT, i);
            if (c->kick) {
                c->id = i;
                g_channels[i] = c;
            }
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (!ok || !c->id) {
        mime_warn("gpu: cannot open a channel");
        destroy_ring(c);
        if (c->timeline)
            g_vk.fn.vkDestroySemaphore(g_vk.device, c->timeline, nullptr);
        if (c->pool)
            g_vk.fn.vkDestroyCommandPool(g_vk.device, c->pool, nullptr);
        if (c->blocks[0]) {
            g_vk.fn.vkDestroyBuffer(g_vk.device, c->blocks[0], nullptr);
            g_vk.fn.vkFreeMemory(g_vk.device, c->block_memory[0], nullptr);
        }
        free(c);
        return MIME_HC_STATUS_NO_MEMORY;
    }
    pthread_create(&c->retirer, nullptr, retire_main, c);
    init_dummies(c);
    pthread_create(&c->thread, nullptr, channel_main, c);
    *channel = c->id;
    return MIME_HC_STATUS_OK;
}

uint64_t mime_gpu_add_block(MimeVm *vm, uint64_t channel, uint64_t index, uint64_t pa, uint64_t size)
{
    Channel *c = find_channel(channel);
    if (!c || c->vm != vm)
        return MIME_HC_STATUS_NOT_FOUND;
    return add_block(c, (uint32_t)index, pa, size) ? MIME_HC_STATUS_OK : MIME_HC_STATUS_INVALID;
}

void mime_gpu_kick(uint64_t channel)
{
    pthread_mutex_lock(&g_lock);
    Channel *c = channel < MAX_CHANNELS ? g_channels[channel] : nullptr;
    if (c && c->kick)
        mime_wake_signal(c->kick);
    pthread_mutex_unlock(&g_lock);
}

void mime_gpu_close_all(void)
{
    for (uint64_t i = 0; i < MAX_CHANNELS; i++)
        mime_gpu_close(i);
}

void mime_gpu_close(uint64_t channel)
{
    pthread_mutex_lock(&g_lock);
    Channel *c = channel < MAX_CHANNELS ? g_channels[channel] : nullptr;
    if (c)
        g_channels[channel] = nullptr;
    pthread_mutex_unlock(&g_lock);
    if (!c)
        return;
    __atomic_store_n(&c->stop, true, __ATOMIC_SEQ_CST);
    if (c->kick)
        mime_wake_signal(c->kick);
    pthread_join(c->thread, nullptr);

    end_rendering(c);
    for (uint32_t i = 0; i < c->surfaces_cap; i++)
        if (c->surfaces[i].live || c->surfaces[i].rendered || c->surfaces[i].chain)
            surface_destroy(c, i);
    commit(c, 0);
    wait_value(c, c->submitted);
    pthread_mutex_lock(&c->retire_lock);
    c->retire_stop = true;
    pthread_cond_broadcast(&c->retire_cond);
    pthread_mutex_unlock(&c->retire_lock);
    pthread_join(c->retirer, nullptr);
    destroy_queries(c);

    for (uint32_t i = 0; i < c->textures_cap; i++)
        texture_free(nullptr, &c->textures[i]);
    for (uint32_t i = 0; i < c->pipelines_cap; i++)
        for (int k = 0; k < PIPELINE_VARIANTS; k++)
            if (c->pipelines[i].variants[k])
                g_vk.fn.vkDestroyPipeline(g_vk.device, c->pipelines[i].variants[k], nullptr);
    for (uint32_t i = 0; i < c->programs_cap; i++)
        if (c->programs[i])
            program_free(c->programs[i]);
    program_stages_clear(c);
    for (uint32_t i = 0; i < c->samplers_cap; i++)
        if (c->samplers[i])
            g_vk.fn.vkDestroySampler(g_vk.device, c->samplers[i], nullptr);
    for (int i = 0; i < 16; i++)
        if (c->clear_pipelines[i])
            g_vk.fn.vkDestroyPipeline(g_vk.device, c->clear_pipelines[i], nullptr);
    if (c->clear_layout)
        g_vk.fn.vkDestroyPipelineLayout(g_vk.device, c->clear_layout, nullptr);
    for (uint32_t i = 0; i < c->garbage_count; i++)
        destroy_garbage(&c->garbage[i]);
    for (int i = 0; i < MAX_BATCHES; i++)
        for (uint32_t k = 0; k < c->batches[i].pool_count; k++)
            g_vk.fn.vkDestroyDescriptorPool(g_vk.device, c->batches[i].pools[k], nullptr);
    for (uint32_t i = 0; i < c->spare_count; i++)
        g_vk.fn.vkDestroyDescriptorPool(g_vk.device, c->spare_pools[i], nullptr);
    if (c->mip.pipeline)
      g_vk.fn.vkDestroyPipeline(g_vk.device, c->mip.pipeline, nullptr);
    if (c->mip.layout)
      g_vk.fn.vkDestroyPipelineLayout(g_vk.device, c->mip.layout, nullptr);
    if (c->mip.set)
      g_vk.fn.vkDestroyDescriptorSetLayout(g_vk.device, c->mip.set, nullptr);
    if (c->mip.sampler)
      g_vk.fn.vkDestroySampler(g_vk.device, c->mip.sampler, nullptr);
    g_vk.fn.vkDestroyCommandPool(g_vk.device, c->pool, nullptr);
    g_vk.fn.vkDestroySemaphore(g_vk.device, c->timeline, nullptr);
    if (c->scratch)
        g_vk.fn.vkDestroyBuffer(g_vk.device, c->scratch, nullptr);
    release_alloc(&c->scratch_memory);
    for (uint32_t i = 0; i < GEOMETRY_PAGES; i++) {
      GeometryPage *page = &c->geometry[i];
      if (page->buffer)
        g_vk.fn.vkDestroyBuffer(g_vk.device, page->buffer, nullptr);
      release_alloc(&page->memory);
    }
    destroy_ring(c);
    for (int i = 0; i < MIME_GPU_MAX_BLOCKS; i++) {
        if (c->blocks[i]) {
            g_vk.fn.vkDestroyBuffer(g_vk.device, c->blocks[i], nullptr);
            g_vk.fn.vkFreeMemory(g_vk.device, c->block_memory[i], nullptr);
        }
    }
    free(c->textures);
    free(c->programs);
    free(c->pipelines);
    free(c->depth_states);
    free(c->samplers);
    free(c->surfaces);
    free(c->garbage);
    free(c->spare_pools);
    mime_wake_destroy(c->vm, c->kick);
    pthread_mutex_destroy(&c->retire_lock);
    pthread_cond_destroy(&c->retire_cond);
    free(c);

    bool any_channel = false;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 1; i < MAX_CHANNELS && !any_channel; i++)
        any_channel = g_channels[i] != nullptr;
    pthread_mutex_unlock(&g_lock);
    pthread_mutex_lock(&g_blocks_lock);
    Block *to_free = sweep_empty_blocks_locked(any_channel);
    pthread_mutex_unlock(&g_blocks_lock);
    if (to_free)
        free_blocks_unlocked(to_free);
}
