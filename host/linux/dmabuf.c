#include "dmabuf.h"
#include "wayland.h"
#include "linux-dmabuf-v1.h"

#include <errno.h>
#include <linux/dma-buf.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

typedef struct DmaImage {
  VkImage image;
  VkDeviceMemory memory;
  int fd;
  struct zwp_linux_buffer_params_v1 *params;
  struct wl_buffer *buffer;
  bool attached;
} DmaImage;

struct MvkDmaImages {
  struct wl_display *display;
  struct wl_surface *surface;
  struct wl_event_queue *events;
  struct wl_callback *frame;
  uint64_t requested;
  PFN_vkGetMemoryFdKHR get_memory_fd;
  DmaImage slots[MVK_DMA_IMAGES];
  unsigned next;
};

bool mvk_dma_enable(const VkExtensionProperties *properties, uint32_t count,
                    const char **names, uint32_t *used, uint32_t api)
{
  static const char *const extensions[MVK_DMA_EXTENSIONS] = {
    VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
    VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
    VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME,
    VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME,
    VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME,
    VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME
  };
  if (api < VK_API_VERSION_1_1)
    return false;

  uint32_t n = *used;
  for (unsigned i = 0; i < MVK_DMA_EXTENSIONS; i++) {
    if (api >= VK_API_VERSION_1_2 &&
        !strcmp(extensions[i], VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME))
      continue;
    uint32_t j = 0;
    while (j < count && strcmp(properties[j].extensionName, extensions[i]))
      j++;
    if (j == count) {
      if (!strcmp(extensions[i], VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME))
        continue;
      return false;
    }
    for (j = 0; j < *used && strcmp(names[j], extensions[i]); j++)
      ;
    if (j == *used)
      names[n++] = extensions[i];
  }
  *used = n;
  return true;
}

void mvk_dma_fence(MvkConnection *c, MvkDmaSync *sync, VkFence *out)
{
#ifdef DMA_BUF_IOCTL_IMPORT_SYNC_FILE
  PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)c->gipa(
    c->instance, "vkGetDeviceProcAddr");
  PFN_vkGetFenceFdKHR get =
    (PFN_vkGetFenceFdKHR)gdpa(c->device, "vkGetFenceFdKHR");
  if (!get)
    return;

  VkPhysicalDeviceExternalFenceInfo query = {
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_FENCE_INFO,
    nullptr, VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT
  };
  VkExternalFenceProperties props = {
    VK_STRUCTURE_TYPE_EXTERNAL_FENCE_PROPERTIES
  };
  c->fn.vkGetPhysicalDeviceExternalFenceProperties(
    c->physical_device, &query, &props);
  if (!(props.externalFenceFeatures & VK_EXTERNAL_FENCE_FEATURE_EXPORTABLE_BIT))
    return;

  VkExportFenceCreateInfo external = {
    VK_STRUCTURE_TYPE_EXPORT_FENCE_CREATE_INFO, nullptr, query.handleType
  };
  VkFenceCreateInfo info = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, &external};
  VkFence fence;
  if (c->fn.vkCreateFence(c->device, &info, nullptr, &fence) == VK_SUCCESS) {
    *sync = (MvkDmaSync){get, -1};
    *out = fence;
  }
#endif
}

void mvk_dma_wait(MvkConnection *c, MvkDmaSync *sync)
{
  if (!sync->export_fd || sync->fd < 0)
    return;

  struct pollfd wait = {sync->fd, POLLIN, 0};
  int r;
  do {
    r = poll(&wait, 1, -1);
  } while (r < 0 && errno == EINTR);
  if (r < 0 || !(wait.revents & POLLIN)) {
    pthread_mutex_lock(&c->queue_lock);
    c->fn.vkDeviceWaitIdle(c->device);
    pthread_mutex_unlock(&c->queue_lock);
    sync->export_fd = nullptr;
  }
  close(sync->fd);
  sync->fd = -1;
}

bool mvk_dma_signal(MvkConnection *c, MvkDmaImages *set, uint32_t index,
                    MvkDmaSync *sync, VkFence fence)
{
#ifdef DMA_BUF_IOCTL_IMPORT_SYNC_FILE
  if (!sync->export_fd)
    return false;

  VkFenceGetFdInfoKHR get = {
    VK_STRUCTURE_TYPE_FENCE_GET_FD_INFO_KHR, nullptr,
    fence, VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT
  };
  int fd;
  if (sync->export_fd(c->device, &get, &fd) != VK_SUCCESS) {
    sync->export_fd = nullptr;
    return false;
  }

  /* Export resets the Vulkan fence. Keep the sync file until the command
   * buffer is reusable. A negative fd means the copy already finished. */
  if (fd >= 0) {
    sync->fd = fd;
    struct dma_buf_import_sync_file writer = {DMA_BUF_SYNC_WRITE, fd};
    if (ioctl(set->slots[index].fd, DMA_BUF_IOCTL_IMPORT_SYNC_FILE, &writer)) {
      mvk_dma_wait(c, sync);
      sync->export_fd = nullptr;
    }
  }
  return true;
#else
  return false;
#endif
}

static void released(void *data, struct wl_buffer *buffer)
{
  DmaImage *slot = data;
  slot->attached = false;
}

static const struct wl_buffer_listener listener = {.release = released};

static void created(void *data, struct zwp_linux_buffer_params_v1 *params,
                    struct wl_buffer *buffer)
{
  DmaImage *slot = data;
  slot->buffer = buffer;
  wl_buffer_add_listener(buffer, &listener, slot);
}

static void failed(void *data, struct zwp_linux_buffer_params_v1 *params)
{
  /* An advertised format can still fail to import on a different GPU. */
}

static const struct zwp_linux_buffer_params_v1_listener imports = {
  .created = created,
  .failed = failed
};

void mvk_dma_destroy(MvkConnection *c, MvkDmaImages *set)
{
  if (set->frame)
    wl_callback_destroy(set->frame);

  for (unsigned i = 0; i < MVK_DMA_IMAGES; i++) {
    DmaImage *slot = &set->slots[i];
    if (slot->params)
      zwp_linux_buffer_params_v1_destroy(slot->params);
    if (slot->buffer)
      wl_buffer_destroy(slot->buffer);
    if (slot->fd >= 0)
      close(slot->fd);
    if (slot->image)
      c->fn.vkDestroyImage(c->device, slot->image, nullptr);
    if (slot->memory)
      c->fn.vkFreeMemory(c->device, slot->memory, nullptr);
  }
  if (set->events)
    wl_event_queue_destroy(set->events);
  free(set);
}

enum { DRM_MOD_LINEAR = 0 };
#define DRM_MOD_INVALID 0x00ffffffffffffffull

typedef struct DmaFormat {
  VkFormat vk;
  uint32_t drm;
  bool blit;
} DmaFormat;

static bool exportable(MvkConnection *c, VkFormat format, VkExtent2D extent,
                       uint64_t modifier)
{
  VkPhysicalDeviceImageDrmFormatModifierInfoEXT tiled = {
    .sType =
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT,
    .drmFormatModifier = modifier,
    .sharingMode = VK_SHARING_MODE_EXCLUSIVE
  };
  VkPhysicalDeviceExternalImageFormatInfo external = {
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, &tiled,
    VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT
  };
  VkPhysicalDeviceImageFormatInfo2 info = {
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, &external,
    format, VK_IMAGE_TYPE_2D,
    VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, VK_IMAGE_USAGE_TRANSFER_DST_BIT
  };
  VkExternalImageFormatProperties caps = {
    VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES
  };
  VkImageFormatProperties2 props = {
    VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &caps
  };
  if (c->fn.vkGetPhysicalDeviceImageFormatProperties2(
        c->physical_device, &info, &props) != VK_SUCCESS)
    return false;

  VkExtent3D limit = props.imageFormatProperties.maxExtent;
  return extent.width <= limit.width && extent.height <= limit.height &&
    (caps.externalMemoryProperties.externalMemoryFeatures &
     VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT);
}

static struct zwp_linux_dmabuf_v1 *choose_modifier(MvkConnection *c,
                                                  VkFormat format,
                                                  uint32_t drm_format,
                                                  bool blit,
                                                  VkExtent2D extent,
                                                  bool linear_only,
                                                  uint64_t *modifier)
{
  VkDrmFormatModifierPropertiesEXT formats[128];
  VkDrmFormatModifierPropertiesListEXT list = {
    VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT, nullptr,
    sizeof(formats) / sizeof(*formats), formats
  };
  VkFormatProperties2 props = {VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &list};
  c->fn.vkGetPhysicalDeviceFormatProperties2(
    c->physical_device, format, &props);

  uint32_t cap = (uint32_t)(sizeof(formats) / sizeof(*formats));
  uint32_t count = list.drmFormatModifierCount < cap
    ? list.drmFormatModifierCount : cap;
  VkFormatFeatureFlags need = VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
  if (blit)
    need |= VK_FORMAT_FEATURE_BLIT_DST_BIT;

  /* A separate compression metadata plane would need its own export. */
  for (uint32_t i = 0; i < count; i++) {
    const VkDrmFormatModifierPropertiesEXT *f = &formats[i];
    if (f->drmFormatModifier == DRM_MOD_INVALID)
      continue;
    if ((f->drmFormatModifier == DRM_MOD_LINEAR) != linear_only)
      continue;
    if (f->drmFormatModifierPlaneCount != 1 ||
        (f->drmFormatModifierTilingFeatures & need) != need)
      continue;

    struct zwp_linux_dmabuf_v1 *dma =
      mime_wl_dmabuf(drm_format, f->drmFormatModifier);
    if (dma && exportable(c, format, extent, f->drmFormatModifier)) {
      *modifier = f->drmFormatModifier;
      return dma;
    }
  }
  return nullptr;
}

static bool allocate_image(MvkConnection *c, MvkDmaImages *set, DmaImage *slot,
                           VkFormat format, VkExtent2D extent,
                           uint64_t modifier, uint32_t local)
{
  VkImageDrmFormatModifierListCreateInfoEXT tiled = {
    VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT,
    nullptr, 1, &modifier
  };
  VkExternalMemoryImageCreateInfo external = {
    VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, &tiled,
    VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT
  };
  VkImageCreateInfo image = {
    .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
    .pNext = &external,
    .imageType = VK_IMAGE_TYPE_2D,
    .format = format,
    .extent = {extent.width, extent.height, 1},
    .mipLevels = 1,
    .arrayLayers = 1,
    .samples = VK_SAMPLE_COUNT_1_BIT,
    .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
    .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT
  };
  VkDevice device = c->device;
  if (c->fn.vkCreateImage(device, &image, nullptr, &slot->image) != VK_SUCCESS)
    return false;

  VkMemoryRequirements req;
  c->fn.vkGetImageMemoryRequirements(device, slot->image, &req);
  uint32_t types = req.memoryTypeBits & local;
  if (!types)
    return false;
  VkMemoryDedicatedAllocateInfo dedicated = {
    VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, slot->image
  };
  VkExportMemoryAllocateInfo share = {
    VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &dedicated,
    external.handleTypes
  };
  VkMemoryAllocateInfo alloc = {
    VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &share, req.size,
    (uint32_t)__builtin_ctz(types)
  };
  if (c->fn.vkAllocateMemory(device, &alloc, nullptr, &slot->memory) !=
      VK_SUCCESS)
    return false;
  if (c->fn.vkBindImageMemory(device, slot->image, slot->memory, 0) !=
      VK_SUCCESS)
    return false;

  VkMemoryGetFdInfoKHR get = {
    VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, nullptr, slot->memory,
    VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT
  };
  int fd;
  if (set->get_memory_fd(device, &get, &fd) != VK_SUCCESS)
    return false;
  slot->fd = fd;
  return true;
}

static bool import_image(MvkConnection *c, struct zwp_linux_dmabuf_v1 *dma,
                         DmaImage *slot, uint32_t drm_format,
                         VkExtent2D extent, uint64_t modifier)
{
  VkImageSubresource plane = {VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT};
  VkSubresourceLayout layout;
  c->fn.vkGetImageSubresourceLayout(c->device, slot->image, &plane, &layout);
  if (layout.offset > UINT32_MAX || layout.rowPitch > UINT32_MAX)
    return false;
  slot->params = zwp_linux_dmabuf_v1_create_params(dma);
  if (!slot->params)
    return false;
  zwp_linux_buffer_params_v1_add_listener(slot->params, &imports, slot);
  zwp_linux_buffer_params_v1_add(slot->params, slot->fd, 0, layout.offset,
                                 layout.rowPitch, modifier >> 32, modifier);
  zwp_linux_buffer_params_v1_create(slot->params, extent.width, extent.height,
                                    drm_format, 0);
  return true;
}

static MvkDmaImages *create_set(MvkConnection *c,
                                struct zwp_linux_dmabuf_v1 *dma,
                                struct wl_surface *surface, VkExtent2D extent,
                                VkFormat format, uint32_t drm_format,
                                uint64_t modifier, VkImage *images)
{
  MvkDmaImages *set = calloc(1, sizeof(*set));
  if (!set)
    return nullptr;
  for (unsigned i = 0; i < MVK_DMA_IMAGES; i++)
    set->slots[i].fd = -1;
  set->display = mime_wl_display();
  set->surface = surface;
  set->events = wl_display_create_queue(set->display);
  PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)c->gipa(
    c->instance, "vkGetDeviceProcAddr");
  set->get_memory_fd =
    (PFN_vkGetMemoryFdKHR)gdpa(c->device, "vkGetMemoryFdKHR");
  if (!set->events || !set->get_memory_fd)
    goto fail;

  VkPhysicalDeviceMemoryProperties memory;
  c->fn.vkGetPhysicalDeviceMemoryProperties(c->physical_device, &memory);
  uint32_t local = 0;
  for (unsigned i = 0; i < memory.memoryTypeCount; i++) {
    VkMemoryPropertyFlags flags = memory.memoryTypes[i].propertyFlags;
    if (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
      local |= 1u << i;
  }
  for (unsigned i = 0; i < MVK_DMA_IMAGES; i++) {
    if (!allocate_image(c, set, &set->slots[i], format, extent, modifier,
                        local))
      goto fail;
  }

  /* Only the presenter dispatches buffer creation and release events. */
  struct zwp_linux_dmabuf_v1 *proxy = wl_proxy_create_wrapper(dma);
  if (!proxy)
    goto fail;
  wl_proxy_set_queue((struct wl_proxy *)proxy, set->events);
  for (unsigned i = 0; i < MVK_DMA_IMAGES; i++) {
    if (!import_image(c, proxy, &set->slots[i], drm_format, extent, modifier))
      break;
  }
  wl_proxy_wrapper_destroy(proxy);
  if (wl_display_roundtrip_queue(set->display, set->events) < 0)
    goto fail;
  for (unsigned i = 0; i < MVK_DMA_IMAGES; i++) {
    if (!set->slots[i].buffer)
      goto fail;
  }
  for (unsigned i = 0; i < MVK_DMA_IMAGES; i++) {
    DmaImage *slot = &set->slots[i];
    zwp_linux_buffer_params_v1_destroy(slot->params);
    slot->params = nullptr;
    images[i] = slot->image;
  }
  return set;

fail:
  mvk_dma_destroy(c, set);
  return nullptr;
}

MvkDmaImages *mvk_dma_create(MvkConnection *c, struct wl_surface *surface,
                             VkExtent2D extent, VkFormat want, bool exact,
                             VkFormat *actual, VkImage *images)
{
  DmaFormat list[3];
  unsigned count = 0;
  switch (want) {
    case VK_FORMAT_B8G8R8A8_UNORM:
      list[count++] = (DmaFormat){VK_FORMAT_B8G8R8A8_UNORM,
                                  MIME_WL_XRGB8888, true};
      list[count++] = (DmaFormat){VK_FORMAT_R8G8B8A8_UNORM,
                                  MIME_WL_XBGR8888, true};
      break;
    case VK_FORMAT_R8G8B8A8_UNORM:
      list[count++] = (DmaFormat){VK_FORMAT_R8G8B8A8_UNORM,
                                  MIME_WL_XBGR8888, true};
      list[count++] = (DmaFormat){VK_FORMAT_B8G8R8A8_UNORM,
                                  MIME_WL_XRGB8888, true};
      break;
    case VK_FORMAT_B8G8R8A8_SRGB:
      list[count++] = (DmaFormat){VK_FORMAT_B8G8R8A8_SRGB,
                                  MIME_WL_XRGB8888, true};
      list[count++] = (DmaFormat){VK_FORMAT_R8G8B8A8_SRGB,
                                  MIME_WL_XBGR8888, true};
      if (exact) {
        list[count++] = (DmaFormat){VK_FORMAT_B8G8R8A8_UNORM,
                                    MIME_WL_XRGB8888, false};
      }
      break;
    case VK_FORMAT_R8G8B8A8_SRGB:
      list[count++] = (DmaFormat){VK_FORMAT_R8G8B8A8_SRGB,
                                  MIME_WL_XBGR8888, true};
      list[count++] = (DmaFormat){VK_FORMAT_B8G8R8A8_SRGB,
                                  MIME_WL_XRGB8888, true};
      if (exact) {
        list[count++] = (DmaFormat){VK_FORMAT_R8G8B8A8_UNORM,
                                    MIME_WL_XBGR8888, false};
      }
      break;
    default:
      return nullptr;
  }

  for (unsigned i = 0; i < count; i++) {
    for (int pass = 0; pass < 2; pass++) {
      uint64_t modifier;
      struct zwp_linux_dmabuf_v1 *dma = choose_modifier(
        c, list[i].vk, list[i].drm, list[i].blit, extent, pass == 1,
        &modifier);
      if (!dma)
        continue;
      MvkDmaImages *set = create_set(c, dma, surface, extent, list[i].vk,
                                     list[i].drm, modifier, images);
      if (set) {
        *actual = list[i].vk;
        return set;
      }
    }
  }
  return nullptr;
}

int mvk_dma_acquire(MvkDmaImages *set)
{
  uint64_t start = mime_now_ns();
  for (;;) {
    if (wl_display_dispatch_queue_pending(set->display, set->events) < 0)
      return -1;

    /* Release ends the compositor's ownership. Its GPU may still have
     * readers, whose implicit fences must also complete before a write. */
    struct pollfd fds[MVK_DMA_IMAGES];
    unsigned slots[MVK_DMA_IMAGES];
    unsigned count = 0;
    for (unsigned j = 0; j < MVK_DMA_IMAGES; j++) {
      unsigned i = (set->next + j) % MVK_DMA_IMAGES;
      if (!set->slots[i].attached) {
        slots[count] = i;
        fds[count++] = (struct pollfd){set->slots[i].fd, POLLOUT, 0};
      }
    }
    if (count) {
      int n = poll(fds, count, 0);
      if (n < 0 && errno != EINTR)
        return -1;
      for (unsigned j = 0; n > 0 && j < count; j++) {
        if (fds[j].revents & POLLOUT) {
          set->next = (slots[j] + 1) % MVK_DMA_IMAGES;
          return slots[j];
        }
      }
    }
    uint64_t elapsed = mime_now_ns() - start;
    if (elapsed >= 100000000)
      return -1;
    int wait_ms = (int)((100000000 - elapsed + 999999) / 1000000);
    if (wait_ms < 1)
      wait_ms = 1;

    /* Poll the Wayland display fd together with any unattached dma-buf fds so a
     * compositor buffer release or an implicit fence completion wakes us immediately. */
    struct wl_display *d = set->display;
    if (wl_display_prepare_read_queue(d, set->events) != 0) {
      if (errno == EAGAIN)
        continue;
      return -1;
    }
    struct pollfd wait_fds[MVK_DMA_IMAGES + 1];
    wait_fds[0] = (struct pollfd){wl_display_get_fd(d), POLLIN, 0};
    for (unsigned j = 0; j < count; j++)
      wait_fds[1 + j] = fds[j];
    if (wl_display_flush(d) < 0) {
      if (errno != EAGAIN) {
        wl_display_cancel_read(d);
        return -1;
      }
      wait_fds[0].events |= POLLOUT;
    }
    int pr = poll(wait_fds, 1 + count, wait_ms);
    if (pr > 0 && (wait_fds[0].revents & POLLIN)) {
      if (wl_display_read_events(d) < 0)
        return -1;
    } else {
      wl_display_cancel_read(d);
      if (pr < 0 && errno != EINTR)
        return -1;
    }
  }
}

static void frame_done(void *data, struct wl_callback *frame, uint32_t time)
{
  MvkDmaImages *set = data;
  wl_callback_destroy(frame);
  set->frame = nullptr;
}

bool mvk_dma_pending(MvkDmaImages *set)
{
  if (!set->frame ||
      wl_display_dispatch_queue_pending(set->display, set->events) < 0)
    return false;

  /* Occluded surfaces can stop receiving frame callbacks. */
  return set->frame && mime_now_ns() - set->requested < 100000000;
}

bool mvk_dma_wait_frame(MvkDmaImages *set, int wake_fd)
{
  if (!set->frame)
    return false;

  struct wl_display *d = set->display;
  while (wl_display_prepare_read_queue(d, set->events) != 0) {
    if (errno != EAGAIN)
      return false;
    if (wl_display_dispatch_queue_pending(d, set->events) < 0)
      return false;
    if (!set->frame)
      return false;
  }

  uint64_t elapsed = mime_now_ns() - set->requested;
  if (elapsed >= 100000000) {
    wl_display_cancel_read(d);
    return false;
  }

  struct pollfd fds[2] = {
    {wl_display_get_fd(d), POLLIN, 0},
    {wake_fd, POLLIN, 0}
  };
  nfds_t nfds = wake_fd >= 0 ? 2 : 1;
  if (wl_display_flush(d) < 0) {
    if (errno != EAGAIN) {
      wl_display_cancel_read(d);
      return false;
    }
    fds[0].events |= POLLOUT;
  }

  int timeout_ms = (int)((100000000 - elapsed + 999999) / 1000000);
  int n = poll(fds, nfds, timeout_ms);
  if (n > 0 && (fds[0].revents & POLLIN)) {
    if (wl_display_read_events(d) < 0)
      return false;
    if (wl_display_dispatch_queue_pending(d, set->events) < 0)
      return false;
  }
  else {
    wl_display_cancel_read(d);
    if (n > 0 && (fds[0].revents & (POLLERR | POLLHUP)))
      return false;
  }
  return set->frame && mime_now_ns() - set->requested < 100000000;
}

static void request_frame(MvkDmaImages *set)
{
  static const struct wl_callback_listener listener = {frame_done};
  struct wl_surface *proxy = wl_proxy_create_wrapper(set->surface);
  if (!proxy)
    return;

  wl_proxy_set_queue((struct wl_proxy *)proxy, set->events);
  set->frame = wl_surface_frame(proxy);
  wl_proxy_wrapper_destroy(proxy);
  if (set->frame) {
    set->requested = mime_now_ns();
    wl_callback_add_listener(set->frame, &listener, set);
  }
}

bool mvk_dma_present(MvkDmaImages *set, uint32_t index, bool mailbox)
{
  if (mailbox && !set->frame)
    request_frame(set);

  DmaImage *slot = &set->slots[index];
  slot->attached = true;
  wl_surface_attach(set->surface, slot->buffer, 0, 0);
  wl_surface_damage(set->surface, 0, 0, INT32_MAX, INT32_MAX);
  wl_surface_commit(set->surface);
  return wl_display_flush(set->display) >= 0 || errno == EAGAIN;
}
