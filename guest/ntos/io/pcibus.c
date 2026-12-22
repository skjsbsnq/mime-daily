#include "../ntos.h"
#include "../ex/firmware.h"

PVOID NTAPI MmMapIoSpace(ULONG64 address, SIZE_T size, MEMORY_CACHING_TYPE cache);
void NTAPI MmUnmapIoSpace(PVOID base, SIZE_T size);

#define PCI_ROOT L"ACPI\\PNP0A08\\0"

static IOP_PCI_DEVICE *g_devices;
static ULONG g_count;

/* the hash plug and play gives a parent's instance path, from ntoskrnl's PipMakeGloballyUniqueId. */
static ULONG parent_hash(PCWSTR instance)
{
    ULONG h = 0;
    for (; *instance; instance++)
        h = (ULONG)towupper(*instance) + 37 * h;
    LONG v = (LONG)(h * (ULONG)-314159269);
    if (v < 0)
        v = (LONG)(h * 314159269u);
    return (ULONG)(v % 1000000007);
}

void IopParentIdPrefix(PCWSTR parent, ULONG level, PWCHAR out, ULONG chars)
{
    memset(out, 0, chars * sizeof(WCHAR));
    _snwprintf(out, chars - 1, L"%x&%x&0", level, parent_hash(parent));
}

#if defined(__x86_64__)

#define SYSTEM_CLASS L"{4d36e97d-e325-11ce-bfc1-08002be10318}"
#define HDC_CLASS L"{4d36e96a-e325-11ce-bfc1-08002be10318}"
#define SCSI_CLASS L"{4d36e97b-e325-11ce-bfc1-08002be10318}"
#define DISPLAY_CLASS L"{4d36e968-e325-11ce-bfc1-08002be10318}"
#define USB_CLASS L"{36fc9e60-c465-11cf-8056-444553540000}"
#define STANDARD_SYSTEM L"(Standard system devices)"
#define ANY 0xFF

/*
 * what the inbox infs install by class code, the best of the compatible ids windows matches: machine.inf, pci.inf,
 * display.inf, mshdc.inf, stornvme.inf, storufs.inf, usbxhci.inf, usbport.inf, 1394.inf, hdaudbus.inf, sdbus.inf,
 * pcmcia.inf and i3chost.inf of 26300. a device type before the plain class, as CC_0604&DT_4 ranks above CC_0604.
 */
static const struct {
    UCHAR Class, Subclass, Interface, Port;
    PCWSTR Desc, ClassName, ClassGuid, Mfg, Service;
} g_inbox[] = {
    {0x06, 0x00, ANY, ANY, L"PCI standard host CPU bridge", L"System", SYSTEM_CLASS, STANDARD_SYSTEM, nullptr},
    {0x06, 0x01, ANY, ANY, L"PCI standard ISA bridge", L"System", SYSTEM_CLASS, STANDARD_SYSTEM, L"msisadrv"},
    {0x06, 0x02, ANY, ANY, L"PCI standard EISA bridge", L"System", SYSTEM_CLASS, STANDARD_SYSTEM, L"msisadrv"},
    {0x06, 0x04, ANY, 4, L"PCI Express Root Port", L"System", SYSTEM_CLASS, STANDARD_SYSTEM, L"pci"},
    {0x06, 0x04, ANY, 5, L"PCI Express Upstream Switch Port", L"System", SYSTEM_CLASS, STANDARD_SYSTEM, L"pci"},
    {0x06, 0x04, ANY, 6, L"PCI Express Downstream Switch Port", L"System", SYSTEM_CLASS, STANDARD_SYSTEM, L"pci"},
    {0x06, 0x04, ANY, 7, L"PCI Express to PCI/PCI-X Bridge", L"System", SYSTEM_CLASS, STANDARD_SYSTEM, L"pci"},
    {0x06, 0x04, ANY, 8, L"PCI/PCI-X to PCI Express Bridge", L"System", SYSTEM_CLASS, STANDARD_SYSTEM, L"pci"},
    {0x06, 0x04, ANY, ANY, L"PCI-to-PCI Bridge", L"System", SYSTEM_CLASS, STANDARD_SYSTEM, L"pci"},
    {0x08, 0x07, ANY, 10, L"PCI Express Root Complex Event Collector", L"System", SYSTEM_CLASS, STANDARD_SYSTEM, L"pci"},
    {0x03, 0x00, ANY, ANY, L"Microsoft Basic Display Adapter", L"Display", DISPLAY_CLASS, L"(Standard display types)",
     L"BasicDisplay"},
    {0x03, 0x01, ANY, ANY, L"Microsoft Basic Display Adapter", L"Display", DISPLAY_CLASS, L"(Standard display types)",
     L"BasicDisplay"},
    {0x03, 0x02, ANY, ANY, L"Microsoft Basic Display Adapter", L"Display", DISPLAY_CLASS, L"(Standard display types)",
     L"BasicDisplay"},
    {0x05, 0x00, ANY, ANY, L"PCI standard RAM Controller", L"System", SYSTEM_CLASS, STANDARD_SYSTEM, nullptr},
    {0x01, 0x01, ANY, ANY, L"Standard Dual Channel PCI IDE Controller", L"hdc", HDC_CLASS,
     L"(Standard IDE ATA/ATAPI controllers)", L"pciide"},
    {0x01, 0x06, 0x01, ANY, L"Standard SATA AHCI Controller", L"hdc", HDC_CLASS, L"Standard SATA AHCI Controller",
     L"storahci"},
    {0x01, 0x08, 0x02, ANY, L"Standard NVM Express Controller", L"SCSIAdapter", SCSI_CLASS,
     L"Standard NVM Express Controller", L"stornvme"},
    {0x01, 0x09, 0x01, ANY, L"Universal Flash Storage (UFS) Host Controller", L"SCSIAdapter", SCSI_CLASS, L"Generic",
     L"storufs"},
    {0x0C, 0x03, 0x30, ANY, L"USB xHCI Compliant Host Controller", L"USB", USB_CLASS, L"Generic USB xHCI Host Controller",
     L"USBXHCI"},
    {0x0C, 0x03, 0x20, ANY, L"Standard Enhanced PCI to USB Host Controller", L"USB", USB_CLASS,
     L"(Standard USB Host Controller)", L"usbehci"},
    {0x0C, 0x03, 0x10, ANY, L"Standard OpenHCD USB Host Controller", L"USB", USB_CLASS, L"(Standard USB Host Controller)",
     L"usbohci"},
    {0x0C, 0x03, 0x00, ANY, L"Standard Universal PCI to USB Host Controller", L"USB", USB_CLASS,
     L"(Standard USB Host Controller)", L"usbuhci"},
    {0x0C, 0x00, 0x10, ANY, L"1394 OHCI Compliant Host Controller", L"1394", L"{6bdd1fc1-810f-11d0-bec7-08002be2092f}",
     L"1394 OHCI Compliant Host Controller", L"1394ohci"},
    {0x0C, 0x0A, 0x00, ANY, L"I3C Host Controller", L"I3C", L"{13cfe1b1-6b17-424c-ac3f-16ace8733898}",
     L"Standard I3C Host Controller", L"I3CHost"},
    {0x04, 0x03, ANY, ANY, L"High Definition Audio Controller", L"System", SYSTEM_CLASS, L"Microsoft", L"HDAudBus"},
    {0x08, 0x05, 0x00, ANY, L"SDA Standard Compliant SD Host Controller", L"SDHost",
     L"{a0a588a4-c46f-4b37-b7ea-c82fe89870c6}", L"SDA Standard Compliant SD Host Controller Vendor", L"sdbus"},
    {0x08, 0x05, 0x01, ANY, L"SDA Standard Compliant SD Host Controller", L"SDHost",
     L"{a0a588a4-c46f-4b37-b7ea-c82fe89870c6}", L"SDA Standard Compliant SD Host Controller Vendor", L"sdbus"},
    {0x06, 0x07, ANY, ANY, L"Generic CardBus Controller", L"PCMCIA", L"{4d36e977-e325-11ce-bfc1-08002be10318}",
     L"Microsoft", L"pcmcia"},
};

/* the text pci.sys gives a function no inf installs, its message class << 8 | subclass, 0x10002 for the rest. */
static const struct {
    USHORT Id;
    PCWSTR Text;
} g_texts[] = {
    {0x0000, L"PCI Device"}, {0x0001, L"VGA Device"}, {0x0100, L"SCSI Controller"}, {0x0101, L"IDE Controller"},
    {0x0102, L"Floppy Controller"}, {0x0103, L"IPI Controller"}, {0x0104, L"RAID Controller"},
    {0x0105, L"ATA Controller"}, {0x0106, L"Serial ATA Controller"}, {0x0107, L"SAS Controller"},
    {0x0180, L"Mass Storage Controller"}, {0x0200, L"Ethernet Controller"}, {0x0201, L"Token Ring Network Controller"},
    {0x0202, L"FDDI Network Controller"}, {0x0203, L"ATM Network Controller"}, {0x0204, L"ISDN Controller"},
    {0x0205, L"WorldFip Controller"}, {0x0280, L"Network Controller"}, {0x0300, L"Video Controller (VGA Compatible)"},
    {0x0301, L"Video Controller (VGA Compatible)"}, {0x0302, L"3D Video Controller"}, {0x0380, L"Video Controller"},
    {0x0400, L"Multimedia Video Controller"}, {0x0401, L"Multimedia Audio Controller"},
    {0x0402, L"Computer Telephony Device"}, {0x0480, L"Multimedia Controller"}, {0x0500, L"PCI Memory"},
    {0x0501, L"PCI FLASH Memory"}, {0x0580, L"PCI Memory Controller"}, {0x0600, L"PCI HOST Bridge"},
    {0x0601, L"PCI to ISA Bridge"}, {0x0602, L"PCI to EISA Bridge"}, {0x0603, L"PCI to Micro Channel Bridge"},
    {0x0604, L"PCI to PCI Bridge"}, {0x0605, L"PCI to PCMCIA Bridge"}, {0x0606, L"PCI to NUBUS Bridge"},
    {0x0607, L"PCI to CARDBUS Bridge"}, {0x0608, L"PCI to RACEway Bridge"},
    {0x0609, L"Semi-transparent PCI to PCI Bridge"}, {0x060A, L"Infiniband to PCI Host Bridge"},
    {0x0680, L"Other PCI Bridge Device"}, {0x0700, L"PCI Serial Port"}, {0x0701, L"PCI Parallel Port"},
    {0x0702, L"PCI Multiport Serial Controller"}, {0x0703, L"PCI Modem"}, {0x0704, L"PCI GPIB Controller"},
    {0x0705, L"PCI Smart Card"}, {0x0780, L"PCI Simple Communications Controller"},
    {0x0800, L"System Interrupt Controller"}, {0x0801, L"System DMA Controller"}, {0x0802, L"System Timer"},
    {0x0803, L"Real Time Clock"}, {0x0804, L"Generic PCI Hot-Plug Controller"}, {0x0805, L"SD Host Controller"},
    {0x0880, L"Base System Device"}, {0x0900, L"PCI Keyboard Controller"}, {0x0901, L"PCI Digitizer"},
    {0x0902, L"PCI Mouse Controller"}, {0x0903, L"PCI Scanner Controller"}, {0x0904, L"PCI Gameport Controller"},
    {0x0980, L"PCI Input Device"}, {0x0A00, L"Docking Station"}, {0x0A80, L"Docking Station (Unknown type)"},
    {0x0B00, L"386 Processor"}, {0x0B01, L"486 Processor"}, {0x0B02, L"Pentium Processor"},
    {0x0B10, L"ALPHA Processor"}, {0x0B20, L"PowerPC Processor"}, {0x0B40, L"Coprocessor"},
    {0x0C00, L"IEEE 1394 Controller"}, {0x0C01, L"ACCESS Bus Controller"}, {0x0C02, L"SSA Controller"},
    {0x0C03, L"Universal Serial Bus (USB) Controller"}, {0x0C04, L"Fibre Channel Controller"},
    {0x0C05, L"SM Bus Controller"}, {0x0C06, L"Infiniband Controller"}, {0x0C07, L"IPMI Interface"},
    {0x0C08, L"SERCOS Interface"}, {0x0C09, L"CANbus Controller"}, {0x0D00, L"iRDA Compatible Controller"},
    {0x0D01, L"Consumer IR Controller"}, {0x0D10, L"RF Controller"}, {0x0D11, L"Bluetooth Controller"},
    {0x0D12, L"Broadband Controller"}, {0x0D20, L"Ethernet 802.11a Controller"},
    {0x0D21, L"Ethernet 802.11b Controller"}, {0x0D80, L"PCI Wireless Controller"},
    {0x0E00, L"Intelligent I/O (I2O) Controller"}, {0x0F01, L"Satellite Communications Television Controller"},
    {0x0F02, L"Satellite Communications Audio Controller"}, {0x0F03, L"Satellite Communications Voice Controller"},
    {0x0F04, L"Satellite Communications Data Controller"},
    {0x1000, L"Network and Computing Encryption/Decryption Controller"},
    {0x1010, L"Entertainment Encryption/Decryption Controller"}, {0x1080, L"PCI Encryption/Decryption Controller"},
    {0x1100, L"DPIO Module"}, {0x1101, L"Performance Counters"},
    {0x1110, L"PCI Communications Synchronization plus Time and Frequency Test/Measurement Controller"},
    {0x1120, L"Management Card"}, {0x1180, L"PCI Data Acquisition and Signal Processing Controller"},
};

typedef struct PCI_ECAM_RANGE {
  ULONG64 Base;
  USHORT Segment;
  UCHAR StartBus;
  UCHAR EndBus;
} PCI_ECAM_RANGE;

static KSPIN_LOCK g_lock;
static KSPIN_LOCK g_cmos_lock;
static KSPIN_LOCK g_probe_lock;
static KSPIN_LOCK g_scan_lock;
static PCI_ECAM_RANGE g_ecams[32];
static ULONG g_ecam_count;
static BOOLEAN g_ecam_searched;
static LONG g_pci_bus_scan_done;
static LONG g_scanned;
static ULONG g_pci_bus_present[8] = {1u};
static ULONG g_room;

static void find_ecam(void);

/* the pair is one access, so no other processor or interrupt may move 0xcf8 between them. */
static ULONG config_read(ULONG bus, ULONG devfn, ULONG offset)
{
  ULONG address = 0x80000000u | ((offset & 0xF00u) << 16) | (bus << 16) |
                  (devfn << 8) | (offset & 0xFCu);
  ULONG value;
  KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
  ULONG64 state = KiDisableInterrupts();
  __asm__ volatile("outl %0, %w1" : : "a"(address), "Nd"((USHORT)0xCF8));
  __asm__ volatile("inl %w1, %0" : "=a"(value) : "Nd"((USHORT)0xCFC));
  KiRestoreInterrupts(state);
  KeReleaseSpinLock(&g_lock, irql);
  return value;
}

static void config_write(ULONG bus, ULONG devfn, ULONG offset,
                         const UCHAR *src, ULONG len)
{
  ULONG address = 0x80000000u | ((offset & 0xF00u) << 16) | (bus << 16) |
                  (devfn << 8) | (offset & 0xFCu);
  USHORT port = (USHORT)(0xCFCu + (offset & 3u));
  KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
  ULONG64 state = KiDisableInterrupts();
  __asm__ volatile("outl %0, %w1" : : "a"(address), "Nd"((USHORT)0xCF8));
  if (len == 4 && (offset & 3u) == 0) {
    ULONG v;
    memcpy(&v, src, sizeof(v));
    __asm__ volatile("outl %0, %w1" : : "a"(v), "Nd"(port));
  }
  else if (len == 2 && (offset & 1u) == 0) {
    USHORT v;
    memcpy(&v, src, sizeof(v));
    __asm__ volatile("outw %0, %w1" : : "a"(v), "Nd"(port));
  }
  else {
    UCHAR v = *src;
    __asm__ volatile("outb %0, %w1" : : "a"(v), "Nd"(port));
  }
  KiRestoreInterrupts(state);
  KeReleaseSpinLock(&g_lock, irql);
}

#define CMOS_CONFIGURATION 0
#define PCI_CONFIGURATION 4

static void mark_pci_bus_present(UCHAR bus)
{
  __atomic_fetch_or(&g_pci_bus_present[bus >> 5], 1u << (bus & 31u),
                    __ATOMIC_RELEASE);
}

static BOOLEAN host_bus_list(ULONG *count)
{
  if (!HalBootInfo || !HalBootInfo->pci_bus_count ||
      HalBootInfo->pci_bus_count == 0xFFFFFFFFu ||
      HalBootInfo->pci_bus_count > RTL_NUMBER_OF(HalBootInfo->pci_buses))
    return FALSE;
  *count = HalBootInfo->pci_bus_count;
  return TRUE;
}

static void ensure_pci_buses_probed(void)
{
  if (__atomic_load_n(&g_pci_bus_scan_done, __ATOMIC_ACQUIRE))
    return;
  KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_probe_lock);
  if (!__atomic_load_n(&g_pci_bus_scan_done, __ATOMIC_RELAXED)) {
    mark_pci_bus_present(0);
    ULONG listed;
    if (host_bus_list(&listed)) {
      for (ULONG i = 0; i < listed; i++)
        if (HalBootInfo->pci_buses[i].segment == 0)
          mark_pci_bus_present(HalBootInfo->pci_buses[i].bus);
    } else {
      for (ULONG bus = 0; bus < 256; bus++) {
        for (ULONG slot = 0; slot < 32; slot++) {
          ULONG id = config_read(bus, slot << 3, 0);
          if ((id & 0xFFFFu) == 0xFFFFu)
            continue;
          mark_pci_bus_present((UCHAR)bus);
          ULONG hdr0 = config_read(bus, slot << 3, 0x0C);
          ULONG funcs = ((hdr0 >> 16) & 0x80u) ? 8u : 1u;
          for (ULONG fn = 0; fn < funcs; fn++) {
            ULONG devfn = (slot << 3) | fn;
            ULONG hdr = hdr0;
            if (fn != 0) {
              if ((config_read(bus, devfn, 0) & 0xFFFFu) == 0xFFFFu)
                continue;
              hdr = config_read(bus, devfn, 0x0C);
            }
            if (((hdr >> 16) & 0x7Fu) == 1u) {
              UCHAR sec = (UCHAR)(config_read(bus, devfn, 0x18) >> 8);
              if (sec != 0)
                mark_pci_bus_present(sec);
            }
          }
        }
      }
    }
    __atomic_store_n(&g_pci_bus_scan_done, 1, __ATOMIC_RELEASE);
  }
  KeReleaseSpinLock(&g_probe_lock, irql);
}

static BOOLEAN pci_bus_present(UCHAR bus)
{
  ensure_pci_buses_probed();
  ULONG word = __atomic_load_n(&g_pci_bus_present[bus >> 5],
                               __ATOMIC_ACQUIRE);
  return (word & (1u << (bus & 31u))) != 0;
}

static ULONG cf8_limit(void)
{
  static LONG cached;
  LONG v = __atomic_load_n(&cached, __ATOMIC_RELAXED);
  if (!v) {
    v = (config_read(0, 0, 0) & 0xFFFFu) == 0x1022u ? 0x1000 : 0x100;
    __atomic_store_n(&cached, v, __ATOMIC_RELAXED);
  }
  return (ULONG)v;
}

static ULONG cmos_access(ULONG bus, ULONG slot, ULONG offset, PVOID buffer,
                         ULONG length, BOOLEAN write)
{
  if (!buffer || !length || bus > 1u)
    return 0;
  ULONG limit = bus == 0 ? 0x80u : 0x100u;
  ULONG64 start64 = (ULONG64)slot + offset;
  if (start64 >= limit)
    return 0;
  ULONG start = (ULONG)start64;
  ULONG avail = limit - start;
  ULONG count = length < avail ? length : avail;
  USHORT index_port = bus == 0 ? 0x70u : 0x72u;
  USHORT data_port = (USHORT)(index_port + 1u);
  PUCHAR bytes = buffer;
  KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_cmos_lock);
  ULONG64 state = KiDisableInterrupts();
  UCHAR nmi_mask = 0;
  if (bus == 0) {
    UCHAR prev = 0;
    __asm__ volatile("inb %w1, %0" : "=a"(prev) : "Nd"(index_port));
    if (prev != 0xFFu)
      nmi_mask = prev & 0x80u;
  }
  for (ULONG i = 0; i < count; i++) {
    UCHAR reg = (UCHAR)(start + i);
    if (bus == 0)
      reg = (UCHAR)((reg & 0x7Fu) | nmi_mask);
    __asm__ volatile("outb %0, %w1" : : "a"(reg), "Nd"(index_port));
    if (write) {
      UCHAR val = bytes[i];
      __asm__ volatile("outb %0, %w1" : : "a"(val), "Nd"(data_port));
    }
    else {
      UCHAR val;
      __asm__ volatile("inb %w1, %0" : "=a"(val) : "Nd"(data_port));
      bytes[i] = val;
    }
  }
  KiRestoreInterrupts(state);
  KeReleaseSpinLock(&g_cmos_lock, irql);
  return count;
}

static ULONG64 ecam_address_for(USHORT segment, UCHAR bus, ULONG devfn)
{
  find_ecam();
  for (ULONG i = 0; i < g_ecam_count; i++) {
    if (g_ecams[i].Segment == segment && bus >= g_ecams[i].StartBus &&
        bus <= g_ecams[i].EndBus) {
      return g_ecams[i].Base + ((ULONG64)bus << 20) + ((ULONG64)devfn << 12);
    }
  }
  return 0;
}

ULONG NTAPI HalGetBusDataByOffset(ULONG type, ULONG bus, ULONG slot,
                                  PVOID buffer, ULONG offset, ULONG length)
{
  if (type == CMOS_CONFIGURATION)
    return cmos_access(bus, slot, offset, buffer, length, FALSE);
  if (type != PCI_CONFIGURATION || !buffer || !length || offset >= 0x1000 ||
      bus > 0xFFFFFFu)
    return 0;
  if (length > 0x1000u - offset)
    length = 0x1000u - offset;
  USHORT segment = (USHORT)(bus >> 8);
  UCHAR pci_bus = (UCHAR)(bus & 0xFF);
  ULONG devfn = ((slot & 0x1F) << 3) | ((slot >> 5) & 7);
  ULONG64 ecam_pa = ecam_address_for(segment, pci_bus, devfn);
  BOOLEAN bus_present = segment == 0 ? pci_bus_present(pci_bus) : FALSE;
  if (ecam_pa && (segment != 0 || offset + length > 0x100 || !bus_present)) {
    volatile UCHAR *space = MmMapIoSpace(ecam_pa, PAGE_SIZE, MmNonCached);
    if (!space)
      return 0;
    USHORT vendor = *(const volatile USHORT *)space;
    if (vendor == 0xFFFF) {
      MmUnmapIoSpace((PVOID)space, PAGE_SIZE);
      if (offset == 0 && length >= 2) {
        *(PUSHORT)buffer = 0xFFFF;
        return 2;
      }
      return 0;
    }
    PUCHAR dst = buffer;
    ULONG i = 0;
    while (i < length) {
      ULONG at = offset + i;
      ULONG left = length - i;
      if ((at & 3u) == 0 && left >= 4) {
        ULONG v = *(const volatile ULONG *)(space + at);
        memcpy(dst + i, &v, sizeof(v));
        i += 4;
      }
      else if ((at & 1u) == 0 && left >= 2) {
        USHORT v = *(const volatile USHORT *)(space + at);
        memcpy(dst + i, &v, sizeof(v));
        i += 2;
      }
      else {
        dst[i] = space[at];
        i++;
      }
    }
    MmUnmapIoSpace((PVOID)space, PAGE_SIZE);
    return length;
  }
  if (segment != 0 || !bus_present)
    return 0;
  ULONG limit = offset + length > 0x100u ? cf8_limit() : 0x100u;
  if (offset >= limit)
    return 0;
  ULONG id = config_read(pci_bus, devfn, 0);
  if ((id & 0xFFFFu) == 0xFFFFu) {
    if (offset == 0 && length >= 2) {
      *(PUSHORT)buffer = 0xFFFF;
      return 2;
    }
    return 0;
  }
  if (length > limit - offset)
    length = limit - offset;
  PUCHAR dst = buffer;
  ULONG i = 0;
  while (i < length) {
    ULONG at = offset + i;
    ULONG aligned = at & ~3u;
    ULONG word = aligned == 0 ? id : config_read(pci_bus, devfn, aligned);
    ULONG shift = (at & 3u) * 8u;
    ULONG take = 4u - (at & 3u);
    if (take > length - i)
      take = length - i;
    for (ULONG b = 0; b < take; b++)
      dst[i + b] = (UCHAR)(word >> (shift + b * 8u));
    i += take;
  }
  return length;
}

ULONG NTAPI HalGetBusData(ULONG type, ULONG bus, ULONG slot, PVOID buffer,
                          ULONG length)
{
  return HalGetBusDataByOffset(type, bus, slot, buffer, 0, length);
}

ULONG NTAPI HalSetBusDataByOffset(ULONG type, ULONG bus, ULONG slot,
                                  PVOID buffer, ULONG offset, ULONG length)
{
  if (type == CMOS_CONFIGURATION)
    return cmos_access(bus, slot, offset, buffer, length, TRUE);
  if (type != PCI_CONFIGURATION || !buffer || !length || offset >= 0x1000 ||
      bus > 0xFFFFFFu)
    return 0;
  if (length > 0x1000u - offset)
    length = 0x1000u - offset;
  USHORT segment = (USHORT)(bus >> 8);
  UCHAR pci_bus = (UCHAR)(bus & 0xFF);
  ULONG devfn = ((slot & 0x1F) << 3) | ((slot >> 5) & 7);
  ULONG64 ecam_pa = ecam_address_for(segment, pci_bus, devfn);
  BOOLEAN bus_present = segment == 0 ? pci_bus_present(pci_bus) : FALSE;
  if (ecam_pa && (segment != 0 || offset + length > 0x100 || !bus_present)) {
    volatile UCHAR *space = MmMapIoSpace(ecam_pa, PAGE_SIZE, MmNonCached);
    if (!space)
      return 0;
    USHORT vendor = *(const volatile USHORT *)space;
    if (vendor == 0xFFFF) {
      MmUnmapIoSpace((PVOID)space, PAGE_SIZE);
      return 0;
    }
    const UCHAR *src = (const UCHAR *)buffer;
    ULONG i = 0;
    while (i < length) {
      ULONG at = offset + i;
      ULONG left = length - i;
      if ((at & 3u) == 0 && left >= 4) {
        ULONG v;
        memcpy(&v, src + i, sizeof(v));
        *(volatile ULONG *)(space + at) = v;
        i += 4;
      }
      else if ((at & 1u) == 0 && left >= 2) {
        USHORT v;
        memcpy(&v, src + i, sizeof(v));
        *(volatile USHORT *)(space + at) = v;
        i += 2;
      }
      else {
        space[at] = src[i];
        i++;
      }
    }
    MmUnmapIoSpace((PVOID)space, PAGE_SIZE);
    return length;
  }
  if (segment != 0 || !bus_present)
    return 0;
  ULONG limit = offset + length > 0x100u ? cf8_limit() : 0x100u;
  if (offset >= limit)
    return 0;
  if ((config_read(pci_bus, devfn, 0) & 0xFFFFu) == 0xFFFFu)
    return 0;
  if (length > limit - offset)
    length = limit - offset;
  const UCHAR *src = (const UCHAR *)buffer;
  ULONG i = 0;
  while (i < length) {
    ULONG at = offset + i;
    ULONG left = length - i;
    ULONG chunk = ((at & 3u) == 0 && left >= 4) ? 4
                : ((at & 1u) == 0 && left >= 2) ? 2
                                                : 1;
    config_write(pci_bus, devfn, at, src + i, chunk);
    i += chunk;
  }
  return length;
}

ULONG NTAPI HalSetBusData(ULONG type, ULONG bus, ULONG slot, PVOID buffer,
                          ULONG length)
{
  return HalSetBusDataByOffset(type, bus, slot, buffer, 0, length);
}

static void find_ecam(void)
{
  if (__atomic_load_n(&g_ecam_searched, __ATOMIC_ACQUIRE))
    return;
  KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
  if (!g_ecam_searched) {
    /* Without a host firmware snapshot the reference MCFG has no host ECAM window behind it:
       the unprivileged fallback serves PCI configuration through CF8 only. */
    if (KiFirmwareFromHost()) {
      for (ULONG i = 0; i < KiFirmwareAcpiCount(); i++) {
        ULONG signature, size;
        const UCHAR *table = KiFirmwareAcpi(i, &signature, &size);
        if (!table || signature != 0x4746434Du)
          continue;
        for (ULONG at = 44; at + 16 <= size; at += 16) {
          ULONG64 base;
          USHORT segment;
          memcpy(&base, table + at, sizeof(base));
          memcpy(&segment, table + at + 8, sizeof(segment));
          UCHAR start_bus = table[at + 10];
          UCHAR end_bus = table[at + 11];
          if (end_bus < start_bus)
            continue;
          ULONG64 start = base + ((ULONG64)start_bus << 20);
          ULONG64 end = base + (((ULONG64)end_bus + 1) << 20);
          BOOLEAN ram = start < HalBootInfo->ram_base + HalBootInfo->ram_size &&
                        end > HalBootInfo->ram_base;
          BOOLEAN windows = start < MIME_WINDOW_BASE + MIME_WINDOW_SIZE &&
                            end > MIME_WINDOW_BASE;
          if (ram || windows)
            continue;
          if (g_ecam_count < RTL_NUMBER_OF(g_ecams)) {
            g_ecams[g_ecam_count++] =
              (PCI_ECAM_RANGE){base, segment, start_bus, end_bus};
          }
        }
      }
    }
    __atomic_store_n(&g_ecam_searched, TRUE, __ATOMIC_RELEASE);
  }
  KeReleaseSpinLock(&g_lock, irql);
}

/* reads a dword from pci config space via ecam or legacy cf8/cfc. */
static ULONG seg_config_read(USHORT segment, ULONG bus, ULONG devfn,
                             ULONG offset)
{
  if (segment != 0) {
    ULONG64 pa = ecam_address_for(segment, (UCHAR)bus, devfn);
    if (!pa)
      return 0xFFFFFFFFu;
    volatile UCHAR *space = MmMapIoSpace(pa, PAGE_SIZE, MmNonCached);
    if (!space)
      return 0xFFFFFFFFu;
    ULONG val = *(const volatile ULONG *)(space + (offset & 0xFFCu));
    MmUnmapIoSpace((PVOID)space, PAGE_SIZE);
    return val;
  }
  return config_read(bus, devfn, offset);
}

/* windows names a function by its pcie serial capability when present. */
static BOOLEAN serial_number(USHORT segment, ULONG bus, ULONG devfn,
                             PULONG64 serial)
{
  ULONG64 pa = ecam_address_for(segment, (UCHAR)bus, devfn);
  if (pa) {
    volatile ULONG *space = MmMapIoSpace(pa, PAGE_SIZE, MmNonCached);
    if (!space)
      return FALSE;
    BOOLEAN found = FALSE;
    ULONG at = 0x100;
    for (ULONG n = 0; n < 256 && at >= 0x100 && at < PAGE_SIZE && !found; n++) {
      ULONG header = space[at / 4];
      if (!header || header == 0xFFFFFFFF)
        break;
      if ((header & 0xFFFF) == 3) {
        *serial = space[at / 4 + 1] | (ULONG64)space[at / 4 + 2] << 32;
        found = TRUE;
      }
      at = header >> 20 & 0xFFC;
    }
    MmUnmapIoSpace((PVOID)space, PAGE_SIZE);
    return found;
  }
  if (segment != 0)
    return FALSE;
  BOOLEAN found = FALSE;
  ULONG at = 0x100;
  for (ULONG n = 0; n < 256 && at >= 0x100 && at < 0x1000 && !found; n++) {
    ULONG header = seg_config_read(0, bus, devfn, at);
    if (!header || header == 0xFFFFFFFFu)
      break;
    if ((header & 0xFFFFu) == 3) {
      ULONG lo = seg_config_read(0, bus, devfn, at + 4);
      ULONG hi = seg_config_read(0, bus, devfn, at + 8);
      *serial = lo | (ULONG64)hi << 32;
      found = TRUE;
    }
    at = header >> 20 & 0xFFCu;
  }
  return found;
}

static void append(PWCHAR *at, PWCHAR end, PCWSTR format, ...)
{
    va_list args;
    va_start(args, format);
    if (*at < end - 1) {
        int n = _vsnwprintf(*at, (size_t)(end - *at - 1), format, args);
        *at += n > 0 ? n + 1 : 0;
    }
    va_end(args);
}

/* the ids pci.sys reports, in its order. */
static void identify(IOP_PCI_DEVICE *d)
{
    PWCHAR h = d->HardwareIds, h_end = h + RTL_NUMBER_OF(d->HardwareIds);
    PWCHAR c = d->CompatibleIds, c_end = c + RTL_NUMBER_OF(d->CompatibleIds);
    ULONG v = d->Vendor, dev = d->Device, s = d->Subsystem, r = d->Revision;
    ULONG k = d->Class, sub = d->Subclass, pi = d->Interface;
    BOOLEAN express = d->PortType != ANY;
    append(&h, h_end, L"PCI\\VEN_%04X&DEV_%04X&SUBSYS_%08X&REV_%02X", v, dev, s, r);
    append(&h, h_end, L"PCI\\VEN_%04X&DEV_%04X&SUBSYS_%08X", v, dev, s);
    if (!s) {
        append(&h, h_end, L"PCI\\VEN_%04X&DEV_%04X&REV_%02X", v, dev, r);
        append(&h, h_end, L"PCI\\VEN_%04X&DEV_%04X", v, dev);
    }
    append(&h, h_end, L"PCI\\VEN_%04X&DEV_%04X&CC_%02X%02X%02X", v, dev, k, sub, pi);
    append(&h, h_end, L"PCI\\VEN_%04X&DEV_%04X&CC_%02X%02X", v, dev, k, sub);
    if (s) {
        append(&c, c_end, L"PCI\\VEN_%04X&DEV_%04X&REV_%02X", v, dev, r);
        append(&c, c_end, L"PCI\\VEN_%04X&DEV_%04X", v, dev);
    }
    append(&c, c_end, L"PCI\\VEN_%04X&CC_%02X%02X%02X", v, k, sub, pi);
    append(&c, c_end, L"PCI\\VEN_%04X&CC_%02X%02X", v, k, sub);
    append(&c, c_end, L"PCI\\VEN_%04X", v);
    if (express)
        append(&c, c_end, L"PCI\\CC_%02X%02X%02X&DT_%01X", k, sub, pi, d->PortType);
    append(&c, c_end, L"PCI\\CC_%02X%02X%02X", k, sub, pi);
    if (express)
        append(&c, c_end, L"PCI\\CC_%02X%02X&DT_%01X", k, sub, d->PortType);
    append(&c, c_end, L"PCI\\CC_%02X%02X", k, sub);
}

/*
 * the device id, then the instance pci.sys gives: the serial number and the slot, or the slots from the function up
 * to the root bus after the prefix of its parent.
 */
static void name(IOP_PCI_DEVICE *d)
{
    WCHAR id[64] = {}, prefix[32] = {}, slots[40] = {};
    _snwprintf(id, RTL_NUMBER_OF(id) - 1, L"PCI\\VEN_%04X&DEV_%04X&SUBSYS_%08X&REV_%02X", d->Vendor, d->Device,
               d->Subsystem, d->Revision);
    if (d->HasSerial) {
        _snwprintf(d->Instance, RTL_NUMBER_OF(d->Instance) - 1, L"%ls\\%ls%016llX%02X", id, d->PortType == 5 ? L"U" : L"",
                   d->Serial, d->Devfn);
        return;
    }
    const IOP_PCI_DEVICE *parent = d->Parent >= 0 ? &g_devices[d->Parent] : nullptr;
    IopParentIdPrefix(parent ? parent->Instance : PCI_ROOT, parent ? parent->Level : 3, prefix, RTL_NUMBER_OF(prefix));
    ULONG length = 0;
    for (const IOP_PCI_DEVICE *p = d; p && length + 2 < RTL_NUMBER_OF(slots); p = p->Parent >= 0 ? &g_devices[p->Parent] : nullptr)
        length += (ULONG)_snwprintf(slots + length, RTL_NUMBER_OF(slots) - 1 - length, L"%02X", p->Devfn);
    _snwprintf(d->Instance, RTL_NUMBER_OF(d->Instance) - 1, L"%ls\\%ls&%ls", id, prefix, slots);
}

static void present(IOP_PCI_DEVICE *d)
{
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_inbox); i++) {
        if (g_inbox[i].Class != d->Class || g_inbox[i].Subclass != d->Subclass ||
            (g_inbox[i].Interface != ANY && g_inbox[i].Interface != d->Interface) ||
            (g_inbox[i].Port != ANY && g_inbox[i].Port != d->PortType))
            continue;
        d->Desc = g_inbox[i].Desc;
        d->ClassName = g_inbox[i].ClassName;
        d->ClassGuid = g_inbox[i].ClassGuid;
        d->Manufacturer = g_inbox[i].Mfg;
        d->Service = g_inbox[i].Service;
        return;
    }
    USHORT id = (USHORT)(d->Class << 8 | d->Subclass);
    d->Desc = L"PCI Device";
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_texts); i++)
        if (g_texts[i].Id == id)
            d->Desc = g_texts[i].Text;
}

static BOOLEAN room(void)
{
    if (g_count < g_room)
        return TRUE;
    ULONG grown = g_room ? g_room * 2 : 32;
    IOP_PCI_DEVICE *list = ExAllocatePool2(POOL_FLAG_NON_PAGED, grown * sizeof(*list), KI_TAG('P', 'c', 'i', 'E'));
    if (!list)
        return FALSE;
    if (g_devices) {
        memcpy(list, g_devices, g_count * sizeof(*list));
        ExFreePool(g_devices);
    }
    g_devices = list;
    g_room = grown;
    return TRUE;
}

static void add(USHORT segment, ULONG bus, ULONG devfn, LONG parent)
{
  if (!room())
    return;
  IOP_PCI_DEVICE *d = &g_devices[g_count];
  memset(d, 0, sizeof(*d));
  d->Bus = (UCHAR)bus;
  d->Devfn = (UCHAR)devfn;
  d->Parent = parent;
  d->Level = parent >= 0 ? g_devices[parent].Level + 1 : 4;
  ULONG id = seg_config_read(segment, bus, devfn, 0);
  ULONG klass = seg_config_read(segment, bus, devfn, 8);
  d->Vendor = (USHORT)id;
  d->Device = (USHORT)(id >> 16);
  d->Revision = (UCHAR)klass;
  d->Interface = (UCHAR)(klass >> 8);
  d->Subclass = (UCHAR)(klass >> 16);
  d->Class = (UCHAR)(klass >> 24);
  d->Header =
    (UCHAR)(seg_config_read(segment, bus, devfn, 0x0C) >> 16 & 0x7F);
  d->PortType = ANY;
  if (d->Header == 0)
    d->Subsystem = seg_config_read(segment, bus, devfn, 0x2C);
  else if (d->Header == 2)
    d->Subsystem = seg_config_read(segment, bus, devfn, 0x40);
  if (seg_config_read(segment, bus, devfn, 4) >> 16 & 0x10) {
    ULONG at =
      seg_config_read(segment, bus, devfn, d->Header == 2 ? 0x14 : 0x34) &
      0xFC;
    for (ULONG n = 0; n < 48 && at >= 0x40; n++) {
      ULONG header = seg_config_read(segment, bus, devfn, at);
      if ((header & 0xFF) == 0x10)
        d->PortType = (UCHAR)(header >> 20 & 0xF);
      else if ((header & 0xFF) == 0x0D && d->Header == 1)
        d->Subsystem = seg_config_read(segment, bus, devfn, at + 4);
      at = header >> 8 & 0xFC;
    }
  }
  if (d->Header == 1)
    d->Secondary = (UCHAR)(seg_config_read(segment, bus, devfn, 0x18) >> 8);
  /* a serial number of zero names nothing, pci.sys passes it over. */
  if (d->PortType != ANY)
    d->HasSerial = serial_number(segment, bus, devfn, &d->Serial) && d->Serial;
  identify(d);
  name(d);
  present(d);
  g_count++;
}

typedef struct PCI_PENDING_BUS {
  UCHAR Bus;
  LONG Bridge;
} PCI_PENDING_BUS;

static void scan_segment_bfs(USHORT segment, UCHAR root_bus, BOOLEAN seen[256])
{
  PCI_PENDING_BUS queue[256];
  ULONG head = 0, tail = 0;
  seen[root_bus] = TRUE;
  queue[tail++] = (PCI_PENDING_BUS){root_bus, -1};
  while (head < tail) {
    ULONG bus = queue[head].Bus;
    LONG bridge = queue[head++].Bridge;
    if (segment == 0)
      mark_pci_bus_present((UCHAR)bus);
    for (ULONG slot = 0; slot < 32; slot++) {
      USHORT vid = (USHORT)seg_config_read(segment, bus, slot << 3, 0);
      if (vid == 0xFFFF || vid == 0x0000)
        continue;
      ULONG hdr0 = seg_config_read(segment, bus, slot << 3, 0x0C);
      ULONG functions = (hdr0 >> 16 & 0x80) ? 8 : 1;
      for (ULONG function = 0; function < functions; function++) {
        ULONG devfn = slot << 3 | function;
        ULONG before = g_count;
        USHORT fvid = (USHORT)seg_config_read(segment, bus, devfn, 0);
        if (fvid == 0xFFFF || fvid == 0x0000)
          continue;
        add(segment, bus, devfn, bridge);
        if (g_count == before)
          return;
        const IOP_PCI_DEVICE *d = &g_devices[before];
        if (d->Header == 1 && d->Secondary != 0 && !seen[d->Secondary]) {
          seen[d->Secondary] = TRUE;
          if (segment == 0)
            mark_pci_bus_present(d->Secondary);
          queue[tail++] = (PCI_PENDING_BUS){d->Secondary, (LONG)before};
        }
      }
    }
  }
}

static BOOLEAN bus_has_device(USHORT segment, ULONG bus)
{
  for (ULONG slot = 0; slot < 32; slot++) {
    USHORT vid = (USHORT)seg_config_read(segment, bus, slot << 3, 0);
    if (vid != 0xFFFF && vid != 0x0000)
      return TRUE;
  }
  return FALSE;
}

/* enumerate bus 0 bfs first, then the other host buses and extra segments. */
static void scan(void)
{
  find_ecam();
  mark_pci_bus_present(0);
  BOOLEAN seen0[256] = {};
  scan_segment_bfs(0, 0, seen0);
  ULONG listed;
  BOOLEAN have_list = host_bus_list(&listed);
  if (have_list) {
    for (ULONG i = 0; i < listed; i++) {
      UCHAR bus = HalBootInfo->pci_buses[i].bus;
      if (HalBootInfo->pci_buses[i].segment == 0 && !seen0[bus])
        scan_segment_bfs(0, bus, seen0);
    }
  } else {
    for (ULONG bus = 1; bus < 256; bus++) {
      if (!seen0[bus] && bus_has_device(0, bus))
        scan_segment_bfs(0, (UCHAR)bus, seen0);
    }
  }
  for (ULONG r = 0; r < g_ecam_count; r++) {
    USHORT seg = g_ecams[r].Segment;
    if (seg == 0)
      continue;
    BOOLEAN dup = FALSE;
    for (ULONG p = 0; p < r; p++) {
      if (g_ecams[p].Segment == seg &&
          g_ecams[p].StartBus == g_ecams[r].StartBus) {
        dup = TRUE;
        break;
      }
    }
    if (dup)
      continue;
    BOOLEAN seen_seg[256] = {};
    if (have_list) {
      for (ULONG i = 0; i < listed; i++) {
        UCHAR bus = HalBootInfo->pci_buses[i].bus;
        if (HalBootInfo->pci_buses[i].segment == seg && !seen_seg[bus])
          scan_segment_bfs(seg, bus, seen_seg);
      }
    } else {
      for (ULONG bus = g_ecams[r].StartBus; bus <= g_ecams[r].EndBus; bus++) {
        if (!seen_seg[bus] && bus_has_device(seg, bus))
          scan_segment_bfs(seg, (UCHAR)bus, seen_seg);
      }
    }
  }
}

#endif

ULONG IopPciDevices(const IOP_PCI_DEVICE **devices)
{
#if defined(__x86_64__)
  if (!__atomic_load_n(&g_scanned, __ATOMIC_ACQUIRE)) {
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_scan_lock);
    if (!__atomic_load_n(&g_scanned, __ATOMIC_RELAXED)) {
      scan();
      __atomic_store_n(&g_scanned, 1, __ATOMIC_RELEASE);
    }
    KeReleaseSpinLock(&g_scan_lock, irql);
  }
#endif
  *devices = g_devices;
  return g_count;
}

