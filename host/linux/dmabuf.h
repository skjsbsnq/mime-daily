#ifndef MIME_LINUX_DMABUF_H
#define MIME_LINUX_DMABUF_H

#include "../vulkan/mvk_host.h"

struct wl_surface;
typedef struct MvkDmaImages MvkDmaImages;

enum { MVK_DMA_IMAGES = 4, MVK_DMA_EXTENSIONS = 6 };

typedef struct MvkDmaSync {
  PFN_vkGetFenceFdKHR export_fd;
  int fd;
} MvkDmaSync;

bool mvk_dma_enable(const VkExtensionProperties *properties, uint32_t count,
                    const char **names, uint32_t *used, uint32_t api);
MvkDmaImages *mvk_dma_create(MvkConnection *c, struct wl_surface *surface,
                             VkExtent2D extent, VkFormat want, bool exact,
                             VkFormat *actual, VkImage *images);
void mvk_dma_destroy(MvkConnection *c, MvkDmaImages *set);
void mvk_dma_fence(MvkConnection *c, MvkDmaSync *sync, VkFence *out);
bool mvk_dma_signal(MvkConnection *c, MvkDmaImages *set, uint32_t index,
                    MvkDmaSync *sync, VkFence fence);
void mvk_dma_wait(MvkConnection *c, MvkDmaSync *sync);
int mvk_dma_acquire(MvkDmaImages *set);
bool mvk_dma_pending(MvkDmaImages *set);
bool mvk_dma_wait_frame(MvkDmaImages *set, int wake_fd);
bool mvk_dma_present(MvkDmaImages *set, uint32_t index, bool mailbox);

#endif
