#include <mime/win32/winbase.h>
#include <vulkan/vulkan.h>
int _fltused;
static void out(const char *s){DWORD n=0,w;while(s[n])n++;WriteFile(GetStdHandle((DWORD)-11),s,n,&w,0);}
static void num(unsigned v){char b[16];unsigned i=15;b[i]=0;do{b[--i]='0'+v%10;v/=10;}while(v);out(b+i);}
#define CHECK(x) do{if(!(x)){out("FAIL line ");num(__LINE__);out("\r\n");ExitProcess(1);}}while(0)
void mainCRTStartup(void){
 VkInstanceCreateInfo info={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};VkInstance instance;CHECK(vkCreateInstance(&info,0,&instance)==VK_SUCCESS);
 uint32_t count=8;VkPhysicalDevice physical[8];CHECK(vkEnumeratePhysicalDevices(instance,&count,physical)==VK_SUCCESS);CHECK(count>=2);out("physical devices: ");num(count);out("\r\n");
 unsigned select=0;char *command=GetCommandLineA();for(char *p=command;*p;p++)if(!p[1]&&*p=='1')select=1;
 VkDevice devices[2];
 for(unsigned i=select;i<select+1;i++){
  VkPhysicalDeviceProperties properties;vkGetPhysicalDeviceProperties(physical[i],&properties);out(properties.deviceName);out(" vendor=");num(properties.vendorID);out("\r\n");
  uint32_t families=32;VkQueueFamilyProperties queues[32];vkGetPhysicalDeviceQueueFamilyProperties(physical[i],&families,queues);unsigned family=0;while(family<families&&!(queues[family].queueFlags&VK_QUEUE_GRAPHICS_BIT))family++;CHECK(family<families);
  float priority=1;VkDeviceQueueCreateInfo queue={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueFamilyIndex=family,.queueCount=1,.pQueuePriorities=&priority};VkDeviceCreateInfo create={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.queueCreateInfoCount=1,.pQueueCreateInfos=&queue};CHECK(vkCreateDevice(physical[i],&create,0,&devices[i])==VK_SUCCESS);
 }
 HANDLE ready[2]={CreateEventW(0,TRUE,FALSE,L"Local\\MimeMultiGpuRound21A"),CreateEventW(0,TRUE,FALSE,L"Local\\MimeMultiGpuRound21B")};CHECK(ready[0]&&ready[1]);CHECK(SetEvent(ready[select]));CHECK(WaitForSingleObject(ready[1-select],20000)==WAIT_OBJECT_0);
 for(unsigned round=0;round<64;round++)for(unsigned i=select;i<select+1;i++){
  VkBufferCreateInfo create={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=4096+round*16,.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT,.sharingMode=VK_SHARING_MODE_EXCLUSIVE};VkBuffer buffer;CHECK(vkCreateBuffer(devices[i],&create,0,&buffer)==VK_SUCCESS);VkMemoryRequirements requirements;vkGetBufferMemoryRequirements(devices[i],buffer,&requirements);CHECK(requirements.size>=create.size);vkDestroyBuffer(devices[i],buffer,0);
 }
 vkDestroyDevice(devices[select],0);vkDestroyInstance(instance,0);CloseHandle(ready[0]);CloseHandle(ready[1]);out("VULKAN MULTIADAPTER REGRESSION PASS: 64 buffers\r\n");ExitProcess(0);
}
