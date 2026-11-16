/* Host-only fake-ICD regression of the production dispatch wrapper. */
#include <stdint.h>
#include <stdio.h>
#include <pthread.h>
#ifndef MIME_OLD_BUFFER_DISPATCH
#include "../../host/vulkan/import-buffer.h"
#else
#include "old-buffer-dispatch.inc"
#endif
#define DEVICE_A ((VkDevice)(uintptr_t)0x1000)
#define DEVICE_B ((VkDevice)(uintptr_t)0x2000)
static unsigned calls_a,calls_b;
static int bad;
static VKAPI_ATTR VkResult VKAPI_CALL driver_a(VkDevice d,const VkBufferCreateInfo *i,const VkAllocationCallbacks *a,VkBuffer *b) {
 (void)a;if(d!=DEVICE_A)bad=1;if(!i->pNext)bad=1;calls_a++;*b=(VkBuffer)(uintptr_t)0x123;return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL driver_b(VkDevice d,const VkBufferCreateInfo *i,const VkAllocationCallbacks *a,VkBuffer *b) {
 (void)a;if(d!=DEVICE_B)bad=1;if(!i->pNext)bad=1;calls_b++;*b=(VkBuffer)(uintptr_t)0x456;return VK_SUCCESS;
}
#define CHECK(x) do{if(!(x)){fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);return 1;}}while(0)
int main(void) {
 VkBufferCreateInfo info={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=4096};VkBuffer buffer=0;
 CHECK(mime_import_buffer_register(DEVICE_A,driver_a));CHECK(mime_import_buffer_register(DEVICE_B,driver_b));
 CHECK(mime_import_buffer_create(DEVICE_A,&info,NULL,&buffer)==VK_SUCCESS);CHECK(buffer==(VkBuffer)(uintptr_t)0x123);CHECK(!bad);
 CHECK(mime_import_buffer_create(DEVICE_B,&info,NULL,&buffer)==VK_SUCCESS);CHECK(buffer==(VkBuffer)(uintptr_t)0x456);CHECK(!bad);
 VkExternalMemoryBufferCreateInfo external={.sType=VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,.handleTypes=VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};info.pNext=&external;
 CHECK(mime_import_buffer_create(DEVICE_A,&info,NULL,&buffer)==VK_SUCCESS);CHECK(info.pNext==&external);CHECK(!bad);
 mime_import_buffer_forget(DEVICE_A);buffer=(VkBuffer)(uintptr_t)0x999;
 CHECK(mime_import_buffer_create(DEVICE_A,&info,NULL,&buffer)==VK_ERROR_INITIALIZATION_FAILED);CHECK(buffer==(VkBuffer)(uintptr_t)0x999);
 CHECK(mime_import_buffer_create(DEVICE_B,&info,NULL,&buffer)==VK_SUCCESS);CHECK(!bad);
 mime_import_buffer_forget(DEVICE_B);CHECK(mime_import_buffer_register(DEVICE_A,driver_a));
 CHECK(mime_import_buffer_create(DEVICE_A,&info,NULL,&buffer)==VK_SUCCESS);mime_import_buffer_forget(DEVICE_A);
 CHECK(calls_a==3);CHECK(calls_b==2);puts("VULKAN BUFFER DISPATCH REGRESSION PASS");return 0;
}
