// ============================================================================
// mod_system.c - kernel module "system": hardware and firmware information
//
// Built as a flat binary (\System\Kernel\system.mod) linked at a fixed
// address by module.ld. The core loads it at start-up and adds its commands.
// ============================================================================

#include "lib.h"

static void cmd_systeminfo(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    scprint(sh->st, L"\r\n=== CustomOS System Information ===\r\n", 0x0B);
    put(sh, L" OS Version : CustomOS " OS_VERSION L"\r\n");
    put(sh, L" Architecture: x86_64 (64-bit Freestanding UEFI)\r\n");

    put(sh, L" Firmware Vendor: ");
    put(sh, sh->st->FirmwareVendor);
    put(sh, L"\r\n");

    CHAR16 cpuBuffer[64];
    get_cpu_brand_string(cpuBuffer, 64);
    put(sh, L" CPU Model   : ");
    put(sh, cpuBuffer);
    put(sh, L"\r\n");

    put(sh, L" Platform    : Bare-Metal / UEFI Host\r\n");

    CHAR16 memString[64];
    UINT64 totalBytes = get_total_memory_bytes(sh->st);
    format_memory_size(totalBytes, memString, 64);
    put(sh, L" Memory      : ");
    put(sh, memString);
    put(sh, L" Detected\r\n");

    scprint(sh->st, L"=====================================\r\n", 0x0B);
}


// ---- small helpers ---------------------------------------------------------

static UINT16 rd16(const UINT8 *p) { return (UINT16)(p[0] | (p[1] << 8)); }
static UINT32 rd32(const UINT8 *p) { return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24); }
static UINT64 rd64(const UINT8 *p) { return (UINT64)rd32(p) | ((UINT64)rd32(p + 4) << 32); }

static BOOLEAN guid_eq(const EFI_GUID *a, const EFI_GUID *b) {
    const UINT8 *x = (const UINT8 *)a, *y = (const UINT8 *)b;
    for (UINTN i = 0; i < sizeof(EFI_GUID); i++) if (x[i] != y[i]) return FALSE;
    return TRUE;
}

// 0 when the n bytes at p equal the ASCII text s.
static int memcmp_u8(const UINT8 *p, const char *s, int n) {
    for (int i = 0; i < n; i++) if (p[i] != (UINT8)s[i]) return 1;
    return 0;
}

// Prints `n` bytes of an ASCII field (OEM ids and the like); anything odd shows as '.'.
static void put_ascii(SHELL *sh, const UINT8 *s, int n) {
    CHAR16 b[40];
    int i = 0;
    for (; i < n && i < 39 && s[i]; i++) b[i] = (s[i] >= 32 && s[i] < 127) ? s[i] : L'.';
    while (i > 0 && b[i - 1] == L' ') i--;
    b[i] = 0;
    put(sh, b);
}

// ---- memory and memmap -----------------------------------------------------

static BOOLEAN load_memmap(SHELL *sh, EFI_MEMORY_DESCRIPTOR **map, UINTN *bytes, UINTN *dsize) {
    EFI_BOOT_SERVICES *bs = sh->st->BootServices;
    UINTN size = 0, key, ds = 0;
    UINT32 ver;
    EFI_MEMORY_DESCRIPTOR *m = 0;

    if (bs->GetMemoryMap(&size, 0, &key, &ds, &ver) != EFI_BUFFER_TOO_SMALL || ds == 0) goto fail;
    size += 8 * ds;                          // allocating the buffer can add map entries
    if (bs->AllocatePool(EfiLoaderData, size, (void **)&m) != EFI_SUCCESS) goto fail;
    if (bs->GetMemoryMap(&size, m, &key, &ds, &ver) != EFI_SUCCESS) { bs->FreePool(m); goto fail; }
    *map = m; *bytes = size; *dsize = ds;
    return TRUE;
fail:
    put_err(sh, L"\r\n[X] The firmware would not give out its memory map.\r\n");
    return FALSE;
}

static void cmd_memory(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    EFI_MEMORY_DESCRIPTOR *map; UINTN bytes, ds;
    UINT64 freeB = 0, loader = 0, bootsvc = 0, runtime = 0, acpi = 0, reserved = 0, other = 0;

    if (!load_memmap(sh, &map, &bytes, &ds)) return;
    for (UINTN i = 0; i < bytes / ds; i++) {
        EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)map + i * ds);
        UINT64 b = d->NumberOfPages * 4096;
        switch (d->Type) {
            case EfiConventionalMemory: freeB += b; break;
            case EfiLoaderCode: case EfiLoaderData: loader += b; break;
            case EfiBootServicesCode: case EfiBootServicesData: bootsvc += b; break;
            case EfiRuntimeServicesCode: case EfiRuntimeServicesData: runtime += b; break;
            case EfiACPIReclaimMemory: case EfiACPIMemoryNVS: acpi += b; break;
            case EfiReservedMemoryType: reserved += b; break;
            default: other += b; break;
        }
    }
    sh->st->BootServices->FreePool(map);

    put(sh, L"\r\n  Free memory          : "); put_size_pad(sh, freeB, 10);
    put(sh, L"\r\n  CustomOS and loader  : "); put_size_pad(sh, loader, 10);
    put(sh, L"\r\n  Firmware (boot)      : "); put_size_pad(sh, bootsvc, 10);
    put(sh, L"\r\n  Firmware (runtime)   : "); put_size_pad(sh, runtime, 10);
    put(sh, L"\r\n  ACPI tables          : "); put_size_pad(sh, acpi, 10);
    put(sh, L"\r\n  ----------------------------------\r\n  Total RAM            : ");
    put_size_pad(sh, freeB + loader + bootsvc + runtime + acpi, 10);
    put(sh, L"\r\n\r\n  Not counted as RAM   : ");
    put_size_pad(sh, reserved + other, 10);
    put(sh, L"  (reserved and hardware address space)\r\n");
}

static const CHAR16 *const memtype_names[14] = {
    L"Reserved", L"LoaderCode", L"LoaderData", L"BootCode", L"BootData", L"RuntimeCode", L"RuntimeData",
    L"Free", L"Unusable", L"ACPIReclaim", L"ACPINVS", L"MMIO", L"MMIOPorts", L"PalCode" };

static void cmd_memmap(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    EFI_MEMORY_DESCRIPTOR *map; UINTN bytes, ds;
    if (!load_memmap(sh, &map, &bytes, &ds)) return;

    PAGER pg;
    pager_init(&pg, sh);
    put(sh, L"\r\n");
    pager_line(&pg, L"Type         Start                 Pages  Size");
    for (UINTN i = 0; i < bytes / ds; i++) {
        EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)map + i * ds);
        CHAR16 line[120], tmp[40];
        const CHAR16 *name = (d->Type < 14) ? memtype_names[d->Type] : L"Other";
        str_set(line, 120, name);
        while (str_len(line) < 13) str_cat(line, 120, L" ");
        str_cat(line, 120, L"0x");
        hex_str(d->PhysicalStart, 16, tmp);
        str_cat(line, 120, tmp);
        str_cat(line, 120, L"  ");
        scitoa(d->NumberOfPages, tmp);
        for (int k = str_len(tmp); k < 9; k++) str_cat(line, 120, L" ");
        str_cat(line, 120, tmp);
        str_cat(line, 120, L"  ");
        format_memory_size(d->NumberOfPages * 4096, tmp, 40);
        str_cat(line, 120, tmp);
        if (!pager_line(&pg, line)) break;
    }
    sh->st->BootServices->FreePool(map);
}

// ---- uptime ----------------------------------------------------------------

static long long seconds_of(const EFI_TIME *t) {
    return days_from_civil(t->Year, t->Month, t->Day) * 86400LL + t->Hour * 3600LL + t->Minute * 60LL + t->Second;
}

static void cmd_uptime(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    EFI_TIME now;
    if (!sh->haveStartTime) {
        put_err(sh, L"\r\n[X] The clock was not available when CustomOS started, so the uptime is unknown.\r\n");
        return;
    }
    if (!get_clock_utc(sh, &now)) return;
    long long secs = seconds_of(&now) - seconds_of(&sh->startTime);
    EFI_TIME start = sh->startTime;           // shown in the user's time zone
    if (sh->tzMinutes) time_shift(&start, sh->tzMinutes);
    if (secs < 0) {
        put_err(sh, L"\r\n[X] The clock was set back since CustomOS started, so the uptime is unknown.\r\n");
        return;
    }
    put(sh, L"\r\nStarted at ");
    put_num(sh, start.Year); put(sh, L"-"); put_2d(sh, start.Month); put(sh, L"-"); put_2d(sh, start.Day);
    put(sh, L" ");
    put_2d(sh, start.Hour); put(sh, L":"); put_2d(sh, start.Minute); put(sh, L":"); put_2d(sh, start.Second);
    put(sh, L"\r\nRunning for ");
    UINT64 d = (UINT64)(secs / 86400), h = (UINT64)(secs % 86400 / 3600), m = (UINT64)(secs % 3600 / 60), s = (UINT64)(secs % 60);
    if (d) { put_count(sh, d, L"day", L"days"); put(sh, L", "); }
    if (d || h) { put_count(sh, h, L"hour", L"hours"); put(sh, L", "); }
    if (d || h || m) { put_count(sh, m, L"minute", L"minutes"); put(sh, L", "); }
    put_count(sh, s, L"second", L"seconds");
    put(sh, L"\r\n");
}

// ---- cpuinfo ---------------------------------------------------------------

static void cmd_cpuinfo(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    unsigned int a, b, c, d;
    char vendor[13];
    CHAR16 brand[64];

    __cpuid(0, a, b, c, d);
    unsigned int maxLeaf = a;
    memcpy(vendor, &b, 4); memcpy(vendor + 4, &d, 4); memcpy(vendor + 8, &c, 4);
    vendor[12] = 0;

    get_cpu_brand_string(brand, 64);
    put(sh, L"\r\n  Name        : "); put(sh, brand);
    put(sh, L"\r\n  Vendor      : "); put_ascii(sh, (const UINT8 *)vendor, 12);

    unsigned int ecx1 = 0, edx1 = 0, ebx7 = 0;
    if (maxLeaf >= 1) {
        __cpuid(1, a, b, c, d);
        ecx1 = c; edx1 = d;
        unsigned int family = (a >> 8) & 0xF, model = (a >> 4) & 0xF, stepping = a & 0xF;
        if (family == 0xF) family += (a >> 20) & 0xFF;
        if ((((a >> 8) & 0xF) == 0xF) || (((a >> 8) & 0xF) == 6)) model += ((a >> 16) & 0xF) << 4;
        put(sh, L"\r\n  Family      : "); put_num(sh, family);
        put(sh, L"   Model: "); put_num(sh, model);
        put(sh, L"   Stepping: "); put_num(sh, stepping);
        put(sh, L"\r\n  Logical CPUs: ");
        put_num(sh, (edx1 & (1u << 28)) ? ((b >> 16) & 0xFF) : 1);
        put(sh, L"  (in this package, as reported by CPUID)");
    }
    if (maxLeaf >= 7) {
        __cpuid_count(7, 0, a, b, c, d);
        ebx7 = b;
    }
    put(sh, L"\r\n  Features    :");
    static const struct { int reg; unsigned bit; const CHAR16 *name; } feats[] = {
        { 0, 25, L"sse" }, { 0, 26, L"sse2" }, { 1, 0, L"sse3" }, { 1, 9, L"ssse3" }, { 1, 19, L"sse4.1" },
        { 1, 20, L"sse4.2" }, { 1, 23, L"popcnt" }, { 1, 25, L"aes" }, { 1, 28, L"avx" }, { 2, 5, L"avx2" },
        { 1, 21, L"x2apic" }, { 0, 24, L"fxsr" } };
    int shown = 0;
    for (UINTN i = 0; i < sizeof(feats) / sizeof(feats[0]); i++) {
        unsigned int v = feats[i].reg == 0 ? edx1 : feats[i].reg == 1 ? ecx1 : ebx7;
        if (v & (1u << feats[i].bit)) { put(sh, L" "); put(sh, feats[i].name); shown++; }
    }
    if (!shown) put(sh, L" (none reported)");
    put(sh, L"\r\n  Virtual machine: ");
    put(sh, (ecx1 & (1u << 31)) ? L"yes (a hypervisor is present)" : L"no");
    put(sh, L"\r\n");
}

// ---- diskinfo --------------------------------------------------------------

static void cmd_diskinfo(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    EFI_FILE_PROTOCOL *root = 0;
    UINT64 buf[128];
    UINTN size = sizeof buf;
    EFI_GUID g = EFI_FILE_SYSTEM_INFO_GUID;

    if (!open_volume(sh->device, sh->st, &root)) { put_err(sh, L"\r\n[X] Could not open the file system.\r\n"); return; }
    if (root->GetInfo(root, &g, &size, buf) != EFI_SUCCESS) {
        root->Close(root);
        put_err(sh, L"\r\n[X] The file system would not report its size.\r\n");
        return;
    }
    EFI_FILE_SYSTEM_INFO *fs = (EFI_FILE_SYSTEM_INFO *)buf;
    UINT64 total = fs->VolumeSize, freeB = fs->FreeSpace, used = total >= freeB ? total - freeB : 0;

    put(sh, L"\r\n  Volume label : ");
    put(sh, fs->VolumeLabel[0] ? fs->VolumeLabel : L"(none)");
    put(sh, L"\r\n  Total size   : "); put_size(sh, total);
    put(sh, L"  ("); put_num(sh, total); put(sh, L" bytes)");
    put(sh, L"\r\n  Used         : "); put_size(sh, used);
    put(sh, L"\r\n  Free         : "); put_size(sh, freeB);
    if (total > 0) { put(sh, L"  ("); put_num(sh, freeB / (total / 100 ? total / 100 : 1)); put(sh, L"% free)"); }
    put(sh, L"\r\n  Block size   : "); put_num(sh, fs->BlockSize); put(sh, L" bytes");
    put(sh, L"\r\n  Access       : "); put(sh, fs->ReadOnly ? L"read-only" : L"read and write");
    put(sh, L"\r\n");
    root->Close(root);
}

// ---- devices ---------------------------------------------------------------

static void cmd_devices(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    static const struct { EFI_GUID guid; const CHAR16 *name; } kinds[] = {
        { { 0x964e5b21, 0x6459, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } }, L"Disks and partitions (block devices)" },
        { { 0x964e5b22, 0x6459, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } }, L"File systems" },
        { { 0x9042a9de, 0x23dc, 0x4a38, { 0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a } }, L"Graphics outputs" },
        { { 0x2f707ebb, 0x4a1a, 0x11d4, { 0x9a, 0x38, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } }, L"PCI root bridges" },
        { { 0x4cf5b200, 0x68b8, 0x4ca5, { 0x9e, 0xec, 0xb2, 0x3e, 0x3f, 0x50, 0x02, 0x9a } }, L"PCI devices" },
        { { 0x2b2f68d6, 0x0cd2, 0x44cf, { 0x8e, 0x8b, 0xbb, 0xa2, 0x0b, 0x1b, 0x5b, 0x75 } }, L"USB devices" },
        { { 0xa19832b9, 0xac25, 0x11d3, { 0x9a, 0x2d, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } }, L"Network interfaces" },
        { { 0xbb25cf6f, 0xf1d4, 0x11d2, { 0x9a, 0x0c, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0xfd } }, L"Serial ports" },
        { { 0x31878c87, 0x0b75, 0x11d5, { 0x9a, 0x4f, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } }, L"Mice (relative pointers)" },
        { { 0x8d59d32b, 0xc655, 0x4ae9, { 0x9b, 0x15, 0xf2, 0x59, 0x04, 0x99, 0x2a, 0x43 } }, L"Touch / absolute pointers" } };

    put(sh, L"\r\nDevices the firmware has drivers for:\r\n");
    for (UINTN i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        UINTN n = 0;
        EFI_HANDLE *handles = 0;
        EFI_GUID g = kinds[i].guid;
        if (sh->st->BootServices->LocateHandleBuffer(ByProtocol, &g, 0, &n, &handles) == EFI_SUCCESS) {
            if (handles) sh->st->BootServices->FreePool(handles);
        } else {
            n = 0;
        }
        put(sh, L"  ");
        put_pad(sh, kinds[i].name, 38);
        put_numr(sh, n, 3);
        put(sh, L"\r\n");
    }
}

// ---- pci -------------------------------------------------------------------


// The core provides PCI configuration access through the services table.
#define pci_read32(bus, dev, fn, off) (sh->svc->pci_read32((bus), (dev), (fn), (off)))


static const CHAR16 *pci_vendor_name(UINT16 v) {
    switch (v) {
        case 0x8086: return L"Intel";
        case 0x1234: return L"QEMU";
        case 0x1AF4: return L"Red Hat (virtio)";
        case 0x1B36: return L"Red Hat (QEMU)";
        case 0x1022: return L"AMD";
        case 0x1002: return L"AMD/ATI";
        case 0x10DE: return L"NVIDIA";
        case 0x10EC: return L"Realtek";
        case 0x15AD: return L"VMware";
        case 0x80EE: return L"VirtualBox";
        case 0x106B: return L"Apple";
        case 0x14E4: return L"Broadcom";
        case 0x1B21: return L"ASMedia";
        case 0x1106: return L"VIA";
        default:     return 0;
    }
}

static const CHAR16 *pci_class_name(UINT32 cls) {      // cls = base<<16 | sub<<8 | prog-if
    switch (cls >> 8) {
        case 0x0000: return L"Unclassified device";
        case 0x0100: return L"SCSI controller";
        case 0x0101: return L"IDE controller";
        case 0x0105: return L"ATA controller";
        case 0x0106: return L"SATA controller";
        case 0x0107: return L"SAS controller";
        case 0x0108: return L"NVMe controller";
        case 0x0200: return L"Ethernet controller";
        case 0x0280: return L"Network controller";
        case 0x0300: return L"VGA display controller";
        case 0x0380: return L"Display controller";
        case 0x0401: return L"Audio device";
        case 0x0403: return L"Audio controller";
        case 0x0600: return L"Host bridge";
        case 0x0601: return L"ISA bridge";
        case 0x0604: return L"PCI bridge";
        case 0x0680: return L"Other bridge";
        case 0x0C03: return L"USB controller";
        case 0x0C05: return L"SMBus controller";
    }
    switch (cls >> 16) {
        case 0x01: return L"Storage controller";
        case 0x02: return L"Network controller";
        case 0x03: return L"Display controller";
        case 0x04: return L"Multimedia device";
        case 0x05: return L"Memory controller";
        case 0x06: return L"Bridge";
        case 0x07: return L"Communication controller";
        case 0x08: return L"System peripheral";
        case 0x09: return L"Input device";
        case 0x0C: return L"Serial bus controller";
        default:   return L"Other device";
    }
}

static void cmd_pci(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    PAGER pg;
    UINT64 found = 0;
    pager_init(&pg, sh);
    put(sh, L"\r\n");
    pager_line(&pg, L"Bus:Dev.Fn  Vendor:Device  Maker             Kind");
    for (int bus = 0; bus < 256 && !pg.quit; bus++) {
        for (int dev = 0; dev < 32 && !pg.quit; dev++) {
            UINT32 id0 = pci_read32(bus, dev, 0, 0);
            if ((id0 & 0xFFFF) == 0xFFFF) continue;
            int nfn = (((pci_read32(bus, dev, 0, 0x0C) >> 16) & 0x80) != 0) ? 8 : 1;
            for (int fn = 0; fn < nfn; fn++) {
                UINT32 id = (fn == 0) ? id0 : pci_read32(bus, dev, fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) continue;
                UINT32 cls = pci_read32(bus, dev, fn, 8) >> 8;
                CHAR16 line[120], tmp[20];
                hex_str((UINT64)bus, 2, tmp);  str_set(line, 120, tmp);
                str_cat(line, 120, L":");
                hex_str((UINT64)dev, 2, tmp);  str_cat(line, 120, tmp);
                str_cat(line, 120, L".");
                hex_str((UINT64)fn, 1, tmp);   str_cat(line, 120, tmp);
                str_cat(line, 120, L"     ");
                hex_str(id & 0xFFFF, 4, tmp);  str_cat(line, 120, tmp);
                str_cat(line, 120, L":");
                hex_str(id >> 16, 4, tmp);     str_cat(line, 120, tmp);
                str_cat(line, 120, L"    ");
                const CHAR16 *maker = pci_vendor_name((UINT16)(id & 0xFFFF));
                str_cat(line, 120, maker ? maker : L"");
                for (int k = str_len(line); k < 48; k++) str_cat(line, 120, L" ");
                str_cat(line, 120, pci_class_name(cls));
                found++;
                if (!pager_line(&pg, line)) break;
            }
        }
    }
    if (!pg.quit) {
        put(sh, L"\r\n");
        put_count(sh, found, L"PCI device", L"PCI devices");
        put(sh, L" found.\r\n");
    }
}

// ---- acpi ------------------------------------------------------------------

static const void *find_config_table(SHELL *sh, const EFI_GUID *guid) {
    EFI_CONFIGURATION_TABLE *t = sh->st->ConfigurationTable;
    for (UINTN i = 0; t && i < sh->st->NumberOfTableEntries; i++) {
        if (guid_eq(&t[i].VendorGuid, guid)) return t[i].VendorTable;
    }
    return 0;
}

static UINT8 sum_bytes(const UINT8 *p, UINT32 n) {
    UINT8 s = 0;
    for (UINT32 i = 0; i < n; i++) s = (UINT8)(s + p[i]);
    return s;
}

static void put_hex_addr(SHELL *sh, UINT64 a) { put(sh, L"0x"); put_hex(sh, a, 16); }

static void cmd_acpi(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    EFI_GUID g20 = EFI_ACPI_20_TABLE_GUID, g10 = EFI_ACPI_10_TABLE_GUID;
    const UINT8 *rsdp = (const UINT8 *)find_config_table(sh, &g20);
    BOOLEAN v2 = rsdp != 0;
    if (!rsdp) rsdp = (const UINT8 *)find_config_table(sh, &g10);
    if (!rsdp) { put_err(sh, L"\r\n[X] The firmware did not provide ACPI tables.\r\n"); return; }
    if (memcmp_u8(rsdp, "RSD PTR ", 8) != 0) { put_err(sh, L"\r\n[X] The ACPI root pointer is damaged (wrong signature).\r\n"); return; }

    UINT8 rev = rsdp[15];
    UINT64 xsdt = (rev >= 2) ? rd64(rsdp + 24) : 0;
    UINT32 rsdt = rd32(rsdp + 16);
    put(sh, L"\r\nACPI root pointer at "); put_hex_addr(sh, (UINT64)(UINTN)rsdp);
    put(sh, L"  revision "); put_num(sh, rev);
    put(sh, L" ("); put(sh, v2 ? L"ACPI 2.0 or newer" : L"ACPI 1.0"); put(sh, L")  OEM: ");
    put_ascii(sh, rsdp + 9, 6);
    put(sh, L"\r\n");

    const UINT8 *root; BOOLEAN wide;
    if (xsdt) { root = (const UINT8 *)(UINTN)xsdt; wide = TRUE; put(sh, L"Table list (XSDT) at "); put_hex_addr(sh, xsdt); }
    else      { root = (const UINT8 *)(UINTN)rsdt; wide = FALSE; put(sh, L"Table list (RSDT) at "); put_hex_addr(sh, rsdt); }
    put(sh, L"\r\n");
    if (!root || memcmp_u8(root, wide ? "XSDT" : "RSDT", 4) != 0) { put_err(sh, L"[X] The table list is missing or damaged.\r\n"); return; }

    UINT32 len = rd32(root + 4);
    if (len < 36 || len > 0x100000) { put_err(sh, L"[X] The table list has an impossible size.\r\n"); return; }
    UINT32 count = (len - 36) / (wide ? 8 : 4);

    PAGER pg;
    pager_init(&pg, sh);
    pager_line(&pg, L"");
    pager_line(&pg, L"Table  Length  Rev  Checksum  OEM");
    for (UINT32 i = 0; i < count && i < 256; i++) {
        UINT64 addr = wide ? rd64(root + 36 + i * 8) : rd32(root + 36 + i * 4);
        const UINT8 *t = (const UINT8 *)(UINTN)addr;
        CHAR16 line[100], tmp[40];
        if (!t) continue;
        UINT32 tlen = rd32(t + 4);
        int n = 0;
        for (int k = 0; k < 4; k++) line[n++] = (t[k] >= 32 && t[k] < 127) ? t[k] : L'.';
        line[n] = 0;
        str_cat(line, 100, L"   ");
        scitoa(tlen, tmp);
        for (int k = str_len(tmp); k < 6; k++) str_cat(line, 100, L" ");
        str_cat(line, 100, tmp);
        str_cat(line, 100, L"  ");
        scitoa(t[8], tmp);
        for (int k = str_len(tmp); k < 3; k++) str_cat(line, 100, L" ");
        str_cat(line, 100, tmp);
        str_cat(line, 100, L"  ");
        str_cat(line, 100, (tlen >= 36 && tlen <= 0x1000000 && sum_bytes(t, tlen) == 0) ? L"OK       " : L"BAD      ");
        str_cat(line, 100, L"  ");
        n = str_len(line);
        for (int k = 0; k < 6 && t[10 + k]; k++) line[n++] = (t[10 + k] >= 32 && t[10 + k] < 127) ? t[10 + k] : L'.';
        line[n] = 0;
        if (!pager_line(&pg, line)) break;
    }
}

// ---- smbios ----------------------------------------------------------------

// Returns string number `idx` (1-based) from the text area of an SMBIOS structure.
static void smbios_string(const UINT8 *s, const UINT8 *tableEnd, int idx, CHAR16 *out, int max) {
    const UINT8 *p = s + s[1];
    out[0] = 0;
    if (idx <= 0) return;
    for (int cur = 1; p < tableEnd && *p; cur++) {
        if (cur == idx) {
            int n = 0;
            while (p < tableEnd && *p && n < max - 1) { out[n++] = (*p >= 32 && *p < 127) ? *p : L'.'; p++; }
            out[n] = 0;
            return;
        }
        while (p < tableEnd && *p) p++;
        p++;
    }
}

static const UINT8 *smbios_next(const UINT8 *s, const UINT8 *tableEnd) {
    const UINT8 *p = s + s[1];
    while (p + 1 < tableEnd && !(p[0] == 0 && p[1] == 0)) p++;
    return p + 2;
}

static void put_field(SHELL *sh, const CHAR16 *label, const UINT8 *s, const UINT8 *end, int offset) {
    CHAR16 b[80];
    smbios_string(s, end, s[offset], b, 80);
    put(sh, label);
    put(sh, b[0] ? b : L"-");
}

static const CHAR16 *memory_type_name(UINT8 t) {
    switch (t) {
        case 0x12: return L"DDR";
        case 0x13: return L"DDR2";
        case 0x18: return L"DDR3";
        case 0x1A: return L"DDR4";
        case 0x1B: return L"LPDDR";
        case 0x1E: return L"LPDDR4";
        case 0x22: return L"DDR5";
        case 0x23: return L"LPDDR5";
        case 0x0F: return L"SDRAM";
        default:   return L"";
    }
}

static void cmd_smbios(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    EFI_GUID g3 = EFI_SMBIOS3_TABLE_GUID, g2 = EFI_SMBIOS_TABLE_GUID;
    const UINT8 *ep = (const UINT8 *)find_config_table(sh, &g3);
    const UINT8 *table; UINT32 tlen; int major, minor;

    if (ep && memcmp_u8(ep, "_SM3_", 5) == 0) {
        major = ep[7]; minor = ep[8];
        tlen = rd32(ep + 12);
        table = (const UINT8 *)(UINTN)rd64(ep + 16);
    } else {
        ep = (const UINT8 *)find_config_table(sh, &g2);
        if (!ep || memcmp_u8(ep, "_SM_", 4) != 0) {
            put_err(sh, L"\r\n[X] The firmware did not provide SMBIOS information.\r\n");
            return;
        }
        major = ep[6]; minor = ep[7];
        tlen = rd16(ep + 22);
        table = (const UINT8 *)(UINTN)rd32(ep + 24);
    }
    if (!table || tlen < 4 || tlen > 0x100000) { put_err(sh, L"\r\n[X] The SMBIOS table is missing or damaged.\r\n"); return; }
    const UINT8 *end = table + tlen;

    put(sh, L"\r\nSMBIOS "); put_num(sh, (UINT64)major); put(sh, L"."); put_num(sh, (UINT64)minor); put(sh, L"\r\n");
    int dimms = 0, cpus = 0;
    for (const UINT8 *s = table; s + 4 <= end && s[1] >= 4 && s + s[1] <= end && s[0] != 127; s = smbios_next(s, end)) {
        switch (s[0]) {
            case 0:
                if (s[1] >= 9) {
                    put_field(sh, L"  BIOS     : ", s, end, 4); put_field(sh, L", version ", s, end, 5);
                    put_field(sh, L", dated ", s, end, 8); put(sh, L"\r\n");
                }
                break;
            case 1:
                if (s[1] >= 8) {
                    put_field(sh, L"  System   : ", s, end, 4); put_field(sh, L" ", s, end, 5);
                    put_field(sh, L" (version ", s, end, 6); put(sh, L")\r\n");
                }
                break;
            case 2:
                if (s[1] >= 8) {
                    put_field(sh, L"  Board    : ", s, end, 4); put_field(sh, L" ", s, end, 5); put(sh, L"\r\n");
                }
                break;
            case 4:
                if (s[1] >= 0x18 && cpus < 16) {
                    cpus++;
                    put_field(sh, L"  Processor: ", s, end, 0x10);
                    UINT16 mhz = rd16(s + 0x16);
                    if (mhz) { put(sh, L", "); put_num(sh, mhz); put(sh, L" MHz"); }
                    put(sh, L"\r\n");
                }
                break;
            case 17:
                if (s[1] >= 0x15 && dimms < 32) {
                    UINT16 sz = rd16(s + 0x0C);
                    UINT64 bytes = 0;
                    if (sz == 0 || sz == 0xFFFF) break;                    // empty slot / unknown
                    if (sz == 0x7FFF && s[1] >= 0x20) bytes = (UINT64)rd32(s + 0x1C) * 1024 * 1024;
                    else if (sz & 0x8000) bytes = (UINT64)(sz & 0x7FFF) * 1024;
                    else bytes = (UINT64)sz * 1024 * 1024;
                    dimms++;
                    put_field(sh, L"  Memory   : ", s, end, 0x10);
                    put(sh, L": "); put_size(sh, bytes);
                    const CHAR16 *tn = memory_type_name(s[0x12]);
                    if (tn[0]) { put(sh, L" "); put(sh, tn); }
                    if (s[1] >= 0x17) { UINT16 sp = rd16(s + 0x15); if (sp) { put(sh, L" "); put_num(sh, sp); put(sh, L" MT/s"); } }
                    put(sh, L"\r\n");
                }
                break;
        }
    }
}

// ---- bootorder and efivars -------------------------------------------------

static EFI_STATUS get_var(SHELL *sh, const CHAR16 *name, EFI_GUID *g, void *buf, UINTN *size, UINT32 *attr) {
    return sh->st->RuntimeServices->GetVariable((CHAR16 *)name, g, attr, size, buf);
}

static void cmd_bootorder(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    EFI_GUID g = EFI_GLOBAL_VARIABLE_GUID;
    UINT64 store[128];
    UINT16 order[64];
    UINTN size = sizeof order;
    UINT16 current = 0xFFFF;
    UINTN csz = sizeof current;

    if (get_var(sh, L"BootOrder", &g, order, &size, 0) != EFI_SUCCESS || size < 2) {
        put_err(sh, L"\r\n[X] No boot order is stored in the firmware.\r\n");
        return;
    }
    if (get_var(sh, L"BootCurrent", &g, &current, &csz, 0) != EFI_SUCCESS || csz != 2) current = 0xFFFF;

    put(sh, L"\r\nBoot order (the firmware tries these from the top):\r\n");
    for (UINTN i = 0; i < size / 2; i++) {
        CHAR16 name[12], hex[8];
        str_set(name, 12, L"Boot");
        hex_str(order[i], 4, hex);
        str_cat(name, 12, hex);
        UINTN osz = sizeof store;
        put(sh, L"  "); put_num(sh, (UINT64)(i + 1)); put(sh, L". "); put(sh, name); put(sh, L"  ");
        if (get_var(sh, name, &g, store, &osz, 0) == EFI_SUCCESS && osz >= 8) {
            // EFI_LOAD_OPTION: attributes(4), file path list length(2), then the description text.
            const UINT8 *p = (const UINT8 *)store;
            const CHAR16 *desc = (const CHAR16 *)(p + 6);
            UINTN maxChars = (osz - 6) / 2, n = 0;
            while (n < maxChars && desc[n]) n++;
            if (n < maxChars) put(sh, desc); else put(sh, L"(unreadable name)");
        } else {
            put(sh, L"(entry not found)");
        }
        if (order[i] == current) put(sh, L"   <- started from this one");
        put(sh, L"\r\n");
    }
}

static void cmd_efivars(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;
    CHAR16 name[128];
    EFI_GUID g;
    PAGER pg;
    UINT64 shown = 0, total = 0;

    name[0] = 0;
    memset(&g, 0, sizeof g);
    pager_init(&pg, sh);
    put(sh, L"\r\n");
    pager_line(&pg, L"Name                         Size  Flags     Owner");
    for (;;) {
        UINTN nsz = sizeof name;
        EFI_STATUS st = sh->st->RuntimeServices->GetNextVariableName(&nsz, name, &g);
        if (st != EFI_SUCCESS) break;
        total++;
        if (argc == 2 && !contains_nocase(name, argv[1])) continue;

        UINTN vsz = 0;
        UINT32 attr = 0;
        EFI_STATUS rs = sh->st->RuntimeServices->GetVariable(name, &g, &attr, &vsz, 0);
        CHAR16 line[140], tmp[20];
        str_set(line, 140, name);
        if (str_len(line) > 26) line[26] = 0;
        while (str_len(line) < 26) str_cat(line, 140, L" ");
        scitoa(rs == EFI_BUFFER_TOO_SMALL || rs == EFI_SUCCESS ? vsz : 0, tmp);
        for (int k = str_len(tmp); k < 7; k++) str_cat(line, 140, L" ");
        str_cat(line, 140, tmp);
        str_cat(line, 140, L"  ");
        str_cat(line, 140, (attr & 1) ? L"NV " : L"-- ");
        str_cat(line, 140, (attr & 2) ? L"BS " : L"-- ");
        str_cat(line, 140, (attr & 4) ? L"RT " : L"-- ");
        str_cat(line, 140, L" ");
        hex_str(g.Data1, 8, tmp);
        str_cat(line, 140, tmp);
        shown++;
        if (!pager_line(&pg, line)) break;
    }
    if (!pg.quit) {
        put(sh, L"\r\n");
        put_count(sh, shown, L"variable", L"variables");
        if (argc == 2) { put(sh, L" match (of "); put_num(sh, total); put(sh, L")"); }
        put(sh, L".\r\nFlags: NV kept after power off, BS available during boot, RT available at runtime.\r\n");
    }
}

// ---- screeninfo and textmode -----------------------------------------------

static void cmd_screeninfo(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out = sh->st->ConOut;
    UINTN cols = 0, rows = 0;

    put(sh, L"\r\n  Text screen    : ");
    if (out->Mode && out->QueryMode(out, (UINTN)out->Mode->Mode, &cols, &rows) == EFI_SUCCESS) {
        put_num(sh, cols); put(sh, L" columns x "); put_num(sh, rows); put(sh, L" rows");
        put(sh, L"  (mode "); put_num(sh, (UINT64)out->Mode->Mode); put(sh, L" of "); put_num(sh, (UINT64)out->Mode->MaxMode); put(sh, L")");
    } else {
        put(sh, L"unknown");
    }

    EFI_GUID gg = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = 0;
    put(sh, L"\r\n  Graphics       : ");
    if (sh->st->BootServices->LocateProtocol(&gg, 0, (void **)&gop) != EFI_SUCCESS || !gop || !gop->Mode || !gop->Mode->Info) {
        put(sh, L"not available\r\n");
        return;
    }
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info = gop->Mode->Info;
    put_num(sh, info->HorizontalResolution); put(sh, L" x "); put_num(sh, info->VerticalResolution);
    put(sh, L" pixels  (mode "); put_num(sh, gop->Mode->Mode); put(sh, L" of "); put_num(sh, gop->Mode->MaxMode); put(sh, L")");
    put(sh, L"\r\n  Pixel format   : ");
    switch (info->PixelFormat) {
        case PixelRedGreenBlueReserved8BitPerColor: put(sh, L"32-bit, red-green-blue"); break;
        case PixelBlueGreenRedReserved8BitPerColor: put(sh, L"32-bit, blue-green-red"); break;
        case PixelBitMask:                          put(sh, L"custom bit masks"); break;
        case PixelBltOnly:                          put(sh, L"no direct frame buffer (blit only)"); break;
        default:                                    put(sh, L"unknown"); break;
    }
    put(sh, L"\r\n  Frame buffer   : ");
    if (info->PixelFormat == PixelBltOnly || gop->Mode->FrameBufferBase == 0) {
        put(sh, L"none");
    } else {
        put_hex_addr(sh, gop->Mode->FrameBufferBase);
        put(sh, L", "); put_size(sh, gop->Mode->FrameBufferSize);
    }
    put(sh, L"\r\n");
}

static void cmd_textmode(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out = sh->st->ConOut;
    UINTN cols, rows;

    if (!out->Mode) { put_err(sh, L"\r\n[X] The firmware does not report its text modes.\r\n"); return; }

    if (argc == 1) {
        put(sh, L"\r\nText modes (textmode [number] switches):\r\n");
        for (INT32 m = 0; m < out->Mode->MaxMode; m++) {
            put(sh, L"  ");
            put_num(sh, (UINT64)m);
            put(sh, L": ");
            if (out->QueryMode(out, (UINTN)m, &cols, &rows) == EFI_SUCCESS) {
                put_num(sh, cols); put(sh, L" x "); put_num(sh, rows);
            } else {
                put(sh, L"(not supported here)");
            }
            if (m == out->Mode->Mode) put(sh, L"   <- current");
            put(sh, L"\r\n");
        }
        return;
    }

    UINT64 want;
    if (!parse_u64(argv[1], &want) || want >= (UINT64)out->Mode->MaxMode || out->QueryMode(out, (UINTN)want, &cols, &rows) != EFI_SUCCESS) {
        put_err(sh, L"\r\n[X] That is not a text mode this screen supports. Type textmode to see the list.\r\n");
        return;
    }
    if (out->SetMode(out, (UINTN)want) != EFI_SUCCESS) {
        put_err(sh, L"\r\n[X] The firmware refused to switch to that mode.\r\n");
        return;
    }
    put(sh, L"\r\nText mode ");
    put_num(sh, want); put(sh, L" is active: "); put_num(sh, cols); put(sh, L" x "); put_num(sh, rows);
    put(sh, L"\r\n");
}

// ============================================================================
// COMMAND TABLE AND MODULE HEADER
//    To add a command: write a cmd_xxx function above and add one line here.
//    `label` is what a wrong call prints as Usage. The first line of `details`
//    is the one-line summary that "help <group>" shows.
//    minArgs/maxArgs count the arguments after the command name (-1 = no limit).
// ============================================================================

static const CMD commands[] = {
    { L"systeminfo", L"systeminfo", CAT_SYSTEM,
      L"Shows the CPU, memory and firmware information.",
      cmd_systeminfo, 0, 0 },
    { L"memory",     L"memory", CAT_SYSTEM,
      L"Shows how the computer's memory is used: free, firmware, ACPI and total RAM.",
      cmd_memory, 0, 0 },
    { L"memmap",     L"memmap", CAT_SYSTEM,
      L"Lists every region of the firmware's memory map (type, address, size).",
      cmd_memmap, 0, 0 },
    { L"uptime",     L"uptime", CAT_SYSTEM,
      L"Shows how long CustomOS has been running.",
      cmd_uptime, 0, 0 },
    { L"cpuinfo",    L"cpuinfo", CAT_SYSTEM,
      L"Shows the processor's name, vendor, model and the features it supports.",
      cmd_cpuinfo, 0, 0 },
    { L"diskinfo",   L"diskinfo", CAT_SYSTEM,
      L"Shows the size, free space and label of the disk CustomOS started from.",
      cmd_diskinfo, 0, 0 },
    { L"devices",    L"devices", CAT_SYSTEM,
      L"Counts the disks, screens, network cards and other devices the firmware found.",
      cmd_devices, 0, 0 },
    { L"pci",        L"pci", CAT_SYSTEM,
      L"Lists the devices on the PCI bus with their vendor and device numbers.",
      cmd_pci, 0, 0 },
    { L"acpi",       L"acpi", CAT_SYSTEM,
      L"Lists the ACPI tables the firmware provides, with a checksum check of each.",
      cmd_acpi, 0, 0 },
    { L"smbios",     L"smbios", CAT_SYSTEM,
      L"Shows what the firmware knows about the machine: BIOS, system, board, processor, memory.",
      cmd_smbios, 0, 0 },
    { L"bootorder",  L"bootorder", CAT_SYSTEM,
      L"Shows the firmware's list of boot options, and which one started this system.",
      cmd_bootorder, 0, 0 },
    { L"efivars",    L"efivars [text]", CAT_SYSTEM,
      L"Lists the firmware's stored variables with size and flags. Give some text to filter by name.",
      cmd_efivars, 0, 1 },
    { L"screeninfo", L"screeninfo", CAT_SYSTEM,
      L"Shows the text screen size and the graphics mode (resolution, frame buffer).",
      cmd_screeninfo, 0, 0 },
    { L"textmode",   L"textmode [number]", CAT_SYSTEM,
      L"Lists the text screen sizes the firmware offers. textmode 1 switches to mode 1.",
      cmd_textmode, 0, 1 },
    // ---- Tools ----
};

// module.ld defines these two symbols at the first and last byte of the image.
extern char __module_base[];
extern char __module_end[];

// Must be the very first thing in the file: the core reads it before loading.
__attribute__((section(".modhdr"), used))
const MODULE_HEADER module_header = {
    MODULE_MAGIC, MODULE_ABI, sizeof(CMD), sizeof(SHELL),
    __module_base, __module_end,
    L"system", OS_VERSION,
    commands, sizeof(commands) / sizeof(commands[0]), 0
};
