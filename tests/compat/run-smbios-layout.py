#!/usr/bin/env python3
"""Exercise the production SMBIOS builder with synthetic inputs, without a VM."""
import argparse
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
PRELUDE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t UCHAR, *PUCHAR;
typedef uint16_t USHORT;
typedef uint32_t ULONG;
typedef uint64_t ULONG64;
typedef unsigned char BOOLEAN;
static struct {
    char bios_vendor[512], bios_version[512], bios_date[512];
    char system_manufacturer[512], system_product[512], system_serial[512];
    char system_sku[512], system_family[512], cpu_name[512];
    UCHAR system_uuid[16];
    ULONG cpu_mhz, cpu_count;
    ULONG64 ram_size;
} boot, *HalBootInfo = &boot;
static UCHAR KiProcessorSmbiosType(void) { return 0x6b; }
static const char *KiProcessorSmbiosManufacturer(void) { return "Fixture CPU vendor"; }
static ULONG64 KiProcessorSmbiosId(void) { return 0x123456789abcdef0ULL; }
'''
HARNESS = r'''
static ULONG rd32(const UCHAR *p) { ULONG v; memcpy(&v, p, 4); return v; }
static ULONG64 rd64(const UCHAR *p) { ULONG64 v; memcpy(&v, p, 8); return v; }
static USHORT rd16(const UCHAR *p) { USHORT v; memcpy(&v, p, 2); return v; }
static const UCHAR *str_at(const UCHAR *p, unsigned index) {
    const UCHAR *s = p + p[1];
    if (!index) return (const UCHAR *)"";
    while (--index) s += strlen((const char *)s) + 1;
    return s;
}
static void check_ref(const UCHAR *p, unsigned offset, unsigned count) {
    assert(offset < p[1]); assert(p[offset] <= count);
}
static void validate(const UCHAR *buffer, ULONG size) {
    static const UCHAR types[] = {0,1,2,3,4,16,17,32,43,127};
    static const UCHAR lengths[] = {20,27,15,21,42,23,40,11,31,4};
    const UCHAR *p = buffer, *end = buffer + size;
    for (unsigned i = 0; i < sizeof(types); i++) {
        assert(end - p >= 4); assert(p[0] == types[i]);
        if (p[1] != lengths[i]) fprintf(stderr,"type=%u length=%u expected=%u\n",p[0],p[1],lengths[i]);
        assert(p[1] == lengths[i]); assert(end - p >= p[1] + 2);
        const UCHAR *s = p + p[1], *next = NULL;
        unsigned count = 0;
        if (s[0] == 0 && s[1] == 0) next = s + 2;
        else while (s < end) {
            count++;
            while (s < end && *s) s++;
            assert(s < end); s++;
            if (s < end && *s == 0) { next = s + 1; break; }
        }
        assert(next);
        switch (p[0]) {
        case 0:
            check_ref(p,4,count); check_ref(p,5,count); check_ref(p,8,count);
            assert(!strcmp((const char *)str_at(p,p[4]),boot.bios_vendor));
            break;
        case 1: {
            const unsigned offsets[] = {4,5,6,7,25,26};
            for (unsigned j=0;j<sizeof(offsets)/sizeof(*offsets);j++) check_ref(p,offsets[j],count);
            assert(!strcmp((const char *)str_at(p,p[4]),boot.system_manufacturer));
            assert(!strcmp((const char *)str_at(p,p[7]),boot.system_serial));
            assert(!strcmp((const char *)str_at(p,p[25]),boot.system_sku));
            static const unsigned order[] = {3,2,1,0,5,4,7,6,8,9,10,11,12,13,14,15};
            for(unsigned j=0;j<16;j++) assert(p[8+j] == boot.system_uuid[order[j]]);
            break;
        }
        case 2: {
            const unsigned offsets[] = {4,5,6,7,8,10};
            for(unsigned j=0;j<sizeof(offsets)/sizeof(*offsets);j++) check_ref(p,offsets[j],count);
            assert(rd16(p+11)==3); break;
        }
        case 3:
            check_ref(p,4,count); check_ref(p,6,count); check_ref(p,7,count); check_ref(p,8,count);
            assert(p[20] == 0); break;
        case 4: {
            const unsigned offsets[] = {4,7,16,32,33,34};
            for(unsigned j=0;j<sizeof(offsets)/sizeof(*offsets);j++) check_ref(p,offsets[j],count);
            assert(rd64(p+8) == KiProcessorSmbiosId()); break;
        }
        case 16: {
            ULONG64 kb = boot.ram_size >> 10;
            assert(rd32(p+7) == (kb >= 0x80000000ULL ? 0x80000000u : kb));
            assert(rd64(p+15) == (kb >= 0x80000000ULL ? boot.ram_size : 0));
            break;
        }
        case 17: {
            const unsigned offsets[] = {16,17,23,24,25,26};
            for(unsigned j=0;j<sizeof(offsets)/sizeof(*offsets);j++) check_ref(p,offsets[j],count);
            ULONG64 mb = boot.ram_size >> 20;
            assert(rd16(p+12) == (mb >= 0x7fff ? 0x7fff : mb));
            assert(rd32(p+28) == (mb >= 0x7fff ? mb : 0));
            assert(!strcmp((const char *)str_at(p,p[16]),"Row 1"));
            assert(rd16(p+32)==6400); break;
        }
        case 43:
            assert(!memcmp(p+4,"MSFT",4)); check_ref(p,18,count);
            assert(!strcmp((const char *)str_at(p,p[18]),"Firmware TPM")); break;
        }
        p = next;
    }
    assert(p == end);
}
static void exercise(void) {
    UCHAR storage[4098]; memset(storage,0xa5,sizeof(storage));
    ULONG size = smb_build(storage+1, sizeof(storage)-2);
    assert(size > 0); validate(storage+1,size);
    assert(storage[0]==0xa5 && storage[size+1]==0xa5);
    for (ULONG capacity=0;capacity<size;capacity++) {
        memset(storage,0xa5,sizeof(storage));
        assert(smb_build(storage+1,capacity)==0);
        assert(storage[0]==0xa5 && storage[capacity+1]==0xa5);
    }
    memset(storage,0xa5,sizeof(storage));
    assert(smb_build(storage+1,size)==size);
    validate(storage+1,size); assert(storage[size+1]==0xa5);
}
int main(void) {
    strcpy(boot.bios_vendor,"Fixture BIOS"); strcpy(boot.bios_version,"fixture-1");
    strcpy(boot.bios_date,"11/15/2026"); strcpy(boot.system_manufacturer,"Fixture manufacturer");
    strcpy(boot.system_product,"Fixture model"); strcpy(boot.system_serial,"fixture-serial");
    strcpy(boot.system_sku,"fixture-sku"); strcpy(boot.system_family,"Fixture family");
    strcpy(boot.cpu_name,"Fixture CPU"); boot.cpu_mhz=3200; boot.cpu_count=8;
    for(unsigned i=0;i<16;i++) boot.system_uuid[i]=i;
    boot.ram_size=16ULL<<30; exercise();
    boot.ram_size=32767ULL<<20; exercise();
    boot.ram_size=64ULL<<30; exercise();
    boot.ram_size=4ULL<<40; exercise();
    boot.system_sku[0]=boot.system_family[0]=boot.bios_date[0]=boot.cpu_name[0]=0;
    exercise();
    memset(boot.system_manufacturer,'M',sizeof(boot.system_manufacturer)-1);
    boot.system_manufacturer[sizeof(boot.system_manufacturer)-1]=0;
    exercise();
    UCHAR data[512];
    SMB_BUILDER b={data,0,sizeof(data)}; smb_begin(&b,0,0);
    for(unsigned i=0;i<17;i++) smb_string(&b,"fixture");
    assert(b.Failed); smb_end(&b);
    b=(SMB_BUILDER){data,0,sizeof(data)}; smb_begin(&b,0,0);
    for(unsigned i=0;i<252;i++) smb_byte(&b,0);
    smb_end(&b); assert(b.Failed);
    puts("SMBIOS BUILDER REGRESSION PASS"); return 0;
}
'''

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--source', type=Path, default=ROOT/'guest/ntos/ex/sysinfo.c')
    args = parser.parse_args()
    text = args.source.read_text()
    start = text.index('typedef struct SMB_BUILDER')
    stop = text.index('/*\n * the raw firmware data of the acpi tables', start)
    args.output.mkdir(parents=True, exist_ok=True)
    src = args.output/'smbios-builder-fixture.c'
    exe = args.output/'smbios-builder-fixture'
    src.write_text(PRELUDE + text[start:stop] + HARNESS)
    subprocess.run(['clang','-std=c23','-g','-O1','-fsanitize=address,undefined',
                    '-fno-omit-frame-pointer',str(src),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)

if __name__ == '__main__':
    main()
