/*
 * core64.c
 *
 * 64-bit Long Mode UEFI Boot Services & Protocol Thunk Core for EfiThunk32to64.
 * Exposes a spec-compliant 64-bit UEFI 2.70 environment (EFI_SYSTEM_TABLE_64,
 * EFI_BOOT_SERVICES_64, wrapped 32->64 protocols, PE32+ image loader, NVRAM
 * snapshot sync into rt64, and dynamic Bay Trail PMIC ACPI _HRV fixups) on top
 * of a 32-bit IA32 UEFI firmware.
 */

#include <stdarg.h>
#include "../include/efi64_types.h"

extern uint32_t thunk_call32_asm(THUNK_CONTEXT *ctx);
extern const uint64_t exc64_isr_table[32];
extern const uint8_t  irq64_stub0[];
extern const uint8_t  irq64_stub1[];

typedef EFI_STATUS (*RT64_INIT_FN)(RT64_SHARED_DATA *data);
typedef EFI_STATUS (*EFI_IMAGE_ENTRY_POINT_64)(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE_64 *SystemTable);

/* =========================================================================
 * Well-Known UEFI Protocol & Configuration Table GUIDs
 * ========================================================================= */
static const EFI_GUID gGuidLoadedImage =
    { 0x5b1b31a1, 0x9562, 0x11d2, { 0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static const EFI_GUID gGuidLoadedImageDevicePath =
    { 0xbc62157e, 0x3e33, 0x4fec, { 0x99, 0x20, 0x2d, 0x3b, 0x36, 0xd7, 0x50, 0xdf } };
static const EFI_GUID gGuidDevicePath =
    { 0x09576e91, 0x6d3f, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static const EFI_GUID gGuidBlockIo =
    { 0x964e5b21, 0x6459, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static const EFI_GUID gGuidDiskIo =
    { 0xce345171, 0xba0b, 0x11d2, { 0x8e, 0x4f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static const EFI_GUID gGuidSimpleFileSystem =
    { 0x964e5b22, 0x6459, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static const EFI_GUID gGuidGraphicsOutput =
    { 0x9042a9de, 0x23dc, 0x4a38, { 0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a } };
static const EFI_GUID gGuidSimpleTextIn =
    { 0x387477c1, 0x69c7, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static const EFI_GUID gGuidSimpleTextInEx =
    { 0xdd9e7534, 0x7762, 0x4698, { 0x8c, 0x14, 0xf5, 0x85, 0x17, 0xa6, 0x25, 0xaa } };
static const EFI_GUID gGuidSimpleTextOut =
    { 0x387477c2, 0x69c7, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static const EFI_GUID gGuidDriverBinding =
    { 0x18a031ab, 0xb443, 0x4d1a, { 0xa5, 0xc0, 0x0c, 0x09, 0x26, 0x1e, 0x9f, 0x71 } };
static const EFI_GUID gGuidEdidActive =
    { 0xbd8c1056, 0x9f36, 0x44ec, { 0x92, 0xa8, 0xa6, 0x33, 0x7f, 0x81, 0x79, 0x86 } };

typedef struct _EFI_DRIVER_BINDING_PROTOCOL_64 EFI_DRIVER_BINDING_PROTOCOL_64;
struct _EFI_DRIVER_BINDING_PROTOCOL_64 {
    EFI_STATUS (*Supported)(EFI_DRIVER_BINDING_PROTOCOL_64 *This, EFI_HANDLE ControllerHandle, EFI_DEVICE_PATH_PROTOCOL *RemainingDevicePath);
    EFI_STATUS (*Start)(EFI_DRIVER_BINDING_PROTOCOL_64 *This, EFI_HANDLE ControllerHandle, EFI_DEVICE_PATH_PROTOCOL *RemainingDevicePath);
    EFI_STATUS (*Stop)(EFI_DRIVER_BINDING_PROTOCOL_64 *This, EFI_HANDLE ControllerHandle, UINTN NumberOfChildren, EFI_HANDLE *ChildHandleBuffer);
    uint32_t   Version;
    uint32_t   Pad;
    EFI_HANDLE ImageHandle;
    EFI_HANDLE DriverBindingHandle;
};

typedef struct {
    uint32_t SizeOfEdid;
    uint32_t Edid32;
} EFI_EDID_ACTIVE_PROTOCOL_32;

typedef struct {
    uint32_t SizeOfEdid;
    uint32_t Pad;
    uint8_t *Edid;
} EFI_EDID_ACTIVE_PROTOCOL_64;

static const EFI_GUID gGuidAcpi20Table =
    { 0x8868e871, 0xe4f1, 0x11d3, { 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81 } };
static const EFI_GUID gGuidAcpi10Table =
    { 0xeb9d2d30, 0x2d88, 0x11d3, { 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
static const EFI_GUID gGuidMemoryAttributesTable =
    { 0xdcfa911d, 0x26eb, 0x469f, { 0xa2, 0x20, 0x38, 0xb7, 0xdc, 0x46, 0x12, 0x20 } };
static const EFI_GUID gGuidPropertiesTable =
    { 0x880aaca3, 0x4adc, 0x4a04, { 0x90, 0x79, 0xb7, 0x47, 0x34, 0x08, 0x25, 0xe5 } };

static const EFI_GUID gGuidEventExitBootServices =
    { 0x27abf055, 0xb1b8, 0x4c26, { 0x80, 0x48, 0x74, 0x8f, 0x37, 0xba, 0xa2, 0xdf } };
static const EFI_GUID gGuidEventVirtualAddressChange =
    { 0x13fa7698, 0xc831, 0x49c7, { 0x87, 0xea, 0x8f, 0x43, 0xfc, 0xc2, 0x51, 0x96 } };

/* =========================================================================
 * Low (< 2 GiB) Scratch Workspace for Safe 64->32 Pointer Passing
 * (Never pass stack addresses to 32-bit UEFI because winload.efi may invoke
 *  Boot Services while RSP points to a high 0xFFFF... virtual stack!)
 * ========================================================================= */
#define BOUNCE_BUF_BYTES (256U * 1024U)

typedef struct {
    EFI_PHYSICAL_ADDRESS Phys64;
    uint64_t             U64_A;
    uint64_t             U64_B;
    uint32_t             U32_A;
    uint32_t             U32_B;
    uint32_t             U32_C;
    uint32_t             U32_D;
    uint32_t             Ptr32_A;
    uint32_t             Ptr32_B;
    uint32_t             Handle32;
    uint32_t             DescVer32;
    EFI_GUID             GuidA;
    EFI_GUID             GuidB;
    EFI_INPUT_KEY        InputKey;
    EFI_KEY_DATA         KeyData;
    uint8_t              KeyToggle;
    uint8_t              Pad[3];
    uint32_t             EventArr32[64];
    uint8_t              DpBuf[4096];
    CHAR16               StrBuf[2048];
    uint8_t              Bounce[BOUNCE_BUF_BYTES];
} THUNK_LOW_SCRATCH;

/* Runtime-resident System Table block (allocated in EfiRuntimeServicesData) */
#define MAX_CFG_TABLES 64
typedef struct {
    EFI_SYSTEM_TABLE_64        ST64;
    CHAR16                     VendorStr[64];
    EFI_CONFIGURATION_TABLE_64 CfgTables[MAX_CFG_TABLES];
} RUNTIME_ST64_BLOCK;

static THUNK_CONTEXT        *gCtx = NULL;
static EFI_SYSTEM_TABLE_32  *gST32 = NULL;
static EFI_BOOT_SERVICES_32 *gBS32 = NULL;
static EFI_RUNTIME_SERVICES_32 *gRT32 = NULL;
static RT64_SHARED_DATA     *gRtData = NULL;
static RUNTIME_ST64_BLOCK   *gRtStBlock = NULL;
static EFI_SYSTEM_TABLE_64  *gST64 = NULL;
static THUNK_LOW_SCRATCH    *gScratch = NULL;
static EFI_BOOT_SERVICES_64  gBS64;

/* =========================================================================
 * Low-Level Utilities & Port 0xE9 Debug Tracing
 * ========================================================================= */
static inline void outb64(uint16_t port, uint8_t val) {
    __asm__ volatile ("outb %0, %1" :: "a"(val), "Nd"(port));
}

static void c64_memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
}

static void c64_memset(void *dst, uint8_t v, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) d[i] = v;
}

static int guid_eq(const EFI_GUID *a, const EFI_GUID *b) {
    if (!a || !b) return 0;
    const uint64_t *pa = (const uint64_t *)a;
    const uint64_t *pb = (const uint64_t *)b;
    return (pa[0] == pb[0]) && (pa[1] == pb[1]);
}

static size_t str16_len(const CHAR16 *s) {
    size_t n = 0;
    if (!s) return 0;
    while (s[n] != 0) n++;
    return n;
}

static void dbg_putc(char c) {
    if (gCtx && gCtx->DebugPortE9Present) {
        outb64(0xE9, (uint8_t)c);
    }
}

static void dbg_puts(const char *s) {
    if (!gCtx || !gCtx->DebugPortE9Present) return;
    while (*s) outb64(0xE9, (uint8_t)*s++);
}

static void dbg_hex64(uint64_t v) {
    if (!gCtx || !gCtx->DebugPortE9Present) return;
    const char *hx = "0123456789ABCDEF";
    dbg_puts("0x");
    int started = 0;
    for (int i = 60; i >= 0; i -= 4) {
        uint8_t nib = (uint8_t)((v >> i) & 0xFU);
        if (nib != 0 || started || i == 0) {
            outb64(0xE9, (uint8_t)hx[nib]);
            started = 1;
        }
    }
}

static void dbg_hex_fixed(uint64_t v, int nibbles) {
    if (!gCtx || !gCtx->DebugPortE9Present) return;
    const char *hx = "0123456789ABCDEF";
    for (int i = (nibbles - 1) * 4; i >= 0; i -= 4) {
        outb64(0xE9, (uint8_t)hx[(v >> i) & 0xFU]);
    }
}

static void dbg_guid(const EFI_GUID *g) {
    if (!g || !gCtx || !gCtx->DebugPortE9Present) return;
    dbg_putc('{');
    dbg_hex_fixed(g->Data1, 8); dbg_putc('-');
    dbg_hex_fixed(g->Data2, 4); dbg_putc('-');
    dbg_hex_fixed(g->Data3, 4); dbg_putc('-');
    dbg_hex_fixed(g->Data4[0], 2); dbg_hex_fixed(g->Data4[1], 2); dbg_putc('-');
    for (int i = 2; i < 8; i++) dbg_hex_fixed(g->Data4[i], 2);
    dbg_putc('}');
}

static void dbg_str16(const CHAR16 *s) {
    if (!s || !gCtx || !gCtx->DebugPortE9Present) return;
    while (*s) {
        CHAR16 c = *s++;
        outb64(0xE9, (c < 0x80) ? (uint8_t)c : '?');
    }
}

/* =========================================================================
 * 64-Bit Debug IDT Setup & Exception Handler
 * ========================================================================= */
#pragma pack(push, 1)
typedef struct {
    uint16_t OffsetLow;
    uint16_t Selector;
    uint8_t  Ist;
    uint8_t  TypeAttr;
    uint16_t OffsetMid;
    uint32_t OffsetHigh;
    uint32_t Zero;
} IDT_ENTRY64;

typedef struct {
    uint16_t OffsetLow;
    uint16_t Selector;
    uint8_t  Zero;
    uint8_t  TypeAttr;
    uint16_t OffsetHigh;
} IDT_ENTRY32;
#pragma pack(pop)

static IDT_ENTRY64 gIdt64[256] __attribute__((aligned(16)));

void exc64_handler_c(uint64_t *frame) {
    uint64_t cr2 = 0, cr3 = 0;
    __asm__ volatile ("movq %%cr2, %0" : "=r"(cr2));
    __asm__ volatile ("movq %%cr3, %0" : "=r"(cr3));
    dbg_puts("\r\n!!! [EfiThunk32to64] X64 CPU EXCEPTION vec=");
    dbg_hex64(frame[5]);
    dbg_puts(" err="); dbg_hex64(frame[6]);
    dbg_puts(" RIP="); dbg_hex64(frame[7]);
    dbg_puts(" CS=");  dbg_hex64(frame[8]);
    dbg_puts(" RSP="); dbg_hex64(frame[10]);
    dbg_puts(" CR2="); dbg_hex64(cr2);
    dbg_puts(" CR3="); dbg_hex64(cr3);
    dbg_puts(" !!!\r\n");
    for (;;) { __asm__ volatile ("cli; hlt"); }
}

void irq64_handler_c(uint64_t vec) {
    if (!gCtx || vec < 32 || vec >= 256) return;
    if (gCtx->ExitBootServicesDone) {
        if (vec >= 0x20 && vec < 0x30) {
            if (vec >= 0x28) outb64(0xA0, 0x20);
            outb64(0x20, 0x20);
        }
        return;
    }
    if ((vec * sizeof(IDT_ENTRY32) + 7) > gCtx->Fw32Idtr.Limit || !gCtx->Fw32Idtr.Base) {
        return;
    }
    const IDT_ENTRY32 *idt32 = (const IDT_ENTRY32 *)(uintptr_t)gCtx->Fw32Idtr.Base;
    if (!(idt32[vec].TypeAttr & 0x80U)) return;

    uint32_t isr32 = ((uint32_t)idt32[vec].OffsetHigh << 16) | (uint32_t)idt32[vec].OffsetLow;
    if (!isr32) return;

    /* Preserve any in-flight Call32 mailbox fields across asynchronous IRQ */
    uint32_t saved_fn    = gCtx->Call32TargetFn;
    uint32_t saved_argc  = gCtx->Call32ArgCount;
    uint32_t saved_ret   = gCtx->Call32RetVal;
    uint32_t saved_nosti = gCtx->Call32NoSti;

    gCtx->Call32TargetFn = isr32;
    gCtx->Call32ArgCount = 0;
    gCtx->Call32NoSti    = 2; /* Simulated 32-bit interrupt frame -> iretl */
    (void)thunk_call32_asm(gCtx);

    gCtx->Call32TargetFn = saved_fn;
    gCtx->Call32ArgCount = saved_argc;
    gCtx->Call32RetVal   = saved_ret;
    gCtx->Call32NoSti    = saved_nosti;
}

static void set_idt64_gate(int vec, uint64_t isr) {
    gIdt64[vec].OffsetLow  = (uint16_t)(isr & 0xFFFFULL);
    gIdt64[vec].Selector   = 0x18; /* Cs64Selector */
    gIdt64[vec].Ist        = 0;
    gIdt64[vec].TypeAttr   = 0x8E; /* Present, DPL=0, 64-bit Interrupt Gate */
    gIdt64[vec].OffsetMid  = (uint16_t)((isr >> 16) & 0xFFFFULL);
    gIdt64[vec].OffsetHigh = (uint32_t)(isr >> 32);
    gIdt64[vec].Zero       = 0;
}

static void init_debug_idt64(void) {
    c64_memset(gIdt64, 0, sizeof(gIdt64));
    for (int i = 0; i < 32; i++) {
        set_idt64_gate(i, exc64_isr_table[i]);
    }
    uint64_t base_stub = (uint64_t)(uintptr_t)irq64_stub0;
    uint64_t stride    = (uint64_t)(uintptr_t)irq64_stub1 - base_stub;
    for (int v = 32; v < 256; v++) {
        set_idt64_gate(v, base_stub + (uint64_t)(v - 32) * stride);
    }
    DESCRIPTOR_PTR64 idtr;
    idtr.Limit = (uint16_t)(sizeof(gIdt64) - 1);
    idtr.Base  = (uint64_t)(uintptr_t)gIdt64;
    __asm__ volatile ("lidt %0" :: "m"(idtr));
}

/* =========================================================================
 * 64 -> 32 Firmware Call Helper
 * ========================================================================= */
static uint32_t call32(uint32_t fn32, uint32_t argc, ...) {
    if (!fn32 || !gCtx || gCtx->ExitBootServicesDone) {
        return EFI_ERR32(EFI_UNSUPPORTED_CODE);
    }
    uint64_t rflags = 0;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(rflags) :: "memory");
    gCtx->Call32TargetFn = fn32;
    gCtx->Call32ArgCount = argc;
    va_list ap;
    va_start(ap, argc);
    for (uint32_t i = 0; i < argc && i < 16; i++) {
        gCtx->Call32Args[i] = va_arg(ap, uint32_t);
    }
    va_end(ap);
    uint32_t ret = thunk_call32_asm(gCtx);
    if (rflags & 0x200ULL) {
        __asm__ volatile ("sti" ::: "memory");
    }
    return ret;
}

/* Allocate < 2 GiB pool memory from 32-bit firmware for thunk internal wrappers */
static void *alloc_low_pool(uint32_t size) {
    uint32_t alloc_sz = (size < 16) ? 16 : size;
    gScratch->Ptr32_A = 0;
    uint32_t st = call32(gBS32->AllocatePool, 3, EfiBootServicesData, alloc_sz, (uint32_t)(uintptr_t)&gScratch->Ptr32_A);
    if (st != 0 || gScratch->Ptr32_A == 0) return NULL;
    void *p = (void *)(uintptr_t)gScratch->Ptr32_A;
    c64_memset(p, 0, alloc_sz);
    return p;
}

static uint32_t alloc_low_pages(int mem_type, uint32_t pages) {
    /* Stored in core64 .bss (< 2 GiB), so valid even before gScratch is allocated */
    static EFI_PHYSICAL_ADDRESS sLowPhys64;
    sLowPhys64 = 0x7FFFFFFFULL;
    uint32_t st = call32(gBS32->AllocatePages, 4, AllocateMaxAddress, mem_type, pages, (uint32_t)(uintptr_t)&sLowPhys64);
    if (st != 0) {
        sLowPhys64 = 0xFFFFFFFFULL;
        st = call32(gBS32->AllocatePages, 4, AllocateMaxAddress, mem_type, pages, (uint32_t)(uintptr_t)&sLowPhys64);
    }
    if (st != 0) return 0;
    void *p = (void *)(uintptr_t)sLowPhys64;
    c64_memset(p, 0, (size_t)pages * 4096ULL);
    return (uint32_t)sLowPhys64;
}

static void con64_print(const CHAR16 *msg) {
    if (gST64 && gST64->ConOut && gST64->ConOut->OutputString) {
        gST64->ConOut->OutputString(gST64->ConOut, (CHAR16 *)msg);
    }
}

/* =========================================================================
 * 64-Bit Custom Protocol Database & 32->64 Wrapper Cache
 * ========================================================================= */
#define MAX_PROTO64_ENTRIES 256
typedef struct {
    int        InUse;
    EFI_HANDLE Handle;
    EFI_GUID   Guid;
    void      *Interface64;
} PROTO64_ENTRY;

static PROTO64_ENTRY gProtoDb[MAX_PROTO64_ENTRIES];
static uint64_t      gSyntheticHandleSeq = 0x64000000ULL;

#define MAX_DRIVER_CLAIMS64 128
typedef struct {
    int        InUse;
    EFI_HANDLE Handle;
    EFI_GUID   Guid;
    EFI_HANDLE AgentHandle;
    EFI_HANDLE ControllerHandle;
} DRIVER_CLAIM64;

static DRIVER_CLAIM64 gDriverClaims[MAX_DRIVER_CLAIMS64];

static int c64_memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (size_t i = 0; i < n; i++) {
        if (pa[i] != pb[i]) return (pa[i] < pb[i]) ? -1 : 1;
    }
    return 0;
}

#define MAX_WRAP_CACHE 256
typedef struct {
    uint32_t Iface32;
    EFI_GUID Guid;
    void    *Iface64;
} WRAP_CACHE_ENTRY;

static WRAP_CACHE_ENTRY gWrapCache[MAX_WRAP_CACHE];
static uint32_t         gWrapCacheCount = 0;

static void *find_wrap_cache(const EFI_GUID *guid, uint32_t iface32) {
    for (uint32_t i = 0; i < gWrapCacheCount; i++) {
        if (gWrapCache[i].Iface32 == iface32 && guid_eq(&gWrapCache[i].Guid, guid)) {
            return gWrapCache[i].Iface64;
        }
    }
    return NULL;
}

static void add_wrap_cache(const EFI_GUID *guid, uint32_t iface32, void *iface64) {
    if (gWrapCacheCount < MAX_WRAP_CACHE) {
        gWrapCache[gWrapCacheCount].Iface32 = iface32;
        gWrapCache[gWrapCacheCount].Guid    = *guid;
        gWrapCache[gWrapCacheCount].Iface64 = iface64;
        gWrapCacheCount++;
    }
}

static PROTO64_ENTRY *db_find_proto(EFI_HANDLE h, const EFI_GUID *g) {
    for (int i = 0; i < MAX_PROTO64_ENTRIES; i++) {
        if (gProtoDb[i].InUse && gProtoDb[i].Handle == h && guid_eq(&gProtoDb[i].Guid, g)) {
            return &gProtoDb[i];
        }
    }
    return NULL;
}

static EFI_STATUS db_install_proto(EFI_HANDLE *h_io, const EFI_GUID *g, void *iface) {
    if (!h_io || !g) return EFI_INVALID_PARAMETER;
    if (*h_io == NULL) {
        gSyntheticHandleSeq += 0x10ULL;
        *h_io = (EFI_HANDLE)(uintptr_t)gSyntheticHandleSeq;
    }
    PROTO64_ENTRY *existing = db_find_proto(*h_io, g);
    if (existing) {
        existing->Interface64 = iface;
        return EFI_SUCCESS;
    }
    for (int i = 0; i < MAX_PROTO64_ENTRIES; i++) {
        if (!gProtoDb[i].InUse) {
            gProtoDb[i].InUse       = 1;
            gProtoDb[i].Handle      = *h_io;
            gProtoDb[i].Guid        = *g;
            gProtoDb[i].Interface64 = iface;
            return EFI_SUCCESS;
        }
    }
    return EFI_OUT_OF_RESOURCES;
}

/* =========================================================================
 * Protocol Wrapper 1: SimpleTextInput & SimpleTextInputEx
 * ========================================================================= */
typedef struct {
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL_64 Proto64;
    uint32_t                          Iface32;
} WRAP_TEXT_IN;

static EFI_STATUS tin64_reset(EFI_SIMPLE_TEXT_INPUT_PROTOCOL_64 *This, BOOLEAN Ext) {
    WRAP_TEXT_IN *w = (WRAP_TEXT_IN *)This;
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_INPUT_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    return status_32_to_64(call32(p32->Reset, 2, w->Iface32, (uint32_t)Ext));
}

static EFI_STATUS tin64_read_key(EFI_SIMPLE_TEXT_INPUT_PROTOCOL_64 *This, EFI_INPUT_KEY *Key) {
    if (!Key) return EFI_INVALID_PARAMETER;
    WRAP_TEXT_IN *w = (WRAP_TEXT_IN *)This;
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_INPUT_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    c64_memset(&gScratch->InputKey, 0, sizeof(EFI_INPUT_KEY));
    uint32_t st = call32(p32->ReadKeyStroke, 2, w->Iface32, (uint32_t)(uintptr_t)&gScratch->InputKey);
    if (st == 0) *Key = gScratch->InputKey;
    return status_32_to_64(st);
}

static EFI_SIMPLE_TEXT_INPUT_PROTOCOL_64 *wrap_text_in(uint32_t iface32) {
    if (!iface32) return NULL;
    void *cached = find_wrap_cache(&gGuidSimpleTextIn, iface32);
    if (cached) return (EFI_SIMPLE_TEXT_INPUT_PROTOCOL_64 *)cached;
    WRAP_TEXT_IN *w = (WRAP_TEXT_IN *)alloc_low_pool(sizeof(WRAP_TEXT_IN));
    if (!w) return NULL;
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_INPUT_PROTOCOL_32 *)(uintptr_t)iface32;
    w->Iface32               = iface32;
    w->Proto64.Reset         = tin64_reset;
    w->Proto64.ReadKeyStroke = tin64_read_key;
    w->Proto64.WaitForKey    = (EFI_EVENT)(uintptr_t)p32->WaitForKey;
    add_wrap_cache(&gGuidSimpleTextIn, iface32, &w->Proto64);
    return &w->Proto64;
}

typedef struct {
    EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_64 Proto64;
    uint32_t                             Iface32;
} WRAP_TEXT_IN_EX;

static EFI_STATUS tinex64_reset(EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_64 *This, BOOLEAN Ext) {
    WRAP_TEXT_IN_EX *w = (WRAP_TEXT_IN_EX *)This;
    EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    return status_32_to_64(call32(p32->Reset, 2, w->Iface32, (uint32_t)Ext));
}

static EFI_STATUS tinex64_read_key(EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_64 *This, EFI_KEY_DATA *KeyData) {
    if (!KeyData) return EFI_INVALID_PARAMETER;
    WRAP_TEXT_IN_EX *w = (WRAP_TEXT_IN_EX *)This;
    EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    c64_memset(&gScratch->KeyData, 0, sizeof(EFI_KEY_DATA));
    uint32_t st = call32(p32->ReadKeyStrokeEx, 2, w->Iface32, (uint32_t)(uintptr_t)&gScratch->KeyData);
    if (st == 0) *KeyData = gScratch->KeyData;
    return status_32_to_64(st);
}

static EFI_STATUS tinex64_set_state(EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_64 *This, uint8_t *Toggle) {
    if (!Toggle) return EFI_INVALID_PARAMETER;
    WRAP_TEXT_IN_EX *w = (WRAP_TEXT_IN_EX *)This;
    EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    gScratch->KeyToggle = *Toggle;
    return status_32_to_64(call32(p32->SetState, 2, w->Iface32, (uint32_t)(uintptr_t)&gScratch->KeyToggle));
}

static EFI_STATUS tinex64_reg_notify(EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_64 *This, EFI_KEY_DATA *Kd, void *Fn, void **Handle) {
    (void)This; (void)Kd; (void)Fn;
    if (!Handle) return EFI_INVALID_PARAMETER;
    *Handle = (void *)(uintptr_t)0x1ULL;
    return EFI_SUCCESS;
}

static EFI_STATUS tinex64_unreg_notify(EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_64 *This, void *Handle) {
    (void)This; (void)Handle;
    return EFI_SUCCESS;
}

static EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_64 *wrap_text_in_ex(uint32_t iface32) {
    if (!iface32) return NULL;
    void *cached = find_wrap_cache(&gGuidSimpleTextInEx, iface32);
    if (cached) return (EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_64 *)cached;
    WRAP_TEXT_IN_EX *w = (WRAP_TEXT_IN_EX *)alloc_low_pool(sizeof(WRAP_TEXT_IN_EX));
    if (!w) return NULL;
    EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_32 *)(uintptr_t)iface32;
    w->Iface32                      = iface32;
    w->Proto64.Reset                = tinex64_reset;
    w->Proto64.ReadKeyStrokeEx      = tinex64_read_key;
    w->Proto64.WaitForKeyEx         = (EFI_EVENT)(uintptr_t)p32->WaitForKeyEx;
    w->Proto64.SetState             = tinex64_set_state;
    w->Proto64.RegisterKeyNotify    = tinex64_reg_notify;
    w->Proto64.UnregisterKeyNotify  = tinex64_unreg_notify;
    add_wrap_cache(&gGuidSimpleTextInEx, iface32, &w->Proto64);
    return &w->Proto64;
}

/* =========================================================================
 * Protocol Wrapper 2: SimpleTextOutput
 * ========================================================================= */
typedef struct {
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 Proto64;
    uint32_t                           Iface32;
} WRAP_TEXT_OUT;

static uint32_t stage_str16_low(const CHAR16 *s) {
    if (!s) return 0;
    if ((uintptr_t)s < 0x7FFF0000ULL) return (uint32_t)(uintptr_t)s;
    size_t len = str16_len(s);
    if (len >= 2047) len = 2047;
    c64_memcpy(gScratch->StrBuf, s, len * sizeof(CHAR16));
    gScratch->StrBuf[len] = 0;
    return (uint32_t)(uintptr_t)gScratch->StrBuf;
}

static EFI_STATUS tout64_reset(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, BOOLEAN Ext) {
    WRAP_TEXT_OUT *w = (WRAP_TEXT_OUT *)This;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    return status_32_to_64(call32(p32->Reset, 2, w->Iface32, (uint32_t)Ext));
}

static EFI_STATUS tout64_output_string(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, CHAR16 *Str) {
    if (!Str) return EFI_INVALID_PARAMETER;
    WRAP_TEXT_OUT *w = (WRAP_TEXT_OUT *)This;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    return status_32_to_64(call32(p32->OutputString, 2, w->Iface32, stage_str16_low(Str)));
}

static EFI_STATUS tout64_test_string(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, CHAR16 *Str) {
    if (!Str) return EFI_INVALID_PARAMETER;
    WRAP_TEXT_OUT *w = (WRAP_TEXT_OUT *)This;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    return status_32_to_64(call32(p32->TestString, 2, w->Iface32, stage_str16_low(Str)));
}

static EFI_STATUS tout64_query_mode(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, UINTN ModeNum, UINTN *Cols, UINTN *Rows) {
    WRAP_TEXT_OUT *w = (WRAP_TEXT_OUT *)This;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    gScratch->U32_A = 0;
    gScratch->U32_B = 0;
    uint32_t st = call32(p32->QueryMode, 4, w->Iface32, (uint32_t)ModeNum,
                         (uint32_t)(uintptr_t)&gScratch->U32_A,
                         (uint32_t)(uintptr_t)&gScratch->U32_B);
    if (st == 0) {
        if (Cols) *Cols = gScratch->U32_A;
        if (Rows) *Rows = gScratch->U32_B;
    }
    return status_32_to_64(st);
}

static EFI_STATUS tout64_set_mode(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, UINTN ModeNum) {
    WRAP_TEXT_OUT *w = (WRAP_TEXT_OUT *)This;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    return status_32_to_64(call32(p32->SetMode, 2, w->Iface32, (uint32_t)ModeNum));
}

static EFI_STATUS tout64_set_attr(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, UINTN Attr) {
    WRAP_TEXT_OUT *w = (WRAP_TEXT_OUT *)This;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    return status_32_to_64(call32(p32->SetAttribute, 2, w->Iface32, (uint32_t)Attr));
}

static EFI_STATUS tout64_clear(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This) {
    WRAP_TEXT_OUT *w = (WRAP_TEXT_OUT *)This;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    return status_32_to_64(call32(p32->ClearScreen, 1, w->Iface32));
}

static EFI_STATUS tout64_set_cursor(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, UINTN Col, UINTN Row) {
    WRAP_TEXT_OUT *w = (WRAP_TEXT_OUT *)This;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    return status_32_to_64(call32(p32->SetCursorPosition, 3, w->Iface32, (uint32_t)Col, (uint32_t)Row));
}

static EFI_STATUS tout64_enable_cursor(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, BOOLEAN Vis) {
    WRAP_TEXT_OUT *w = (WRAP_TEXT_OUT *)This;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    return status_32_to_64(call32(p32->EnableCursor, 2, w->Iface32, (uint32_t)Vis));
}

static EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *wrap_text_out(uint32_t iface32) {
    if (!iface32) return NULL;
    void *cached = find_wrap_cache(&gGuidSimpleTextOut, iface32);
    if (cached) return (EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *)cached;
    WRAP_TEXT_OUT *w = (WRAP_TEXT_OUT *)alloc_low_pool(sizeof(WRAP_TEXT_OUT));
    if (!w) return NULL;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *p32 = (EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *)(uintptr_t)iface32;
    w->Iface32                   = iface32;
    w->Proto64.Reset             = tout64_reset;
    w->Proto64.OutputString      = tout64_output_string;
    w->Proto64.TestString        = tout64_test_string;
    w->Proto64.QueryMode         = tout64_query_mode;
    w->Proto64.SetMode           = tout64_set_mode;
    w->Proto64.SetAttribute      = tout64_set_attr;
    w->Proto64.ClearScreen       = tout64_clear;
    w->Proto64.SetCursorPosition = tout64_set_cursor;
    w->Proto64.EnableCursor      = tout64_enable_cursor;
    w->Proto64.Mode              = (SIMPLE_TEXT_OUTPUT_MODE *)(uintptr_t)p32->Mode;
    add_wrap_cache(&gGuidSimpleTextOut, iface32, &w->Proto64);
    return &w->Proto64;
}

/* =========================================================================
 * Protocol Wrapper 3: GraphicsOutput (GOP)
 * ========================================================================= */
typedef struct {
    EFI_GRAPHICS_OUTPUT_PROTOCOL_64      Proto64;
    EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE_64 Mode64;
    uint32_t                             Iface32;
} WRAP_GOP;

static void sync_gop_mode(WRAP_GOP *w) {
    EFI_GRAPHICS_OUTPUT_PROTOCOL_32 *p32 = (EFI_GRAPHICS_OUTPUT_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    if (!p32->Mode) return;
    EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE_32 *m32 = (EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE_32 *)(uintptr_t)p32->Mode;
    w->Mode64.MaxMode         = m32->MaxMode;
    w->Mode64.Mode            = m32->Mode;
    w->Mode64.Info            = (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *)(uintptr_t)m32->Info;
    w->Mode64.SizeOfInfo      = (UINTN)m32->SizeOfInfo;
    w->Mode64.FrameBufferBase = m32->FrameBufferBase;
    w->Mode64.FrameBufferSize = (UINTN)m32->FrameBufferSize;
}

static EFI_STATUS gop64_query_mode(
    EFI_GRAPHICS_OUTPUT_PROTOCOL_64       *This,
    uint32_t                               ModeNumber,
    UINTN                                 *SizeOfInfo,
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **Info
) {
    if (!SizeOfInfo || !Info) return EFI_INVALID_PARAMETER;
    WRAP_GOP *w = (WRAP_GOP *)This;
    EFI_GRAPHICS_OUTPUT_PROTOCOL_32 *p32 = (EFI_GRAPHICS_OUTPUT_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    gScratch->U32_A   = 0;
    gScratch->Ptr32_A = 0;
    uint32_t st = call32(p32->QueryMode, 4, w->Iface32, ModeNumber,
                         (uint32_t)(uintptr_t)&gScratch->U32_A,
                         (uint32_t)(uintptr_t)&gScratch->Ptr32_A);
    if (st == 0) {
        *SizeOfInfo = gScratch->U32_A;
        *Info       = (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *)(uintptr_t)gScratch->Ptr32_A;
    }
    return status_32_to_64(st);
}

static EFI_STATUS gop64_set_mode(EFI_GRAPHICS_OUTPUT_PROTOCOL_64 *This, uint32_t ModeNumber) {
    WRAP_GOP *w = (WRAP_GOP *)This;
    EFI_GRAPHICS_OUTPUT_PROTOCOL_32 *p32 = (EFI_GRAPHICS_OUTPUT_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    uint32_t st = call32(p32->SetMode, 2, w->Iface32, ModeNumber);
    sync_gop_mode(w);
    return status_32_to_64(st);
}

static EFI_STATUS gop64_blt(
    EFI_GRAPHICS_OUTPUT_PROTOCOL_64 *This,
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL   *BltBuffer,
    int                              BltOperation,
    UINTN                            SourceX,
    UINTN                            SourceY,
    UINTN                            DestinationX,
    UINTN                            DestinationY,
    UINTN                            Width,
    UINTN                            Height,
    UINTN                            Delta
) {
    WRAP_GOP *w = (WRAP_GOP *)This;
    EFI_GRAPHICS_OUTPUT_PROTOCOL_32 *p32 = (EFI_GRAPHICS_OUTPUT_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    uint32_t buf32 = 0;
    size_t blt_bytes = ((Delta != 0) ? (size_t)Delta : (size_t)Width * 4ULL) * (size_t)Height;

    if (BltBuffer) {
        if ((uintptr_t)BltBuffer + blt_bytes <= 0xFFFFFFFFULL) {
            buf32 = (uint32_t)(uintptr_t)BltBuffer;
        } else if (blt_bytes <= BOUNCE_BUF_BYTES) {
            /* BltBufferToVideo=2 uses BltBuffer as input; VideoToBltBuffer=1 as output */
            if (BltOperation != 1) {
                c64_memcpy(gScratch->Bounce, BltBuffer, blt_bytes);
            }
            buf32 = (uint32_t)(uintptr_t)gScratch->Bounce;
        } else {
            return EFI_OUT_OF_RESOURCES;
        }
    }

    uint32_t st = call32(p32->Blt, 10, w->Iface32, buf32, (uint32_t)BltOperation,
                         (uint32_t)SourceX, (uint32_t)SourceY,
                         (uint32_t)DestinationX, (uint32_t)DestinationY,
                         (uint32_t)Width, (uint32_t)Height, (uint32_t)Delta);

    if (st == 0 && BltBuffer && buf32 == (uint32_t)(uintptr_t)gScratch->Bounce && BltOperation == 1) {
        c64_memcpy(BltBuffer, gScratch->Bounce, blt_bytes);
    }
    return status_32_to_64(st);
}

static EFI_GRAPHICS_OUTPUT_PROTOCOL_64 *wrap_gop(uint32_t iface32) {
    if (!iface32) return NULL;
    void *cached = find_wrap_cache(&gGuidGraphicsOutput, iface32);
    if (cached) {
        sync_gop_mode((WRAP_GOP *)cached);
        return (EFI_GRAPHICS_OUTPUT_PROTOCOL_64 *)cached;
    }
    WRAP_GOP *w = (WRAP_GOP *)alloc_low_pool(sizeof(WRAP_GOP));
    if (!w) return NULL;
    w->Iface32           = iface32;
    w->Proto64.QueryMode = gop64_query_mode;
    w->Proto64.SetMode   = gop64_set_mode;
    w->Proto64.Blt       = gop64_blt;
    w->Proto64.Mode      = &w->Mode64;
    sync_gop_mode(w);
    add_wrap_cache(&gGuidGraphicsOutput, iface32, &w->Proto64);
    return &w->Proto64;
}

/* =========================================================================
 * Protocol Wrapper 4: BlockIo & DiskIo (with > 4 GiB / virtual bounce loop)
 * ========================================================================= */
typedef struct {
    EFI_BLOCK_IO_PROTOCOL_64 Proto64;
    uint32_t                 Iface32;
} WRAP_BLOCK_IO;

static EFI_STATUS blk64_reset(EFI_BLOCK_IO_PROTOCOL_64 *This, BOOLEAN Ext) {
    WRAP_BLOCK_IO *w = (WRAP_BLOCK_IO *)This;
    EFI_BLOCK_IO_PROTOCOL_32 *p32 = (EFI_BLOCK_IO_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    return status_32_to_64(call32(p32->Reset, 2, w->Iface32, (uint32_t)Ext));
}

static EFI_STATUS blk64_rw(EFI_BLOCK_IO_PROTOCOL_64 *This, uint32_t MediaId, EFI_LBA Lba, UINTN BufferSize, void *Buffer, int is_write) {
    if (BufferSize == 0) return EFI_SUCCESS;
    if (!Buffer) return EFI_INVALID_PARAMETER;
    WRAP_BLOCK_IO *w = (WRAP_BLOCK_IO *)This;
    EFI_BLOCK_IO_PROTOCOL_32 *p32 = (EFI_BLOCK_IO_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    uint32_t fn32 = is_write ? p32->WriteBlocks : p32->ReadBlocks;
    uint32_t bsz  = (This->Media && This->Media->BlockSize) ? This->Media->BlockSize : 512U;

    /* Fast direct path when buffer resides < 2 GiB (1:1 physical=virtual) */
    if ((uintptr_t)Buffer + BufferSize <= 0x7FFFFFFFULL) {
        uint32_t st = call32(fn32, 6, w->Iface32, MediaId,
                             (uint32_t)(Lba & 0xFFFFFFFFULL), (uint32_t)(Lba >> 32),
                             (uint32_t)BufferSize, (uint32_t)(uintptr_t)Buffer);
        return status_32_to_64(st);
    }

    /* Chunked bounce-buffer path for > 2 GiB physical or high 0xFFFF... virtual addresses */
    uint32_t max_chunk = (BOUNCE_BUF_BYTES / bsz) * bsz;
    uint8_t *cur_buf   = (uint8_t *)Buffer;
    UINTN    rem       = BufferSize;
    EFI_LBA  cur_lba   = Lba;

    while (rem > 0) {
        uint32_t chunk = (rem > max_chunk) ? max_chunk : (uint32_t)rem;
        if (is_write) c64_memcpy(gScratch->Bounce, cur_buf, chunk);
        uint32_t st = call32(fn32, 6, w->Iface32, MediaId,
                             (uint32_t)(cur_lba & 0xFFFFFFFFULL), (uint32_t)(cur_lba >> 32),
                             chunk, (uint32_t)(uintptr_t)gScratch->Bounce);
        if (st != 0) return status_32_to_64(st);
        if (!is_write) c64_memcpy(cur_buf, gScratch->Bounce, chunk);
        cur_buf += chunk;
        rem     -= chunk;
        cur_lba += (chunk / bsz);
    }
    return EFI_SUCCESS;
}

static EFI_STATUS blk64_read(EFI_BLOCK_IO_PROTOCOL_64 *This, uint32_t MediaId, EFI_LBA Lba, UINTN BufferSize, void *Buffer) {
    return blk64_rw(This, MediaId, Lba, BufferSize, Buffer, 0);
}

static EFI_STATUS blk64_write(EFI_BLOCK_IO_PROTOCOL_64 *This, uint32_t MediaId, EFI_LBA Lba, UINTN BufferSize, void *Buffer) {
    return blk64_rw(This, MediaId, Lba, BufferSize, Buffer, 1);
}

static EFI_STATUS blk64_flush(EFI_BLOCK_IO_PROTOCOL_64 *This) {
    WRAP_BLOCK_IO *w = (WRAP_BLOCK_IO *)This;
    EFI_BLOCK_IO_PROTOCOL_32 *p32 = (EFI_BLOCK_IO_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    return status_32_to_64(call32(p32->FlushBlocks, 1, w->Iface32));
}

static EFI_BLOCK_IO_PROTOCOL_64 *wrap_block_io(uint32_t iface32) {
    if (!iface32) return NULL;
    void *cached = find_wrap_cache(&gGuidBlockIo, iface32);
    if (cached) return (EFI_BLOCK_IO_PROTOCOL_64 *)cached;
    WRAP_BLOCK_IO *w = (WRAP_BLOCK_IO *)alloc_low_pool(sizeof(WRAP_BLOCK_IO));
    if (!w) return NULL;
    EFI_BLOCK_IO_PROTOCOL_32 *p32 = (EFI_BLOCK_IO_PROTOCOL_32 *)(uintptr_t)iface32;
    w->Iface32             = iface32;
    w->Proto64.Revision    = p32->Revision;
    w->Proto64.Media       = (EFI_BLOCK_IO_MEDIA *)(uintptr_t)p32->Media;
    w->Proto64.Reset       = blk64_reset;
    w->Proto64.ReadBlocks  = blk64_read;
    w->Proto64.WriteBlocks = blk64_write;
    w->Proto64.FlushBlocks = blk64_flush;
    add_wrap_cache(&gGuidBlockIo, iface32, &w->Proto64);
    return &w->Proto64;
}

typedef struct {
    EFI_DISK_IO_PROTOCOL_64 Proto64;
    uint32_t                Iface32;
} WRAP_DISK_IO;

static EFI_STATUS disk64_rw(EFI_DISK_IO_PROTOCOL_64 *This, uint32_t MediaId, uint64_t Offset, UINTN BufferSize, void *Buffer, int is_write) {
    if (BufferSize == 0) return EFI_SUCCESS;
    if (!Buffer) return EFI_INVALID_PARAMETER;
    WRAP_DISK_IO *w = (WRAP_DISK_IO *)This;
    EFI_DISK_IO_PROTOCOL_32 *p32 = (EFI_DISK_IO_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    uint32_t fn32 = is_write ? p32->WriteDisk : p32->ReadDisk;

    if ((uintptr_t)Buffer + BufferSize <= 0x7FFFFFFFULL) {
        uint32_t st = call32(fn32, 6, w->Iface32, MediaId,
                             (uint32_t)(Offset & 0xFFFFFFFFULL), (uint32_t)(Offset >> 32),
                             (uint32_t)BufferSize, (uint32_t)(uintptr_t)Buffer);
        return status_32_to_64(st);
    }

    uint8_t *cur_buf = (uint8_t *)Buffer;
    UINTN    rem     = BufferSize;
    uint64_t cur_off = Offset;
    while (rem > 0) {
        uint32_t chunk = (rem > BOUNCE_BUF_BYTES) ? BOUNCE_BUF_BYTES : (uint32_t)rem;
        if (is_write) c64_memcpy(gScratch->Bounce, cur_buf, chunk);
        uint32_t st = call32(fn32, 6, w->Iface32, MediaId,
                             (uint32_t)(cur_off & 0xFFFFFFFFULL), (uint32_t)(cur_off >> 32),
                             chunk, (uint32_t)(uintptr_t)gScratch->Bounce);
        if (st != 0) return status_32_to_64(st);
        if (!is_write) c64_memcpy(cur_buf, gScratch->Bounce, chunk);
        cur_buf += chunk;
        rem     -= chunk;
        cur_off += chunk;
    }
    return EFI_SUCCESS;
}

static EFI_STATUS disk64_read(EFI_DISK_IO_PROTOCOL_64 *This, uint32_t MediaId, uint64_t Offset, UINTN BufferSize, void *Buffer) {
    return disk64_rw(This, MediaId, Offset, BufferSize, Buffer, 0);
}
static EFI_STATUS disk64_write(EFI_DISK_IO_PROTOCOL_64 *This, uint32_t MediaId, uint64_t Offset, UINTN BufferSize, void *Buffer) {
    return disk64_rw(This, MediaId, Offset, BufferSize, Buffer, 1);
}

static EFI_DISK_IO_PROTOCOL_64 *wrap_disk_io(uint32_t iface32) {
    if (!iface32) return NULL;
    void *cached = find_wrap_cache(&gGuidDiskIo, iface32);
    if (cached) return (EFI_DISK_IO_PROTOCOL_64 *)cached;
    WRAP_DISK_IO *w = (WRAP_DISK_IO *)alloc_low_pool(sizeof(WRAP_DISK_IO));
    if (!w) return NULL;
    EFI_DISK_IO_PROTOCOL_32 *p32 = (EFI_DISK_IO_PROTOCOL_32 *)(uintptr_t)iface32;
    w->Iface32           = iface32;
    w->Proto64.Revision  = p32->Revision;
    w->Proto64.ReadDisk  = disk64_read;
    w->Proto64.WriteDisk = disk64_write;
    add_wrap_cache(&gGuidDiskIo, iface32, &w->Proto64);
    return &w->Proto64;
}

/* =========================================================================
 * Protocol Wrapper 5: SimpleFileSystem & EFI_FILE_PROTOCOL
 * ========================================================================= */
typedef struct {
    EFI_FILE_PROTOCOL_64 Proto64;
    uint32_t             File32;
} WRAP_FILE;

static EFI_FILE_PROTOCOL_64 *alloc_wrap_file(uint32_t file32);

static EFI_STATUS file64_open(
    EFI_FILE_PROTOCOL_64  *This,
    EFI_FILE_PROTOCOL_64 **NewHandle,
    CHAR16                *FileName,
    uint64_t               OpenMode,
    uint64_t               Attributes
) {
    if (!NewHandle || !FileName) return EFI_INVALID_PARAMETER;
    WRAP_FILE *w = (WRAP_FILE *)This;
    EFI_FILE_PROTOCOL_32 *f32 = (EFI_FILE_PROTOCOL_32 *)(uintptr_t)w->File32;
    gScratch->Ptr32_A = 0;
    uint32_t name32 = stage_str16_low(FileName);
    uint32_t st = call32(f32->Open, 7, w->File32,
                         (uint32_t)(uintptr_t)&gScratch->Ptr32_A, name32,
                         (uint32_t)(OpenMode & 0xFFFFFFFFULL), (uint32_t)(OpenMode >> 32),
                         (uint32_t)(Attributes & 0xFFFFFFFFULL), (uint32_t)(Attributes >> 32));
    if (st == 0) {
        *NewHandle = alloc_wrap_file(gScratch->Ptr32_A);
        if (!*NewHandle) return EFI_OUT_OF_RESOURCES;
    }
    return status_32_to_64(st);
}

static EFI_STATUS file64_close(EFI_FILE_PROTOCOL_64 *This) {
    WRAP_FILE *w = (WRAP_FILE *)This;
    EFI_FILE_PROTOCOL_32 *f32 = (EFI_FILE_PROTOCOL_32 *)(uintptr_t)w->File32;
    return status_32_to_64(call32(f32->Close, 1, w->File32));
}

static EFI_STATUS file64_delete(EFI_FILE_PROTOCOL_64 *This) {
    WRAP_FILE *w = (WRAP_FILE *)This;
    EFI_FILE_PROTOCOL_32 *f32 = (EFI_FILE_PROTOCOL_32 *)(uintptr_t)w->File32;
    return status_32_to_64(call32(f32->Delete, 1, w->File32));
}

static EFI_STATUS file64_read(EFI_FILE_PROTOCOL_64 *This, UINTN *BufferSize, void *Buffer) {
    if (!BufferSize) return EFI_INVALID_PARAMETER;
    WRAP_FILE *w = (WRAP_FILE *)This;
    EFI_FILE_PROTOCOL_32 *f32 = (EFI_FILE_PROTOCOL_32 *)(uintptr_t)w->File32;

    /* Directory / size query when Buffer is NULL or size is 0 */
    if (!Buffer || *BufferSize == 0) {
        gScratch->U32_A = (*BufferSize > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)(*BufferSize);
        uint32_t st = call32(f32->Read, 3, w->File32, (uint32_t)(uintptr_t)&gScratch->U32_A, 0);
        *BufferSize = gScratch->U32_A;
        return status_32_to_64(st);
    }

    if ((uintptr_t)Buffer + *BufferSize <= 0x7FFFFFFFULL && *BufferSize <= 0x7FFFFFFFULL) {
        gScratch->U32_A = (uint32_t)(*BufferSize);
        uint32_t st = call32(f32->Read, 3, w->File32,
                             (uint32_t)(uintptr_t)&gScratch->U32_A,
                             (uint32_t)(uintptr_t)Buffer);
        *BufferSize = gScratch->U32_A;
        return status_32_to_64(st);
    }

    /* Chunked read via low bounce buffer */
    uint8_t *dst   = (uint8_t *)Buffer;
    UINTN    rem   = *BufferSize;
    UINTN    total = 0;
    while (rem > 0) {
        uint32_t req = (rem > BOUNCE_BUF_BYTES) ? BOUNCE_BUF_BYTES : (uint32_t)rem;
        gScratch->U32_A = req;
        uint32_t st = call32(f32->Read, 3, w->File32,
                             (uint32_t)(uintptr_t)&gScratch->U32_A,
                             (uint32_t)(uintptr_t)gScratch->Bounce);
        if (st != 0) {
            if (total == 0) *BufferSize = gScratch->U32_A;
            else *BufferSize = total;
            return status_32_to_64(st);
        }
        uint32_t got = gScratch->U32_A;
        if (got > 0) c64_memcpy(dst + total, gScratch->Bounce, got);
        total += got;
        rem   -= got;
        if (got < req) break; /* EOF or directory entry returned */
    }
    *BufferSize = total;
    return EFI_SUCCESS;
}

static EFI_STATUS file64_write(EFI_FILE_PROTOCOL_64 *This, UINTN *BufferSize, void *Buffer) {
    if (!BufferSize || (!Buffer && *BufferSize > 0)) return EFI_INVALID_PARAMETER;
    WRAP_FILE *w = (WRAP_FILE *)This;
    EFI_FILE_PROTOCOL_32 *f32 = (EFI_FILE_PROTOCOL_32 *)(uintptr_t)w->File32;

    uint8_t *src   = (uint8_t *)Buffer;
    UINTN    rem   = *BufferSize;
    UINTN    total = 0;
    while (rem > 0) {
        uint32_t req = (rem > BOUNCE_BUF_BYTES) ? BOUNCE_BUF_BYTES : (uint32_t)rem;
        c64_memcpy(gScratch->Bounce, src + total, req);
        gScratch->U32_A = req;
        uint32_t st = call32(f32->Write, 3, w->File32,
                             (uint32_t)(uintptr_t)&gScratch->U32_A,
                             (uint32_t)(uintptr_t)gScratch->Bounce);
        total += gScratch->U32_A;
        if (st != 0) { *BufferSize = total; return status_32_to_64(st); }
        rem -= gScratch->U32_A;
        if (gScratch->U32_A < req) break;
    }
    *BufferSize = total;
    return EFI_SUCCESS;
}

static EFI_STATUS file64_get_pos(EFI_FILE_PROTOCOL_64 *This, uint64_t *Position) {
    if (!Position) return EFI_INVALID_PARAMETER;
    WRAP_FILE *w = (WRAP_FILE *)This;
    EFI_FILE_PROTOCOL_32 *f32 = (EFI_FILE_PROTOCOL_32 *)(uintptr_t)w->File32;
    gScratch->U64_A = 0;
    uint32_t st = call32(f32->GetPosition, 2, w->File32, (uint32_t)(uintptr_t)&gScratch->U64_A);
    if (st == 0) *Position = gScratch->U64_A;
    return status_32_to_64(st);
}

static EFI_STATUS file64_set_pos(EFI_FILE_PROTOCOL_64 *This, uint64_t Position) {
    WRAP_FILE *w = (WRAP_FILE *)This;
    EFI_FILE_PROTOCOL_32 *f32 = (EFI_FILE_PROTOCOL_32 *)(uintptr_t)w->File32;
    return status_32_to_64(call32(f32->SetPosition, 3, w->File32,
                                  (uint32_t)(Position & 0xFFFFFFFFULL),
                                  (uint32_t)(Position >> 32)));
}

static EFI_STATUS file64_get_info(EFI_FILE_PROTOCOL_64 *This, EFI_GUID *InfoType, UINTN *BufferSize, void *Buffer) {
    if (!InfoType || !BufferSize) return EFI_INVALID_PARAMETER;
    WRAP_FILE *w = (WRAP_FILE *)This;
    EFI_FILE_PROTOCOL_32 *f32 = (EFI_FILE_PROTOCOL_32 *)(uintptr_t)w->File32;

    gScratch->GuidA = *InfoType;
    uint32_t req = (*BufferSize > BOUNCE_BUF_BYTES) ? BOUNCE_BUF_BYTES : (uint32_t)(*BufferSize);
    gScratch->U32_A = req;
    uint32_t buf32 = (Buffer && req > 0) ? (uint32_t)(uintptr_t)gScratch->Bounce : 0;
    uint32_t st = call32(f32->GetInfo, 4, w->File32,
                         (uint32_t)(uintptr_t)&gScratch->GuidA,
                         (uint32_t)(uintptr_t)&gScratch->U32_A, buf32);
    *BufferSize = gScratch->U32_A;
    if (st == 0 && Buffer && gScratch->U32_A > 0) {
        c64_memcpy(Buffer, gScratch->Bounce, gScratch->U32_A);
    }
    return status_32_to_64(st);
}

static EFI_STATUS file64_set_info(EFI_FILE_PROTOCOL_64 *This, EFI_GUID *InfoType, UINTN BufferSize, void *Buffer) {
    if (!InfoType || (!Buffer && BufferSize > 0) || BufferSize > BOUNCE_BUF_BYTES) return EFI_INVALID_PARAMETER;
    WRAP_FILE *w = (WRAP_FILE *)This;
    EFI_FILE_PROTOCOL_32 *f32 = (EFI_FILE_PROTOCOL_32 *)(uintptr_t)w->File32;
    gScratch->GuidA = *InfoType;
    if (BufferSize > 0) c64_memcpy(gScratch->Bounce, Buffer, BufferSize);
    uint32_t st = call32(f32->SetInfo, 4, w->File32,
                         (uint32_t)(uintptr_t)&gScratch->GuidA,
                         (uint32_t)BufferSize, (uint32_t)(uintptr_t)gScratch->Bounce);
    return status_32_to_64(st);
}

static EFI_STATUS file64_flush(EFI_FILE_PROTOCOL_64 *This) {
    WRAP_FILE *w = (WRAP_FILE *)This;
    EFI_FILE_PROTOCOL_32 *f32 = (EFI_FILE_PROTOCOL_32 *)(uintptr_t)w->File32;
    return status_32_to_64(call32(f32->Flush, 1, w->File32));
}

static EFI_FILE_PROTOCOL_64 *alloc_wrap_file(uint32_t file32) {
    if (!file32) return NULL;
    WRAP_FILE *w = (WRAP_FILE *)alloc_low_pool(sizeof(WRAP_FILE));
    if (!w) return NULL;
    EFI_FILE_PROTOCOL_32 *f32 = (EFI_FILE_PROTOCOL_32 *)(uintptr_t)file32;
    w->File32              = file32;
    w->Proto64.Revision    = f32->Revision;
    w->Proto64.Open        = file64_open;
    w->Proto64.Close       = file64_close;
    w->Proto64.Delete      = file64_delete;
    w->Proto64.Read        = file64_read;
    w->Proto64.Write       = file64_write;
    w->Proto64.GetPosition = file64_get_pos;
    w->Proto64.SetPosition = file64_set_pos;
    w->Proto64.GetInfo     = file64_get_info;
    w->Proto64.SetInfo     = file64_set_info;
    w->Proto64.Flush       = file64_flush;
    return &w->Proto64;
}

typedef struct {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_64 Proto64;
    uint32_t                           Iface32;
} WRAP_SFS;

static EFI_STATUS sfs64_open_volume(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_64 *This, EFI_FILE_PROTOCOL_64 **Root) {
    if (!Root) return EFI_INVALID_PARAMETER;
    WRAP_SFS *w = (WRAP_SFS *)This;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_32 *p32 = (EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_32 *)(uintptr_t)w->Iface32;
    gScratch->Ptr32_A = 0;
    uint32_t st = call32(p32->OpenVolume, 2, w->Iface32, (uint32_t)(uintptr_t)&gScratch->Ptr32_A);
    if (st == 0) {
        *Root = alloc_wrap_file(gScratch->Ptr32_A);
        if (!*Root) return EFI_OUT_OF_RESOURCES;
    }
    return status_32_to_64(st);
}

static EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_64 *wrap_sfs(uint32_t iface32) {
    if (!iface32) return NULL;
    void *cached = find_wrap_cache(&gGuidSimpleFileSystem, iface32);
    if (cached) return (EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_64 *)cached;
    WRAP_SFS *w = (WRAP_SFS *)alloc_low_pool(sizeof(WRAP_SFS));
    if (!w) return NULL;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_32 *p32 = (EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_32 *)(uintptr_t)iface32;
    w->Iface32            = iface32;
    w->Proto64.Revision   = p32->Revision;
    w->Proto64.OpenVolume = sfs64_open_volume;
    add_wrap_cache(&gGuidSimpleFileSystem, iface32, &w->Proto64);
    return &w->Proto64;
}

/* =========================================================================
 * Protocol Wrapper 6: LoadedImage (for 32-bit handles) & Central Dispatcher
 * ========================================================================= */
static EFI_LOADED_IMAGE_PROTOCOL_64 *wrap_loaded_image32(uint32_t iface32) {
    if (!iface32) return NULL;
    void *cached = find_wrap_cache(&gGuidLoadedImage, iface32);
    if (cached) return (EFI_LOADED_IMAGE_PROTOCOL_64 *)cached;
    EFI_LOADED_IMAGE_PROTOCOL_64 *li64 = (EFI_LOADED_IMAGE_PROTOCOL_64 *)alloc_low_pool(sizeof(EFI_LOADED_IMAGE_PROTOCOL_64));
    if (!li64) return NULL;
    EFI_LOADED_IMAGE_PROTOCOL_32 *li32 = (EFI_LOADED_IMAGE_PROTOCOL_32 *)(uintptr_t)iface32;
    li64->Revision        = li32->Revision;
    li64->ParentHandle    = (EFI_HANDLE)(uintptr_t)li32->ParentHandle;
    li64->SystemTable     = gST64;
    li64->DeviceHandle    = (EFI_HANDLE)(uintptr_t)li32->DeviceHandle;
    li64->FilePath        = (EFI_DEVICE_PATH_PROTOCOL *)(uintptr_t)li32->FilePath;
    li64->LoadOptionsSize = li32->LoadOptionsSize;
    li64->LoadOptions     = (void *)(uintptr_t)li32->LoadOptions;
    li64->ImageBase       = (void *)(uintptr_t)li32->ImageBase;
    li64->ImageSize       = li32->ImageSize;
    li64->ImageCodeType   = (int)li32->ImageCodeType;
    li64->ImageDataType   = (int)li32->ImageDataType;
    add_wrap_cache(&gGuidLoadedImage, iface32, li64);
    return li64;
}

static EFI_EDID_ACTIVE_PROTOCOL_64 *wrap_edid_active32(uint32_t iface32) {
    if (!iface32) return NULL;
    void *cached = find_wrap_cache(&gGuidEdidActive, iface32);
    if (cached) return (EFI_EDID_ACTIVE_PROTOCOL_64 *)cached;
    EFI_EDID_ACTIVE_PROTOCOL_64 *e64 = (EFI_EDID_ACTIVE_PROTOCOL_64 *)alloc_low_pool(sizeof(EFI_EDID_ACTIVE_PROTOCOL_64));
    if (!e64) return NULL;
    EFI_EDID_ACTIVE_PROTOCOL_32 *e32 = (EFI_EDID_ACTIVE_PROTOCOL_32 *)(uintptr_t)iface32;
    e64->SizeOfEdid = e32->SizeOfEdid;
    e64->Pad        = 0;
    e64->Edid       = (uint8_t *)(uintptr_t)e32->Edid32;
    add_wrap_cache(&gGuidEdidActive, iface32, e64);
    return e64;
}

static EFI_STATUS wrap_protocol_32_to_64(const EFI_GUID *guid, uint32_t iface32, void **out_iface64) {
    if (!iface32) {
        if (out_iface64) *out_iface64 = NULL;
        return EFI_SUCCESS;
    }
    void *res = NULL;
    if (guid_eq(guid, &gGuidDevicePath) || guid_eq(guid, &gGuidLoadedImageDevicePath)) {
        /* DevicePath is a pointer-free binary byte stream! */
        res = (void *)(uintptr_t)iface32;
    } else if (guid_eq(guid, &gGuidBlockIo)) {
        res = wrap_block_io(iface32);
    } else if (guid_eq(guid, &gGuidDiskIo)) {
        res = wrap_disk_io(iface32);
    } else if (guid_eq(guid, &gGuidSimpleFileSystem)) {
        res = wrap_sfs(iface32);
    } else if (guid_eq(guid, &gGuidGraphicsOutput)) {
        res = wrap_gop(iface32);
    } else if (guid_eq(guid, &gGuidSimpleTextIn)) {
        res = wrap_text_in(iface32);
    } else if (guid_eq(guid, &gGuidSimpleTextInEx)) {
        res = wrap_text_in_ex(iface32);
    } else if (guid_eq(guid, &gGuidSimpleTextOut)) {
        res = wrap_text_out(iface32);
    } else if (guid_eq(guid, &gGuidLoadedImage)) {
        res = wrap_loaded_image32(iface32);
    } else if (guid_eq(guid, &gGuidEdidActive)) {
        res = wrap_edid_active32(iface32);
    } else {
        dbg_puts("[THUNK] Note: Returning UNSUPPORTED for unwrapped 32-bit protocol ");
        dbg_guid(guid);
        dbg_puts("\r\n");
        return EFI_UNSUPPORTED;
    }
    if (!res) return EFI_OUT_OF_RESOURCES;
    if (out_iface64) *out_iface64 = res;
    return EFI_SUCCESS;
}

/* =========================================================================
 * DevicePath Helpers (Length, Concatenation, FILEPATH Node Builder)
 * ========================================================================= */
static size_t dp_total_size(const EFI_DEVICE_PATH_PROTOCOL *dp) {
    if (!dp) return 0;
    const uint8_t *p = (const uint8_t *)dp;
    size_t total = 0;
    for (int guard = 0; guard < 256; guard++) {
        uint16_t len = (uint16_t)p[2] | ((uint16_t)p[3] << 8);
        if (len < 4) break;
        total += len;
        if (p[0] == 0x7F && p[1] == 0xFF) break;
        p += len;
    }
    return total;
}

static EFI_DEVICE_PATH_PROTOCOL *make_filepath_dp(const CHAR16 *path) {
    size_t chars = str16_len(path) + 1;
    uint16_t node_len = (uint16_t)(4 + chars * sizeof(CHAR16));
    uint8_t *buf = (uint8_t *)alloc_low_pool((uint32_t)(node_len + 4));
    if (!buf) return NULL;
    buf[0] = 0x04; /* MEDIA_DEVICE_PATH */
    buf[1] = 0x04; /* MEDIA_FILEPATH_DP */
    buf[2] = (uint8_t)(node_len & 0xFFU);
    buf[3] = (uint8_t)(node_len >> 8);
    c64_memcpy(buf + 4, path, chars * sizeof(CHAR16));
    buf[node_len + 0] = 0x7F; /* END_DEVICE_PATH_TYPE */
    buf[node_len + 1] = 0xFF; /* END_ENTIRE_DEVICE_PATH_SUBTYPE */
    buf[node_len + 2] = 4;
    buf[node_len + 3] = 0;
    return (EFI_DEVICE_PATH_PROTOCOL *)buf;
}

static EFI_DEVICE_PATH_PROTOCOL *concat_dp(const EFI_DEVICE_PATH_PROTOCOL *a, const EFI_DEVICE_PATH_PROTOCOL *b) {
    if (!a) return (EFI_DEVICE_PATH_PROTOCOL *)b;
    if (!b) return (EFI_DEVICE_PATH_PROTOCOL *)a;
    size_t sz_a = dp_total_size(a);
    size_t sz_b = dp_total_size(b);
    if (sz_a < 4 || sz_b < 4) return NULL;
    size_t prefix = sz_a - 4;
    uint8_t *buf = (uint8_t *)alloc_low_pool((uint32_t)(prefix + sz_b));
    if (!buf) return NULL;
    c64_memcpy(buf, a, prefix);
    c64_memcpy(buf + prefix, b, sz_b);
    return (EFI_DEVICE_PATH_PROTOCOL *)buf;
}

/* =========================================================================
 * 64-Bit Event Tracking (ExitBootServices & VirtualAddressChange + Timers)
 * ========================================================================= */
#define MAX_EBS_CALLBACKS 32
typedef struct {
    EFI_EVENT           Event;
    EFI_EVENT_NOTIFY_64 NotifyFn;
    void               *NotifyCtx;
    int                 Signaled;
    uint32_t            Type;
} EBS_EVENT_ENTRY;

static EBS_EVENT_ENTRY gCustomEvents[MAX_EBS_CALLBACKS];
static uint32_t        gCustomEventCount = 0;
static uint64_t        gSyntheticEventSeq = 0x65000000ULL;

/* =========================================================================
 * EFI_BOOT_SERVICES_64 Implementations
 * ========================================================================= */
static EFI_TPL bs64_raise_tpl(EFI_TPL NewTpl) {
    return (EFI_TPL)call32(gBS32->RaiseTPL, 1, (uint32_t)NewTpl);
}

static void bs64_restore_tpl(EFI_TPL OldTpl) {
    (void)call32(gBS32->RestoreTPL, 1, (uint32_t)OldTpl);
}

static EFI_STATUS bs64_allocate_pages(int Type, int MemoryType, UINTN Pages, EFI_PHYSICAL_ADDRESS *Memory) {
    if (!Memory) return EFI_INVALID_PARAMETER;
    if (Pages > 0xFFFFFFFFULL) return EFI_OUT_OF_RESOURCES;
    gScratch->Phys64 = *Memory;
    uint32_t st = call32(gBS32->AllocatePages, 4, (uint32_t)Type, (uint32_t)MemoryType,
                         (uint32_t)Pages, (uint32_t)(uintptr_t)&gScratch->Phys64);
    if (st == 0) *Memory = gScratch->Phys64;
    return status_32_to_64(st);
}

static EFI_STATUS bs64_free_pages(EFI_PHYSICAL_ADDRESS Memory, UINTN Pages) {
    return status_32_to_64(call32(gBS32->FreePages, 3,
                                  (uint32_t)(Memory & 0xFFFFFFFFULL),
                                  (uint32_t)(Memory >> 32),
                                  (uint32_t)Pages));
}

/* NOTE: Must perform ZERO dynamic allocations so MapKey remains valid for ExitBootServices! */
static EFI_STATUS bs64_get_memory_map(
    UINTN                 *MemoryMapSize,
    EFI_MEMORY_DESCRIPTOR *MemoryMap,
    UINTN                 *MapKey,
    UINTN                 *DescriptorSize,
    uint32_t              *DescriptorVersion
) {
    if (!MemoryMapSize) return EFI_INVALID_PARAMETER;

    uint32_t caller_sz = (*MemoryMapSize > BOUNCE_BUF_BYTES) ? BOUNCE_BUF_BYTES : (uint32_t)(*MemoryMapSize);
    int direct = (MemoryMap && ((uintptr_t)MemoryMap + caller_sz <= 0x7FFFFFFFULL));
    uint32_t map_ptr32 = 0;
    if (MemoryMap && caller_sz > 0) {
        map_ptr32 = direct ? (uint32_t)(uintptr_t)MemoryMap : (uint32_t)(uintptr_t)gScratch->Bounce;
    }

    gScratch->U32_A     = caller_sz; /* MemoryMapSize */
    gScratch->U32_B     = 0;         /* MapKey */
    gScratch->U32_C     = 0;         /* DescriptorSize */
    gScratch->DescVer32 = 0;         /* DescriptorVersion */

    uint32_t st = call32(gBS32->GetMemoryMap, 5,
                         (uint32_t)(uintptr_t)&gScratch->U32_A,
                         map_ptr32,
                         (uint32_t)(uintptr_t)&gScratch->U32_B,
                         (uint32_t)(uintptr_t)&gScratch->U32_C,
                         (uint32_t)(uintptr_t)&gScratch->DescVer32);

    *MemoryMapSize = gScratch->U32_A;
    if (MapKey) *MapKey = gScratch->U32_B;
    if (DescriptorSize) *DescriptorSize = gScratch->U32_C;
    if (DescriptorVersion) *DescriptorVersion = gScratch->DescVer32;

    if (st == 0 && MemoryMap && !direct && gScratch->U32_A > 0) {
        c64_memcpy(MemoryMap, gScratch->Bounce, gScratch->U32_A);
    }
    return status_32_to_64(st);
}

static EFI_STATUS bs64_allocate_pool(int PoolType, UINTN Size, void **Buffer) {
    if (!Buffer) return EFI_INVALID_PARAMETER;
    if (Size > 0x7FFFFFFFULL) return EFI_OUT_OF_RESOURCES;
    gScratch->Ptr32_A = 0;
    uint32_t st = call32(gBS32->AllocatePool, 3, (uint32_t)PoolType, (uint32_t)Size,
                         (uint32_t)(uintptr_t)&gScratch->Ptr32_A);
    if (st == 0) *Buffer = (void *)(uintptr_t)gScratch->Ptr32_A;
    return status_32_to_64(st);
}

static EFI_STATUS bs64_free_pool(void *Buffer) {
    if (!Buffer) return EFI_INVALID_PARAMETER;
    if ((uintptr_t)Buffer > 0xFFFFFFFFULL) return EFI_SUCCESS;
    return status_32_to_64(call32(gBS32->FreePool, 1, (uint32_t)(uintptr_t)Buffer));
}

static EFI_STATUS bs64_create_event_ex(
    uint32_t            Type,
    EFI_TPL             NotifyTpl,
    EFI_EVENT_NOTIFY_64 NotifyFunction,
    const void         *NotifyContext,
    const EFI_GUID     *EventGroup,
    EFI_EVENT          *Event
) {
    if (!Event) return EFI_INVALID_PARAMETER;

    int is_ebs  = (Type == EVT_SIGNAL_EXIT_BOOT_SERVICES) ||
                  (EventGroup && guid_eq(EventGroup, &gGuidEventExitBootServices));
    int is_virt = (Type == EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE) ||
                  (EventGroup && guid_eq(EventGroup, &gGuidEventVirtualAddressChange));

    if (is_virt) {
        gSyntheticEventSeq += 8;
        EFI_EVENT ev = (EFI_EVENT)(uintptr_t)gSyntheticEventSeq;
        if (NotifyFunction && gRtData && gRtData->VirtCbCount < RT64_MAX_VIRT_CALLBACKS) {
            uint32_t idx = gRtData->VirtCbCount++;
            gRtData->VirtCbFn[idx]    = (uint64_t)(uintptr_t)NotifyFunction;
            gRtData->VirtCbCtx[idx]   = (uint64_t)(uintptr_t)NotifyContext;
            gRtData->VirtCbEvent[idx] = (uint64_t)(uintptr_t)ev;
        }
        *Event = ev;
        return EFI_SUCCESS;
    }

    if (is_ebs || NotifyFunction != NULL) {
        /* If it's a timer event, still create a backing 32-bit polling timer event (with NULL 32-bit callback!) */
        EFI_EVENT ev = NULL;
        if (Type & EVT_TIMER) {
            gScratch->Ptr32_A = 0;
            uint32_t st = call32(gBS32->CreateEvent, 5, Type & ~(EVT_NOTIFY_SIGNAL | EVT_NOTIFY_WAIT),
                                 (uint32_t)NotifyTpl, 0, 0, (uint32_t)(uintptr_t)&gScratch->Ptr32_A);
            if (st != 0) return status_32_to_64(st);
            ev = (EFI_EVENT)(uintptr_t)gScratch->Ptr32_A;
        } else {
            gSyntheticEventSeq += 8;
            ev = (EFI_EVENT)(uintptr_t)gSyntheticEventSeq;
        }
        if (gCustomEventCount < MAX_EBS_CALLBACKS) {
            gCustomEvents[gCustomEventCount].Event     = ev;
            gCustomEvents[gCustomEventCount].NotifyFn  = NotifyFunction;
            gCustomEvents[gCustomEventCount].NotifyCtx = (void *)NotifyContext;
            gCustomEvents[gCustomEventCount].Signaled  = 0;
            gCustomEvents[gCustomEventCount].Type      = is_ebs ? EVT_SIGNAL_EXIT_BOOT_SERVICES : Type;
            gCustomEventCount++;
        }
        *Event = ev;
        return EFI_SUCCESS;
    }

    /* Pure polling/timer event (NotifyFunction == NULL) -> direct 32-bit event */
    gScratch->Ptr32_A = 0;
    uint32_t st = call32(gBS32->CreateEvent, 5, Type, (uint32_t)NotifyTpl, 0, 0,
                         (uint32_t)(uintptr_t)&gScratch->Ptr32_A);
    if (st == 0) *Event = (EFI_EVENT)(uintptr_t)gScratch->Ptr32_A;
    return status_32_to_64(st);
}

static EFI_STATUS bs64_create_event(uint32_t Type, EFI_TPL NotifyTpl, EFI_EVENT_NOTIFY_64 NotifyFunction, void *NotifyContext, EFI_EVENT *Event) {
    return bs64_create_event_ex(Type, NotifyTpl, NotifyFunction, NotifyContext, NULL, Event);
}

static EFI_STATUS bs64_set_timer(EFI_EVENT Event, int Type, uint64_t TriggerTime) {
    if (!Event || (uintptr_t)Event >= 0x65000000ULL) return EFI_INVALID_PARAMETER;
    uint32_t st = call32(gBS32->SetTimer, 4, (uint32_t)(uintptr_t)Event, (uint32_t)Type,
                         (uint32_t)(TriggerTime & 0xFFFFFFFFULL),
                         (uint32_t)(TriggerTime >> 32));
    return status_32_to_64(st);
}

static EFI_STATUS bs64_check_event(EFI_EVENT Event) {
    if (!Event) return EFI_INVALID_PARAMETER;
    for (uint32_t i = 0; i < gCustomEventCount; i++) {
        if (gCustomEvents[i].Event == Event) {
            if ((uintptr_t)Event < 0x65000000ULL) {
                uint32_t st = call32(gBS32->CheckEvent, 1, (uint32_t)(uintptr_t)Event);
                if (st == 0 && gCustomEvents[i].NotifyFn) {
                    gCustomEvents[i].NotifyFn(Event, gCustomEvents[i].NotifyCtx);
                }
                return status_32_to_64(st);
            }
            if (gCustomEvents[i].Signaled) {
                gCustomEvents[i].Signaled = 0;
                return EFI_SUCCESS;
            }
            return EFI_NOT_READY;
        }
    }
    return status_32_to_64(call32(gBS32->CheckEvent, 1, (uint32_t)(uintptr_t)Event));
}

static EFI_STATUS bs64_wait_for_event(UINTN NumberOfEvents, EFI_EVENT *Event, UINTN *Index) {
    if (!Event || NumberOfEvents == 0 || NumberOfEvents > 64) return EFI_INVALID_PARAMETER;
    /* Check if all events are native 32-bit handles */
    int all32 = 1;
    for (UINTN i = 0; i < NumberOfEvents; i++) {
        if ((uintptr_t)Event[i] >= 0x65000000ULL) { all32 = 0; break; }
        gScratch->EventArr32[i] = (uint32_t)(uintptr_t)Event[i];
    }
    if (all32) {
        gScratch->U32_A = 0;
        uint32_t st = call32(gBS32->WaitForEvent, 3, (uint32_t)NumberOfEvents,
                             (uint32_t)(uintptr_t)gScratch->EventArr32,
                             (uint32_t)(uintptr_t)&gScratch->U32_A);
        if (st == 0 && Index) *Index = gScratch->U32_A;
        return status_32_to_64(st);
    }
    /* Poll fallback when synthetic 64-bit events are mixed in */
    for (;;) {
        for (UINTN i = 0; i < NumberOfEvents; i++) {
            if (bs64_check_event(Event[i]) == EFI_SUCCESS) {
                if (Index) *Index = i;
                return EFI_SUCCESS;
            }
        }
        (void)call32(gBS32->Stall, 1, 1000U);
    }
}

static EFI_STATUS bs64_signal_event(EFI_EVENT Event) {
    if (!Event) return EFI_INVALID_PARAMETER;
    for (uint32_t i = 0; i < gCustomEventCount; i++) {
        if (gCustomEvents[i].Event == Event) {
            gCustomEvents[i].Signaled = 1;
            if (gCustomEvents[i].NotifyFn) {
                gCustomEvents[i].NotifyFn(Event, gCustomEvents[i].NotifyCtx);
            }
            return EFI_SUCCESS;
        }
    }
    if ((uintptr_t)Event < 0x65000000ULL) {
        return status_32_to_64(call32(gBS32->SignalEvent, 1, (uint32_t)(uintptr_t)Event));
    }
    return EFI_SUCCESS;
}

static EFI_STATUS bs64_close_event(EFI_EVENT Event) {
    if (!Event) return EFI_INVALID_PARAMETER;
    for (uint32_t i = 0; i < gCustomEventCount; i++) {
        if (gCustomEvents[i].Event == Event) {
            gCustomEvents[i].Event = NULL;
        }
    }
    if ((uintptr_t)Event < 0x65000000ULL) {
        return status_32_to_64(call32(gBS32->CloseEvent, 1, (uint32_t)(uintptr_t)Event));
    }
    return EFI_SUCCESS;
}

static EFI_STATUS bs64_install_protocol_interface(EFI_HANDLE *Handle, EFI_GUID *Protocol, int InterfaceType, void *Interface) {
    (void)InterfaceType;
    return db_install_proto(Handle, Protocol, Interface);
}

static EFI_STATUS bs64_reinstall_protocol_interface(EFI_HANDLE Handle, EFI_GUID *Protocol, void *OldInterface, void *NewInterface) {
    (void)OldInterface;
    if (!Handle || !Protocol) return EFI_INVALID_PARAMETER;
    EFI_HANDLE h = Handle;
    return db_install_proto(&h, Protocol, NewInterface);
}

static EFI_STATUS bs64_uninstall_protocol_interface(EFI_HANDLE Handle, EFI_GUID *Protocol, void *Interface) {
    (void)Interface;
    PROTO64_ENTRY *e = db_find_proto(Handle, Protocol);
    if (e) { e->InUse = 0; return EFI_SUCCESS; }
    return EFI_NOT_FOUND;
}

static EFI_STATUS bs64_open_protocol(
    EFI_HANDLE Handle,
    EFI_GUID  *Protocol,
    void     **Interface,
    EFI_HANDLE AgentHandle,
    EFI_HANDLE ControllerHandle,
    uint32_t   Attributes
) {
    if (!Handle || !Protocol) return EFI_INVALID_PARAMETER;
    if (!(Attributes & EFI_OPEN_PROTOCOL_TEST_PROTOCOL) && !Interface) return EFI_INVALID_PARAMETER;

    /* 0. Enforce 64-bit BY_DRIVER exclusivity / EFI_ALREADY_STARTED semantics */
    if (Attributes & EFI_OPEN_PROTOCOL_BY_DRIVER) {
        for (int i = 0; i < MAX_DRIVER_CLAIMS64; i++) {
            if (gDriverClaims[i].InUse && gDriverClaims[i].Handle == Handle &&
                guid_eq(&gDriverClaims[i].Guid, Protocol)) {
                if (gDriverClaims[i].AgentHandle == AgentHandle) {
                    return EFI_ERR64(EFI_ALREADY_STARTED_CODE);
                }
                return EFI_ERR64(EFI_ACCESS_DENIED_CODE);
            }
        }
    }

    /* 1. Check 64-bit custom / synthesized protocol registry first */
    PROTO64_ENTRY *e = db_find_proto(Handle, Protocol);
    if (e) {
        if (Interface && !(Attributes & EFI_OPEN_PROTOCOL_TEST_PROTOCOL)) {
            *Interface = e->Interface64;
        }
        if (Attributes & EFI_OPEN_PROTOCOL_BY_DRIVER) {
            for (int i = 0; i < MAX_DRIVER_CLAIMS64; i++) {
                if (!gDriverClaims[i].InUse) {
                    gDriverClaims[i].InUse            = 1;
                    gDriverClaims[i].Handle           = Handle;
                    gDriverClaims[i].Guid             = *Protocol;
                    gDriverClaims[i].AgentHandle      = AgentHandle;
                    gDriverClaims[i].ControllerHandle = ControllerHandle;
                    break;
                }
            }
        }
        return EFI_SUCCESS;
    }

    /* Synthetic 64-bit-only handles do not exist in 32-bit firmware */
    if ((uintptr_t)Handle >= 0x64000000ULL && (uintptr_t)Handle < 0x66000000ULL) {
        return EFI_UNSUPPORTED;
    }

    /* 2. Query 32-bit firmware via GET_PROTOCOL (safe for synthetic AgentHandle) */
    gScratch->GuidA   = *Protocol;
    gScratch->Ptr32_A = 0;
    uint32_t agent32  = ((uintptr_t)AgentHandle > 0 && (uintptr_t)AgentHandle < 0x64000000ULL)
                        ? (uint32_t)(uintptr_t)AgentHandle : gCtx->ImageHandle32;
    uint32_t ctrl32   = ((uintptr_t)ControllerHandle < 0x64000000ULL)
                        ? (uint32_t)(uintptr_t)ControllerHandle : 0;
    uint32_t attr32   = (Attributes & EFI_OPEN_PROTOCOL_TEST_PROTOCOL)
                        ? EFI_OPEN_PROTOCOL_TEST_PROTOCOL : EFI_OPEN_PROTOCOL_GET_PROTOCOL;

    uint32_t st = call32(gBS32->OpenProtocol, 6,
                         (uint32_t)(uintptr_t)Handle,
                         (uint32_t)(uintptr_t)&gScratch->GuidA,
                         (uint32_t)(uintptr_t)&gScratch->Ptr32_A,
                         agent32, ctrl32, attr32);
    if (st != 0) return status_32_to_64(st);

    void *wrapped = NULL;
    EFI_STATUS wst = wrap_protocol_32_to_64(Protocol, gScratch->Ptr32_A, &wrapped);
    if (EFI_ERROR(wst)) return wst;
    if (Interface && !(Attributes & EFI_OPEN_PROTOCOL_TEST_PROTOCOL)) {
        *Interface = wrapped;
    }
    if (Attributes & EFI_OPEN_PROTOCOL_BY_DRIVER) {
        for (int i = 0; i < MAX_DRIVER_CLAIMS64; i++) {
            if (!gDriverClaims[i].InUse) {
                gDriverClaims[i].InUse            = 1;
                gDriverClaims[i].Handle           = Handle;
                gDriverClaims[i].Guid             = *Protocol;
                gDriverClaims[i].AgentHandle      = AgentHandle;
                gDriverClaims[i].ControllerHandle = ControllerHandle;
                break;
            }
        }
    }
    return EFI_SUCCESS;
}

static EFI_STATUS bs64_handle_protocol(EFI_HANDLE Handle, EFI_GUID *Protocol, void **Interface) {
    return bs64_open_protocol(Handle, Protocol, Interface, (EFI_HANDLE)(uintptr_t)gCtx->ImageHandle32, NULL, EFI_OPEN_PROTOCOL_BY_HANDLE_PROTOCOL);
}

static EFI_STATUS bs64_close_protocol(EFI_HANDLE Handle, EFI_GUID *Protocol, EFI_HANDLE AgentHandle, EFI_HANDLE ControllerHandle) {
    (void)ControllerHandle;
    if (Handle && Protocol) {
        for (int i = 0; i < MAX_DRIVER_CLAIMS64; i++) {
            if (gDriverClaims[i].InUse && gDriverClaims[i].Handle == Handle &&
                guid_eq(&gDriverClaims[i].Guid, Protocol) &&
                (!AgentHandle || gDriverClaims[i].AgentHandle == AgentHandle)) {
                gDriverClaims[i].InUse = 0;
            }
        }
    }
    return EFI_SUCCESS;
}

static EFI_STATUS bs64_register_protocol_notify(EFI_GUID *Protocol, EFI_EVENT Event, void **Registration) {
    if (!Protocol || !Event || !Registration) return EFI_INVALID_PARAMETER;
    *Registration = (void *)(uintptr_t)0x1ULL;
    return EFI_SUCCESS;
}

static EFI_STATUS bs64_locate_handle(int SearchType, EFI_GUID *Protocol, void *SearchKey, UINTN *BufferSize, EFI_HANDLE *Buffer) {
    if (!BufferSize) return EFI_INVALID_PARAMETER;
    if (SearchType == ByProtocol && !Protocol) return EFI_INVALID_PARAMETER;

    uint32_t guid_ptr32 = 0;
    if (Protocol) {
        gScratch->GuidA = *Protocol;
        guid_ptr32 = (uint32_t)(uintptr_t)&gScratch->GuidA;
    }
    uint32_t key32 = ((uintptr_t)SearchKey <= 0xFFFFFFFFULL) ? (uint32_t)(uintptr_t)SearchKey : 0;

    /* Query 32-bit handle count into gScratch->Bounce */
    gScratch->U32_A = 16384U;
    uint32_t st = call32(gBS32->LocateHandle, 5, (uint32_t)SearchType, guid_ptr32, key32,
                         (uint32_t)(uintptr_t)&gScratch->U32_A,
                         (uint32_t)(uintptr_t)gScratch->Bounce);

    uint32_t cnt32 = 0;
    const uint32_t *h32 = (const uint32_t *)gScratch->Bounce;
    if (st == 0) {
        cnt32 = gScratch->U32_A / sizeof(uint32_t);
    } else if ((st & 0x7FFFFFFFU) != EFI_NOT_FOUND_CODE) {
        if ((st & 0x7FFFFFFFU) == EFI_BUFFER_TOO_SMALL_CODE) {
            *BufferSize = ((UINTN)gScratch->U32_A * 2ULL) + (64ULL * sizeof(EFI_HANDLE));
        }
        return status_32_to_64(st);
    }

    /* Collect any handles in gProtoDb matching SearchType/Protocol (including 32-bit
     * partition handles onto which a 64-bit driver like ntfs.efi installed protocols!),
     * deduplicated against h32[] and extra64[]. */
    EFI_HANDLE extra64[128];
    uint32_t   extra_cnt = 0;
    if (SearchType == ByProtocol && Protocol) {
        for (int i = 0; i < MAX_PROTO64_ENTRIES && extra_cnt < 128; i++) {
            if (!gProtoDb[i].InUse || !guid_eq(&gProtoDb[i].Guid, Protocol)) continue;
            EFI_HANDLE cand = gProtoDb[i].Handle;
            int dup = 0;
            for (uint32_t j = 0; j < cnt32; j++) {
                if ((EFI_HANDLE)(uintptr_t)h32[j] == cand) { dup = 1; break; }
            }
            for (uint32_t j = 0; !dup && j < extra_cnt; j++) {
                if (extra64[j] == cand) { dup = 1; break; }
            }
            if (!dup) extra64[extra_cnt++] = cand;
        }
    } else if (SearchType == AllHandles) {
        for (int i = 0; i < MAX_PROTO64_ENTRIES && extra_cnt < 128; i++) {
            if (!gProtoDb[i].InUse) continue;
            EFI_HANDLE cand = gProtoDb[i].Handle;
            int dup = 0;
            for (uint32_t j = 0; j < cnt32; j++) {
                if ((EFI_HANDLE)(uintptr_t)h32[j] == cand) { dup = 1; break; }
            }
            for (uint32_t j = 0; !dup && j < extra_cnt; j++) {
                if (extra64[j] == cand) { dup = 1; break; }
            }
            if (!dup) extra64[extra_cnt++] = cand;
        }
    }

    UINTN total_handles = (UINTN)cnt32 + (UINTN)extra_cnt;
    if (total_handles == 0) return EFI_NOT_FOUND;

    UINTN needed = total_handles * sizeof(EFI_HANDLE);
    if (*BufferSize < needed) {
        *BufferSize = needed;
        return EFI_BUFFER_TOO_SMALL;
    }
    if (!Buffer) return EFI_INVALID_PARAMETER;

    for (uint32_t i = 0; i < cnt32; i++) {
        Buffer[i] = (EFI_HANDLE)(uintptr_t)h32[i];
    }
    for (uint32_t i = 0; i < extra_cnt; i++) {
        Buffer[cnt32 + i] = extra64[i];
    }
    *BufferSize = needed;
    return EFI_SUCCESS;
}

static EFI_STATUS bs64_locate_handle_buffer(int SearchType, EFI_GUID *Protocol, void *SearchKey, UINTN *NoHandles, EFI_HANDLE **Buffer) {
    if (!NoHandles || !Buffer) return EFI_INVALID_PARAMETER;
    UINTN bytes = 0;
    EFI_STATUS st = bs64_locate_handle(SearchType, Protocol, SearchKey, &bytes, NULL);
    if (st != EFI_BUFFER_TOO_SMALL) return st;

    void *buf = NULL;
    st = bs64_allocate_pool(EfiBootServicesData, bytes, &buf);
    if (EFI_ERROR(st)) return st;

    st = bs64_locate_handle(SearchType, Protocol, SearchKey, &bytes, (EFI_HANDLE *)buf);
    if (EFI_ERROR(st)) {
        bs64_free_pool(buf);
        return st;
    }
    *NoHandles = bytes / sizeof(EFI_HANDLE);
    *Buffer    = (EFI_HANDLE *)buf;
    return EFI_SUCCESS;
}

static EFI_STATUS bs64_locate_protocol(EFI_GUID *Protocol, void *Registration, void **Interface) {
    if (!Protocol || !Interface) return EFI_INVALID_PARAMETER;

    /* 1. Check 64-bit custom protocol registry first */
    for (int i = 0; i < MAX_PROTO64_ENTRIES; i++) {
        if (gProtoDb[i].InUse && guid_eq(&gProtoDb[i].Guid, Protocol)) {
            *Interface = gProtoDb[i].Interface64;
            return EFI_SUCCESS;
        }
    }

    /* 2. Query 32-bit firmware */
    gScratch->GuidA   = *Protocol;
    gScratch->Ptr32_A = 0;
    uint32_t reg32    = ((uintptr_t)Registration <= 0xFFFFFFFFULL) ? (uint32_t)(uintptr_t)Registration : 0;
    uint32_t st = call32(gBS32->LocateProtocol, 3,
                         (uint32_t)(uintptr_t)&gScratch->GuidA, reg32,
                         (uint32_t)(uintptr_t)&gScratch->Ptr32_A);
    if (st != 0) return status_32_to_64(st);

    return wrap_protocol_32_to_64(Protocol, gScratch->Ptr32_A, Interface);
}

static EFI_STATUS bs64_locate_device_path(EFI_GUID *Protocol, EFI_DEVICE_PATH_PROTOCOL **DevicePath, EFI_HANDLE *Device) {
    if (!Protocol || !DevicePath || !*DevicePath || !Device) return EFI_INVALID_PARAMETER;
    size_t dp_len = dp_total_size(*DevicePath);
    if (dp_len < 4 || dp_len > sizeof(gScratch->DpBuf)) return EFI_INVALID_PARAMETER;

    int        found    = 0;
    size_t     best_adv = 0;
    EFI_HANDLE best_h   = NULL;

    /* 1. Query 32-bit firmware first */
    c64_memcpy(gScratch->DpBuf, *DevicePath, dp_len);
    gScratch->GuidA    = *Protocol;
    gScratch->Ptr32_A  = (uint32_t)(uintptr_t)gScratch->DpBuf;
    gScratch->Handle32 = 0;

    uint32_t st32 = call32(gBS32->LocateDevicePath, 3,
                           (uint32_t)(uintptr_t)&gScratch->GuidA,
                           (uint32_t)(uintptr_t)&gScratch->Ptr32_A,
                           (uint32_t)(uintptr_t)&gScratch->Handle32);
    if (st32 == 0) {
        best_adv = (size_t)(gScratch->Ptr32_A - (uint32_t)(uintptr_t)gScratch->DpBuf);
        best_h   = (EFI_HANDLE)(uintptr_t)gScratch->Handle32;
        found    = 1;
    }

    /* 2. Also match handles in gProtoDb supporting Protocol (e.g. NTFS partitions mounted by 64-bit ntfs.efi!) */
    for (int i = 0; i < MAX_PROTO64_ENTRIES; i++) {
        if (!gProtoDb[i].InUse || !guid_eq(&gProtoDb[i].Guid, Protocol)) continue;
        EFI_DEVICE_PATH_PROTOCOL *h_dp = NULL;
        if (EFI_ERROR(bs64_handle_protocol(gProtoDb[i].Handle, (EFI_GUID *)&gGuidDevicePath, (void **)&h_dp)) || !h_dp)
            continue;
        size_t h_sz = dp_total_size(h_dp);
        if (h_sz < 4) continue;
        size_t prefix = h_sz - 4; /* exclude 4-byte END_DEVICE_PATH node */
        if (prefix <= dp_len - 4 && c64_memcmp(h_dp, *DevicePath, prefix) == 0) {
            if (!found || prefix >= best_adv) {
                best_adv = prefix;
                best_h   = gProtoDb[i].Handle;
                found    = 1;
            }
        }
    }

    if (found) {
        *DevicePath = (EFI_DEVICE_PATH_PROTOCOL *)((uint8_t *)(*DevicePath) + best_adv);
        *Device     = best_h;
        return EFI_SUCCESS;
    }
    return status_32_to_64(st32);
}

static EFI_STATUS bs64_install_configuration_table(EFI_GUID *Guid, void *Table) {
    if (!Guid || !gRtStBlock || !gST64) return EFI_INVALID_PARAMETER;
    for (UINTN i = 0; i < gST64->NumberOfTableEntries; i++) {
        if (guid_eq(&gRtStBlock->CfgTables[i].VendorGuid, Guid)) {
            if (Table == NULL) {
                for (UINTN j = i; j + 1 < gST64->NumberOfTableEntries; j++) {
                    gRtStBlock->CfgTables[j] = gRtStBlock->CfgTables[j + 1];
                }
                gST64->NumberOfTableEntries--;
            } else {
                gRtStBlock->CfgTables[i].VendorTable = Table;
            }
            gST64->Hdr.CRC32 = 0;
            gST64->Hdr.CRC32 = efi_crc32(gST64, gST64->Hdr.HeaderSize);
            return EFI_SUCCESS;
        }
    }
    if (!Table) return EFI_NOT_FOUND;
    if (gST64->NumberOfTableEntries >= MAX_CFG_TABLES) return EFI_OUT_OF_RESOURCES;
    gRtStBlock->CfgTables[gST64->NumberOfTableEntries].VendorGuid  = *Guid;
    gRtStBlock->CfgTables[gST64->NumberOfTableEntries].VendorTable = Table;
    gST64->NumberOfTableEntries++;
    gST64->Hdr.CRC32 = 0;
    gST64->Hdr.CRC32 = efi_crc32(gST64, gST64->Hdr.HeaderSize);
    return EFI_SUCCESS;
}

static EFI_STATUS bs64_install_multiple_protocol_interfaces(EFI_HANDLE *Handle, ...) {
    if (!Handle) return EFI_INVALID_PARAMETER;
    va_list ap;
    va_start(ap, Handle);
    for (;;) {
        EFI_GUID *guid = va_arg(ap, EFI_GUID *);
        if (!guid) break;
        void *iface = va_arg(ap, void *);
        EFI_STATUS st = db_install_proto(Handle, guid, iface);
        if (EFI_ERROR(st)) { va_end(ap); return st; }
    }
    va_end(ap);
    return EFI_SUCCESS;
}

static EFI_STATUS bs64_uninstall_multiple_protocol_interfaces(EFI_HANDLE Handle, ...) {
    if (!Handle) return EFI_INVALID_PARAMETER;
    va_list ap;
    va_start(ap, Handle);
    for (;;) {
        EFI_GUID *guid = va_arg(ap, EFI_GUID *);
        if (!guid) break;
        void *iface = va_arg(ap, void *);
        (void)bs64_uninstall_protocol_interface(Handle, guid, iface);
    }
    va_end(ap);
    return EFI_SUCCESS;
}

static EFI_STATUS bs64_protocols_per_handle(EFI_HANDLE Handle, EFI_GUID ***ProtocolBuffer, UINTN *ProtocolBufferCount) {
    if (!Handle || !ProtocolBuffer || !ProtocolBufferCount) return EFI_INVALID_PARAMETER;
    if ((uintptr_t)Handle >= 0x64000000ULL) {
        uint32_t cnt = 0;
        for (int i = 0; i < MAX_PROTO64_ENTRIES; i++) {
            if (gProtoDb[i].InUse && gProtoDb[i].Handle == Handle) cnt++;
        }
        if (cnt == 0) return EFI_INVALID_PARAMETER;
        EFI_GUID **arr = NULL;
        if (EFI_ERROR(bs64_allocate_pool(EfiBootServicesData, cnt * sizeof(EFI_GUID *), (void **)&arr))) return EFI_OUT_OF_RESOURCES;
        uint32_t idx = 0;
        for (int i = 0; i < MAX_PROTO64_ENTRIES; i++) {
            if (gProtoDb[i].InUse && gProtoDb[i].Handle == Handle) arr[idx++] = &gProtoDb[i].Guid;
        }
        *ProtocolBuffer      = arr;
        *ProtocolBufferCount = cnt;
        return EFI_SUCCESS;
    }

    gScratch->Ptr32_A = 0;
    gScratch->U32_A   = 0;
    uint32_t st = call32(gBS32->ProtocolsPerHandle, 3, (uint32_t)(uintptr_t)Handle,
                         (uint32_t)(uintptr_t)&gScratch->Ptr32_A,
                         (uint32_t)(uintptr_t)&gScratch->U32_A);
    if (st != 0) return status_32_to_64(st);

    uint32_t cnt = gScratch->U32_A;
    uint32_t *arr32 = (uint32_t *)(uintptr_t)gScratch->Ptr32_A;
    EFI_GUID **arr64 = NULL;
    if (EFI_ERROR(bs64_allocate_pool(EfiBootServicesData, cnt * sizeof(EFI_GUID *), (void **)&arr64))) {
        return EFI_OUT_OF_RESOURCES;
    }
    for (uint32_t i = 0; i < cnt; i++) {
        arr64[i] = (EFI_GUID *)(uintptr_t)arr32[i];
    }
    (void)call32(gBS32->FreePool, 1, (uint32_t)(uintptr_t)arr32);
    *ProtocolBuffer      = arr64;
    *ProtocolBufferCount = cnt;
    return EFI_SUCCESS;
}

static EFI_STATUS bs64_open_protocol_information(EFI_HANDLE Handle, EFI_GUID *Protocol, EFI_OPEN_PROTOCOL_INFORMATION_ENTRY_64 **EntryBuffer, UINTN *EntryCount) {
    (void)Handle; (void)Protocol;
    if (!EntryBuffer || !EntryCount) return EFI_INVALID_PARAMETER;
    *EntryBuffer = NULL;
    *EntryCount  = 0;
    return EFI_NOT_FOUND;
}

static EFI_STATUS bs64_connect_controller(EFI_HANDLE ControllerHandle, EFI_HANDLE *DriverImageHandle, EFI_DEVICE_PATH_PROTOCOL *RemainingDevicePath, BOOLEAN Recursive) {
    (void)DriverImageHandle;
    if (!ControllerHandle) return EFI_INVALID_PARAMETER;

    EFI_STATUS st_final = EFI_NOT_FOUND;

    /* 1. Connect 32-bit drivers if this is a 32-bit firmware handle */
    if ((uintptr_t)ControllerHandle < 0x64000000ULL) {
        uint32_t dp32 = ((uintptr_t)RemainingDevicePath <= 0xFFFFFFFFULL) ? (uint32_t)(uintptr_t)RemainingDevicePath : 0;
        uint32_t st32 = call32(gBS32->ConnectController, 4, (uint32_t)(uintptr_t)ControllerHandle, 0, dp32, (uint32_t)Recursive);
        if (st32 == 0) st_final = EFI_SUCCESS;
    }

    /* 2. Invoke all registered 64-bit EFI_DRIVER_BINDING_PROTOCOL instances (e.g. Quibble's ntfs.efi / btrfs.efi!) */
    for (int i = 0; i < MAX_PROTO64_ENTRIES; i++) {
        if (!gProtoDb[i].InUse || !guid_eq(&gProtoDb[i].Guid, &gGuidDriverBinding)) continue;
        EFI_DRIVER_BINDING_PROTOCOL_64 *drv = (EFI_DRIVER_BINDING_PROTOCOL_64 *)gProtoDb[i].Interface64;
        if (!drv || !drv->Supported || !drv->Start) continue;
        EFI_STATUS sup = drv->Supported(drv, ControllerHandle, RemainingDevicePath);
        if (!EFI_ERROR(sup)) {
            EFI_STATUS strt = drv->Start(drv, ControllerHandle, RemainingDevicePath);
            if (!EFI_ERROR(strt)) {
                st_final = EFI_SUCCESS;
            }
        }
    }

    return st_final;
}

static EFI_STATUS bs64_disconnect_controller(EFI_HANDLE ControllerHandle, EFI_HANDLE DriverImageHandle, EFI_HANDLE ChildHandle) {
    if (!ControllerHandle || (uintptr_t)ControllerHandle >= 0x64000000ULL) return EFI_INVALID_PARAMETER;
    uint32_t drv32 = ((uintptr_t)DriverImageHandle < 0x64000000ULL) ? (uint32_t)(uintptr_t)DriverImageHandle : 0;
    uint32_t ch32  = ((uintptr_t)ChildHandle < 0x64000000ULL) ? (uint32_t)(uintptr_t)ChildHandle : 0;
    return status_32_to_64(call32(gBS32->DisconnectController, 3, (uint32_t)(uintptr_t)ControllerHandle, drv32, ch32));
}

static EFI_STATUS bs64_get_next_monotonic_count(uint64_t *Count) {
    if (!Count) return EFI_INVALID_PARAMETER;
    gScratch->U64_A = 0;
    uint32_t st = call32(gBS32->GetNextMonotonicCount, 1, (uint32_t)(uintptr_t)&gScratch->U64_A);
    if (st == 0) *Count = gScratch->U64_A;
    return status_32_to_64(st);
}

static EFI_STATUS bs64_stall(UINTN Microseconds) {
    while (Microseconds > 0) {
        uint32_t chunk = (Microseconds > 0x7FFFFFFFULL) ? 0x7FFFFFFFU : (uint32_t)Microseconds;
        uint32_t st = call32(gBS32->Stall, 1, chunk);
        if (st != 0) return status_32_to_64(st);
        Microseconds -= chunk;
    }
    return EFI_SUCCESS;
}

static EFI_STATUS bs64_set_watchdog_timer(UINTN Timeout, uint64_t WatchdogCode, UINTN DataSize, CHAR16 *WatchdogData) {
    (void)DataSize; (void)WatchdogData;
    return status_32_to_64(call32(gBS32->SetWatchdogTimer, 5, (uint32_t)Timeout,
                                  (uint32_t)(WatchdogCode & 0xFFFFFFFFULL),
                                  (uint32_t)(WatchdogCode >> 32), 0, 0));
}

static EFI_STATUS bs64_calculate_crc32(void *Data, UINTN DataSize, uint32_t *Crc32) {
    if (!Data || !Crc32) return EFI_INVALID_PARAMETER;
    *Crc32 = efi_crc32(Data, (size_t)DataSize);
    return EFI_SUCCESS;
}

static void bs64_copy_mem(void *Destination, void *Source, UINTN Length) {
    uint8_t *d = (uint8_t *)Destination;
    const uint8_t *s = (const uint8_t *)Source;
    if (d < s || d >= s + Length) {
        for (UINTN i = 0; i < Length; i++) d[i] = s[i];
    } else {
        for (UINTN i = Length; i > 0; i--) d[i - 1] = s[i - 1];
    }
}

static void bs64_set_mem(void *Buffer, UINTN Size, uint8_t Value) {
    c64_memset(Buffer, Value, (size_t)Size);
}

/* =========================================================================
 * 64-Bit PE32+ Image Loader (LoadImage / StartImage / Exit / UnloadImage)
 * ========================================================================= */
#pragma pack(push, 1)
typedef struct {
    uint16_t Machine;
    uint16_t NumberOfSections;
    uint32_t TimeDateStamp;
    uint32_t PointerToSymbolTable;
    uint32_t NumberOfSymbols;
    uint16_t SizeOfOptionalHeader;
    uint16_t Characteristics;
} COFF_HDR64;

typedef struct { uint32_t VirtualAddress; uint32_t Size; } DATA_DIR64;

typedef struct {
    uint16_t Magic;
    uint8_t  MajorLinkerVersion, MinorLinkerVersion;
    uint32_t SizeOfCode, SizeOfInitializedData, SizeOfUninitializedData;
    uint32_t AddressOfEntryPoint, BaseOfCode;
    uint64_t ImageBase;
    uint32_t SectionAlignment, FileAlignment;
    uint16_t MajorOSVer, MinorOSVer, MajorImgVer, MinorImgVer, MajorSubVer, MinorSubVer;
    uint32_t Win32VersionValue, SizeOfImage, SizeOfHeaders, CheckSum;
    uint16_t Subsystem, DllCharacteristics;
    uint64_t StackRes, StackCom, HeapRes, HeapCom;
    uint32_t LoaderFlags, NumberOfRvaAndSizes;
    DATA_DIR64 DataDirectory[16];
} OPT_HDR64;

typedef struct {
    uint8_t  Name[8];
    uint32_t VirtualSize, VirtualAddress, SizeOfRawData, PointerToRawData;
    uint32_t PtrReloc, PtrLine;
    uint16_t NumReloc, NumLine;
    uint32_t Characteristics;
} SEC_HDR64;
#pragma pack(pop)

#define MAX_LOADED_IMAGES64 16
typedef struct {
    int                          InUse;
    EFI_HANDLE                   ImageHandle;
    EFI_LOADED_IMAGE_PROTOCOL_64 LoadedImage;
    EFI_IMAGE_ENTRY_POINT_64     EntryPoint;
    EFI_PHYSICAL_ADDRESS         AllocBase;
    UINTN                        AllocPages;
    uint64_t                     ExitJmpBuf[10]; /* rbx,rbp,rdi,rsi,r12..r15,rsp,rip */
    int                          Running;
    EFI_STATUS                   ExitStatus;
} IMAGE64_RECORD;

static IMAGE64_RECORD gImages64[MAX_LOADED_IMAGES64];

__attribute__((naked)) static int thunk_setjmp(uint64_t *buf) {
    __asm__ volatile (
        "movq %rbx,  0(%rcx)\n\t"
        "movq %rbp,  8(%rcx)\n\t"
        "movq %rdi, 16(%rcx)\n\t"
        "movq %rsi, 24(%rcx)\n\t"
        "movq %r12, 32(%rcx)\n\t"
        "movq %r13, 40(%rcx)\n\t"
        "movq %r14, 48(%rcx)\n\t"
        "movq %r15, 56(%rcx)\n\t"
        "leaq 8(%rsp), %rax\n\t"
        "movq %rax, 64(%rcx)\n\t"
        "movq (%rsp), %rax\n\t"
        "movq %rax, 72(%rcx)\n\t"
        "xorl %eax, %eax\n\t"
        "retq\n\t"
    );
}

__attribute__((naked)) static void thunk_longjmp(uint64_t *buf) {
    __asm__ volatile (
        "movq  0(%rcx), %rbx\n\t"
        "movq  8(%rcx), %rbp\n\t"
        "movq 16(%rcx), %rdi\n\t"
        "movq 24(%rcx), %rsi\n\t"
        "movq 32(%rcx), %r12\n\t"
        "movq 40(%rcx), %r13\n\t"
        "movq 48(%rcx), %r14\n\t"
        "movq 56(%rcx), %r15\n\t"
        "movq 64(%rcx), %rsp\n\t"
        "movl $1, %eax\n\t"
        "jmpq *72(%rcx)\n\t"
    );
}

static EFI_STATUS load_pe64_from_memory(
    const uint8_t            *raw,
    UINTN                     raw_size,
    EFI_HANDLE                parent_handle,
    EFI_HANDLE                device_handle,
    EFI_DEVICE_PATH_PROTOCOL *file_dp,
    EFI_DEVICE_PATH_PROTOCOL *full_dp,
    EFI_HANDLE               *out_handle
) {
    if (!raw || raw_size < 0x100 || raw[0] != 'M' || raw[1] != 'Z') return EFI_LOAD_ERROR;
    uint32_t pe_off = *(const uint32_t *)(raw + 0x3C);
    if ((UINTN)pe_off + 4 + sizeof(COFF_HDR64) + sizeof(OPT_HDR64) > raw_size) return EFI_LOAD_ERROR;
    if (raw[pe_off] != 'P' || raw[pe_off + 1] != 'E' || raw[pe_off + 2] != 0 || raw[pe_off + 3] != 0) return EFI_LOAD_ERROR;

    const COFF_HDR64 *coff = (const COFF_HDR64 *)(raw + pe_off + 4);
    const OPT_HDR64  *opt  = (const OPT_HDR64 *)(raw + pe_off + 4 + sizeof(COFF_HDR64));
    if (coff->Machine != 0x8664 || opt->Magic != 0x020B) return EFI_UNSUPPORTED;

    int slot = -1;
    for (int i = 0; i < MAX_LOADED_IMAGES64; i++) {
        if (!gImages64[i].InUse) { slot = i; break; }
    }
    if (slot < 0) return EFI_OUT_OF_RESOURCES;

    int code_type = (opt->Subsystem == 12) ? EfiRuntimeServicesCode :
                    (opt->Subsystem == 11) ? EfiBootServicesCode    : EfiLoaderCode;
    int data_type = (opt->Subsystem == 12) ? EfiRuntimeServicesData :
                    (opt->Subsystem == 11) ? EfiBootServicesData    : EfiLoaderData;

    UINTN pages = (opt->SizeOfImage + 4095ULL) / 4096ULL;
    EFI_PHYSICAL_ADDRESS base_phys = 0x7FFFFFFFULL;
    EFI_STATUS st = bs64_allocate_pages(AllocateMaxAddress, code_type, pages, &base_phys);
    if (EFI_ERROR(st)) {
        base_phys = 0xFFFFFFFFULL;
        st = bs64_allocate_pages(AllocateMaxAddress, code_type, pages, &base_phys);
        if (EFI_ERROR(st)) return st;
    }

    uint8_t *img = (uint8_t *)(uintptr_t)base_phys;
    c64_memset(img, 0, pages * 4096ULL);
    UINTN hdr_sz = (opt->SizeOfHeaders <= raw_size) ? opt->SizeOfHeaders : raw_size;
    c64_memcpy(img, raw, (size_t)hdr_sz);

    const SEC_HDR64 *secs = (const SEC_HDR64 *)((const uint8_t *)opt + coff->SizeOfOptionalHeader);
    for (uint16_t i = 0; i < coff->NumberOfSections; i++) {
        uint32_t rsz = secs[i].SizeOfRawData;
        uint32_t rof = secs[i].PointerToRawData;
        uint32_t va  = secs[i].VirtualAddress;
        if (rsz == 0) continue;
        if ((UINTN)rof + rsz > raw_size) rsz = ((UINTN)rof < raw_size) ? (uint32_t)(raw_size - rof) : 0;
        if (va + rsz <= opt->SizeOfImage && rsz > 0) {
            c64_memcpy(img + va, raw + rof, rsz);
        }
    }

    int64_t delta = (int64_t)base_phys - (int64_t)opt->ImageBase;
    if (delta != 0 && opt->NumberOfRvaAndSizes > 5 && opt->DataDirectory[5].Size > 0) {
        uint32_t rel_rva = opt->DataDirectory[5].VirtualAddress;
        uint32_t rel_sz  = opt->DataDirectory[5].Size;
        uint32_t pos = 0;
        while (pos + 8 <= rel_sz && rel_rva + pos + 8 <= opt->SizeOfImage) {
            uint32_t page_rva = *(uint32_t *)(img + rel_rva + pos);
            uint32_t blk_sz   = *(uint32_t *)(img + rel_rva + pos + 4);
            if (blk_sz < 8 || pos + blk_sz > rel_sz) break;
            uint32_t cnt = (blk_sz - 8) / 2;
            const uint16_t *ents = (const uint16_t *)(img + rel_rva + pos + 8);
            for (uint32_t j = 0; j < cnt; j++) {
                uint16_t type = ents[j] >> 12;
                uint16_t off  = ents[j] & 0x0FFFU;
                uint32_t tgt  = page_rva + off;
                if (type == 10 && tgt + 8 <= opt->SizeOfImage) {
                    uint64_t *p = (uint64_t *)(img + tgt);
                    *p = (uint64_t)((int64_t)(*p) + delta);
                } else if (type == 3 && tgt + 4 <= opt->SizeOfImage) {
                    uint32_t *p32 = (uint32_t *)(img + tgt);
                    *p32 = (uint32_t)((int32_t)(*p32) + (int32_t)delta);
                }
            }
            pos += blk_sz;
        }
    }

    IMAGE64_RECORD *rec = &gImages64[slot];
    c64_memset(rec, 0, sizeof(*rec));
    rec->InUse      = 1;
    rec->AllocBase  = base_phys;
    rec->AllocPages = pages;
    rec->EntryPoint = (EFI_IMAGE_ENTRY_POINT_64)(uintptr_t)(base_phys + opt->AddressOfEntryPoint);

    EFI_HANDLE h = NULL;
    rec->LoadedImage.Revision      = 0x1000;
    rec->LoadedImage.ParentHandle  = parent_handle;
    rec->LoadedImage.SystemTable   = gST64;
    rec->LoadedImage.DeviceHandle  = device_handle;
    rec->LoadedImage.FilePath      = file_dp;
    rec->LoadedImage.ImageBase     = (void *)(uintptr_t)base_phys;
    rec->LoadedImage.ImageSize     = opt->SizeOfImage;
    rec->LoadedImage.ImageCodeType = code_type;
    rec->LoadedImage.ImageDataType = data_type;

    (void)db_install_proto(&h, &gGuidLoadedImage, &rec->LoadedImage);
    if (full_dp) {
        (void)db_install_proto(&h, &gGuidLoadedImageDevicePath, full_dp);
    }
    rec->ImageHandle = h;
    *out_handle = h;
    return EFI_SUCCESS;
}

static EFI_STATUS read_file_from_volume(EFI_HANDLE vol_handle, const CHAR16 *path, uint8_t **out_buf, UINTN *out_size) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_64 *sfs = NULL;
    EFI_STATUS st = bs64_handle_protocol(vol_handle, (EFI_GUID *)&gGuidSimpleFileSystem, (void **)&sfs);
    if (EFI_ERROR(st) || !sfs) return EFI_NOT_FOUND;

    EFI_FILE_PROTOCOL_64 *root = NULL;
    st = sfs->OpenVolume(sfs, &root);
    if (EFI_ERROR(st) || !root) return st;

    EFI_FILE_PROTOCOL_64 *file = NULL;
    st = root->Open(root, &file, (CHAR16 *)path, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(st) || !file) {
        root->Close(root);
        return EFI_NOT_FOUND;
    }

    /* Measure file size via SetPosition(0xFFFFFFFFFFFFFFFF) + GetPosition */
    uint64_t fsize = 0;
    st = file->SetPosition(file, 0xFFFFFFFFFFFFFFFFULL);
    if (!EFI_ERROR(st)) st = file->GetPosition(file, &fsize);
    (void)file->SetPosition(file, 0);

    if (EFI_ERROR(st) || fsize == 0 || fsize > (64ULL * 1024ULL * 1024ULL)) {
        file->Close(file);
        root->Close(root);
        return EFI_LOAD_ERROR;
    }

    UINTN pages = ((UINTN)fsize + 4095ULL) / 4096ULL;
    EFI_PHYSICAL_ADDRESS phys = 0x7FFFFFFFULL;
    st = bs64_allocate_pages(AllocateMaxAddress, EfiBootServicesData, pages, &phys);
    if (EFI_ERROR(st)) {
        file->Close(file);
        root->Close(root);
        return st;
    }

    UINTN rd = (UINTN)fsize;
    st = file->Read(file, &rd, (void *)(uintptr_t)phys);
    file->Close(file);
    root->Close(root);
    if (EFI_ERROR(st)) {
        bs64_free_pages(phys, pages);
        return st;
    }

    *out_buf  = (uint8_t *)(uintptr_t)phys;
    *out_size = rd;
    return EFI_SUCCESS;
}

static EFI_STATUS bs64_load_image(
    BOOLEAN                   BootPolicy,
    EFI_HANDLE                ParentImageHandle,
    EFI_DEVICE_PATH_PROTOCOL *DevicePath,
    void                     *SourceBuffer,
    UINTN                     SourceSize,
    EFI_HANDLE               *ImageHandle
) {
    (void)BootPolicy;
    if (!ImageHandle) return EFI_INVALID_PARAMETER;

    EFI_HANDLE dev_handle = NULL;
    EFI_DEVICE_PATH_PROTOCOL *rem_dp = DevicePath;
    if (rem_dp) {
        (void)bs64_locate_device_path((EFI_GUID *)&gGuidSimpleFileSystem, &rem_dp, &dev_handle);
    }

    if (SourceBuffer && SourceSize > 0) {
        return load_pe64_from_memory((const uint8_t *)SourceBuffer, SourceSize,
                                     ParentImageHandle, dev_handle, rem_dp, DevicePath, ImageHandle);
    }

    /* Extract FILEPATH string from remaining DevicePath nodes */
    if (!dev_handle || !rem_dp) return EFI_NOT_FOUND;
    CHAR16 path_buf[512];
    size_t out_i = 0;
    const uint8_t *p = (const uint8_t *)rem_dp;
    for (int guard = 0; guard < 64; guard++) {
        uint16_t nlen = (uint16_t)p[2] | ((uint16_t)p[3] << 8);
        if (nlen < 4 || (p[0] == 0x7F && p[1] == 0xFF)) break;
        if (p[0] == 0x04 && p[1] == 0x04 && nlen > 4) {
            const CHAR16 *seg = (const CHAR16 *)(p + 4);
            size_t max_c = (nlen - 4) / sizeof(CHAR16);
            if (out_i > 0 && path_buf[out_i - 1] != L'\\' && seg[0] != L'\\' && out_i < 510) {
                path_buf[out_i++] = L'\\';
            }
            for (size_t k = 0; k < max_c && seg[k] != 0 && out_i < 510; k++) {
                path_buf[out_i++] = seg[k];
            }
        }
        p += nlen;
    }
    path_buf[out_i] = 0;
    if (out_i == 0) return EFI_NOT_FOUND;

    uint8_t *raw = NULL;
    UINTN    sz  = 0;
    EFI_STATUS st = read_file_from_volume(dev_handle, path_buf, &raw, &sz);
    if (EFI_ERROR(st)) return st;

    st = load_pe64_from_memory(raw, sz, ParentImageHandle, dev_handle,
                               make_filepath_dp(path_buf), DevicePath, ImageHandle);
    bs64_free_pages((EFI_PHYSICAL_ADDRESS)(uintptr_t)raw, (sz + 4095ULL) / 4096ULL);
    return st;
}

static EFI_STATUS bs64_start_image(EFI_HANDLE ImageHandle, UINTN *ExitDataSize, CHAR16 **ExitData) {
    if (ExitDataSize) *ExitDataSize = 0;
    if (ExitData) *ExitData = NULL;

    IMAGE64_RECORD *rec = NULL;
    for (int i = 0; i < MAX_LOADED_IMAGES64; i++) {
        if (gImages64[i].InUse && gImages64[i].ImageHandle == ImageHandle) {
            rec = &gImages64[i];
            break;
        }
    }
    if (!rec || !rec->EntryPoint) return EFI_INVALID_PARAMETER;

    rec->Running    = 1;
    rec->ExitStatus = EFI_SUCCESS;
    if (thunk_setjmp(rec->ExitJmpBuf) == 0) {
        rec->ExitStatus = rec->EntryPoint(ImageHandle, gST64);
    }
    rec->Running = 0;
    return rec->ExitStatus;
}

static EFI_STATUS bs64_exit(EFI_HANDLE ImageHandle, EFI_STATUS ExitStatus, UINTN ExitDataSize, CHAR16 *ExitData) {
    (void)ExitDataSize; (void)ExitData;
    for (int i = 0; i < MAX_LOADED_IMAGES64; i++) {
        if (gImages64[i].InUse && gImages64[i].ImageHandle == ImageHandle && gImages64[i].Running) {
            gImages64[i].ExitStatus = ExitStatus;
            thunk_longjmp(gImages64[i].ExitJmpBuf);
        }
    }
    return ExitStatus;
}

static EFI_STATUS bs64_unload_image(EFI_HANDLE ImageHandle) {
    for (int i = 0; i < MAX_LOADED_IMAGES64; i++) {
        if (gImages64[i].InUse && gImages64[i].ImageHandle == ImageHandle && !gImages64[i].Running) {
            bs64_free_pages(gImages64[i].AllocBase, gImages64[i].AllocPages);
            gImages64[i].InUse = 0;
            return EFI_SUCCESS;
        }
    }
    return EFI_UNSUPPORTED;
}

/* =========================================================================
 * ExitBootServices: Fire 64-bit EBS callbacks, shut down 32-bit BS cleanly
 * with NO allocations (preserving MapKey!), hand off to pure 64-bit rt64!
 * ========================================================================= */
static EFI_STATUS bs64_exit_boot_services(EFI_HANDLE ImageHandle, UINTN MapKey) {
    (void)ImageHandle;
    dbg_puts("[THUNK] ExitBootServices called! MapKey=");
    dbg_hex64(MapKey);
    dbg_puts("\r\n");

    /* Fire registered 64-bit EVT_SIGNAL_EXIT_BOOT_SERVICES callbacks first
     * ONLY on first attempt, before calling 32-bit ExitBootServices.
     * Note: UEFI callbacks at EBS must not allocate memory; if winload retries
     * GetMemoryMap + ExitBootServices, callbacks only fire once if needed. */
    for (uint32_t i = 0; i < gCustomEventCount; i++) {
        if (gCustomEvents[i].Event &&
            gCustomEvents[i].Type == EVT_SIGNAL_EXIT_BOOT_SERVICES &&
            gCustomEvents[i].NotifyFn && !gCustomEvents[i].Signaled) {
            gCustomEvents[i].Signaled = 1;
            gCustomEvents[i].NotifyFn(gCustomEvents[i].Event, gCustomEvents[i].NotifyCtx);
        }
    }

    /* Call 32-bit BS->ExitBootServices(gCtx->ImageHandle32, (uint32_t)MapKey) with STI suppressed! */
    gCtx->Call32NoSti = 1;
    uint32_t st32 = call32(gBS32->ExitBootServices, 2, gCtx->ImageHandle32, (uint32_t)MapKey);
    if (st32 != 0) {
        gCtx->Call32NoSti = 0;
        dbg_puts("[THUNK] 32-bit ExitBootServices returned retry status=");
        dbg_hex64(st32);
        dbg_puts("\r\n");
        return status_32_to_64(st32);
    }

    gCtx->ExitBootServicesDone = 1;
    dbg_puts("[THUNK] ExitBootServices SUCCEEDED! 32-bit BIOS retired; pure 64-bit rt64 active.\r\n");
    return EFI_SUCCESS;
}

/* =========================================================================
 * NVRAM Snapshot (32-bit BIOS -> 64-bit rt64 RAM Cache at Startup)
 * ========================================================================= */
static void sync_nvram_from_32bit_bios(void) {
    if (!gRT32 || !gRT32->GetNextVariableName || !gRT32->GetVariable || !gST64 || !gST64->RuntimeServices) {
        return;
    }
    dbg_puts("[THUNK] gRT32="); dbg_hex64((uint64_t)(uintptr_t)gRT32);
    dbg_puts(" Sig="); dbg_hex64(gRT32->Hdr.Signature);
    dbg_puts(" GetNextVar="); dbg_hex64(gRT32->GetNextVariableName);
    dbg_puts(" FwCr0="); dbg_hex64(gCtx->Fw32Cr0);
    dbg_puts(" FwCr4="); dbg_hex64(gCtx->Fw32Cr4);
    dbg_puts(" FwEfl="); dbg_hex64(gCtx->Fw32Eflags);
    dbg_puts("\r\n");

    CHAR16 *name_buf = gScratch->StrBuf;
    uint8_t *val_buf = gScratch->Bounce;
    name_buf[0] = 0;
    c64_memset(&gScratch->GuidA, 0, sizeof(EFI_GUID));

    uint32_t copied = 0;
    for (int guard = 0; guard < 512; guard++) {
        gScratch->U32_A = 4096U; /* VariableNameSize bytes */
        uint32_t st = call32(gRT32->GetNextVariableName, 3,
                             (uint32_t)(uintptr_t)&gScratch->U32_A,
                             (uint32_t)(uintptr_t)name_buf,
                             (uint32_t)(uintptr_t)&gScratch->GuidA);
        if (st != 0) break;

        gScratch->U32_B = 0;      /* Attributes */
        gScratch->U32_C = 32768U; /* DataSize */
        gScratch->GuidB = gScratch->GuidA;
        uint32_t gst = call32(gRT32->GetVariable, 5,
                              (uint32_t)(uintptr_t)name_buf,
                              (uint32_t)(uintptr_t)&gScratch->GuidB,
                              (uint32_t)(uintptr_t)&gScratch->U32_B,
                              (uint32_t)(uintptr_t)&gScratch->U32_C,
                              (uint32_t)(uintptr_t)val_buf);
        if (gst == 0 && gScratch->U32_C > 0) {
            (void)gST64->RuntimeServices->SetVariable(name_buf, &gScratch->GuidA,
                                                      gScratch->U32_B, gScratch->U32_C, val_buf);
            copied++;
        }
    }
    dbg_puts("[THUNK] Snapshotted ");
    dbg_hex64(copied);
    dbg_puts(" NVRAM variables from 32-bit UEFI into 64-bit Runtime cache.\r\n");
}

/* =========================================================================
 * ACPI Inspection & Dynamic Bay Trail PMIC (_HRV 0x02 -> 0x03) Quirk Fixer
 * ========================================================================= */
#pragma pack(push, 1)
typedef struct {
    char     Signature[8];
    uint8_t  Checksum;
    char     OemId[6];
    uint8_t  Revision;
    uint32_t RsdtAddress;
    uint32_t Length;
    uint64_t XsdtAddress;
    uint8_t  ExtendedChecksum;
    uint8_t  Reserved[3];
} ACPI_RSDP;

typedef struct {
    char     Signature[4];
    uint32_t Length;
    uint8_t  Revision;
    uint8_t  Checksum;
    char     OemId[6];
    char     OemTableId[8];
    uint32_t OemRevision;
    uint32_t CreatorId;
    uint32_t CreatorRevision;
} ACPI_SDT_HDR;
#pragma pack(pop)

static uint8_t acpi_sum8(const void *p, size_t len) {
    const uint8_t *b = (const uint8_t *)p;
    uint8_t s = 0;
    for (size_t i = 0; i < len; i++) s = (uint8_t)(s + b[i]);
    return s;
}

static void inspect_and_patch_acpi(void) {
    ACPI_RSDP *rsdp = NULL;
    int idx_acpi20 = -1, idx_acpi10 = -1;
    for (UINTN i = 0; i < gST64->NumberOfTableEntries; i++) {
        if (guid_eq(&gRtStBlock->CfgTables[i].VendorGuid, &gGuidAcpi20Table)) {
            idx_acpi20 = (int)i;
            rsdp = (ACPI_RSDP *)gRtStBlock->CfgTables[i].VendorTable;
        } else if (guid_eq(&gRtStBlock->CfgTables[i].VendorGuid, &gGuidAcpi10Table)) {
            idx_acpi10 = (int)i;
            if (!rsdp) rsdp = (ACPI_RSDP *)gRtStBlock->CfgTables[i].VendorTable;
        }
    }
    if (!rsdp) return;

    ACPI_SDT_HDR *xsdt = (rsdp->Revision >= 2 && rsdp->XsdtAddress)
                         ? (ACPI_SDT_HDR *)(uintptr_t)rsdp->XsdtAddress : NULL;
    ACPI_SDT_HDR *rsdt = rsdp->RsdtAddress
                         ? (ACPI_SDT_HDR *)(uintptr_t)rsdp->RsdtAddress : NULL;

    uint8_t *facp = NULL;
    if (xsdt && xsdt->Length >= sizeof(ACPI_SDT_HDR)) {
        size_t n = (xsdt->Length - sizeof(ACPI_SDT_HDR)) / 8;
        const uint64_t *ptrs = (const uint64_t *)((const uint8_t *)xsdt + sizeof(ACPI_SDT_HDR));
        for (size_t i = 0; i < n; i++) {
            ACPI_SDT_HDR *t = (ACPI_SDT_HDR *)(uintptr_t)ptrs[i];
            if (t && t->Signature[0]=='F' && t->Signature[1]=='A' && t->Signature[2]=='C' && t->Signature[3]=='P') {
                facp = (uint8_t *)t;
                break;
            }
        }
    } else if (rsdt && rsdt->Length >= sizeof(ACPI_SDT_HDR)) {
        size_t n = (rsdt->Length - sizeof(ACPI_SDT_HDR)) / 4;
        const uint32_t *ptrs = (const uint32_t *)((const uint8_t *)rsdt + sizeof(ACPI_SDT_HDR));
        for (size_t i = 0; i < n; i++) {
            ACPI_SDT_HDR *t = (ACPI_SDT_HDR *)(uintptr_t)ptrs[i];
            if (t && t->Signature[0]=='F' && t->Signature[1]=='A' && t->Signature[2]=='C' && t->Signature[3]=='P') {
                facp = (uint8_t *)t;
                break;
            }
        }
    }
    if (!facp) return;

    ACPI_SDT_HDR *facp_hdr = (ACPI_SDT_HDR *)facp;
    if (facp_hdr->Length >= 68 && gRtData) {
        gRtData->AcpiPm1aCntPort = (uint16_t)(*(uint32_t *)(facp + 64));
        if (facp_hdr->Length >= 72) {
            gRtData->AcpiPm1bCntPort = (uint16_t)(*(uint32_t *)(facp + 68));
        }
        gRtData->AcpiSlpTypS5a = 7; /* Safe default for Intel ICH/SoC if _S5 absent */
        gRtData->AcpiSlpTypS5b = 7;
    }

    uint64_t dsdt_addr = 0;
    if (facp_hdr->Length >= 148 && *(uint64_t *)(facp + 140) != 0) {
        dsdt_addr = *(uint64_t *)(facp + 140);
    } else if (facp_hdr->Length >= 44) {
        dsdt_addr = *(uint32_t *)(facp + 40);
    }
    if (!dsdt_addr) return;

    ACPI_SDT_HDR *dsdt = (ACPI_SDT_HDR *)(uintptr_t)dsdt_addr;
    if (dsdt->Length < 64 || dsdt->Length > (1024U * 1024U)) return;
    const uint8_t *db = (const uint8_t *)dsdt;

    /* Extract _S5_ sleep type if present in DSDT: "_S5_" followed by PackageOp (0x12) */
    for (uint32_t i = 36; i + 12 < dsdt->Length; i++) {
        if (db[i]=='_' && db[i+1]=='S' && db[i+2]=='5' && db[i+3]=='_') {
            for (uint32_t k = i + 4; k < i + 10 && k + 2 < dsdt->Length; k++) {
                if (db[k] == 0x12) { /* PackageOp: PkgLength, NumElements, [0x0A] ValA */
                    uint32_t p = k + 3;
                    if (db[p] == 0x0A) p++;
                    if (p < dsdt->Length && gRtData) {
                        gRtData->AcpiSlpTypS5a = db[p] & 0x7U;
                        gRtData->AcpiSlpTypS5b = gRtData->AcpiSlpTypS5a;
                    }
                    break;
                }
            }
            break;
        }
    }

    /* Scan DSDT for 32-bit Bay Trail PMICs (INT33F4 / INT33FD / INT33F5) with Name(_HRV, 0x02) */
    int needs_pmic_patch = 0;
    for (uint32_t i = 36; i + 16 < dsdt->Length; i++) {
        if (db[i]=='I' && db[i+1]=='N' && db[i+2]=='T' && db[i+3]=='3' && db[i+4]=='3' && db[i+5]=='F' &&
            (db[i+6]=='4' || db[i+6]=='D' || db[i+6]=='5')) {
            uint32_t lim = (i + 128 < dsdt->Length) ? (i + 128) : (dsdt->Length - 7);
            for (uint32_t k = i + 7; k < lim; k++) {
                if (db[k]==0x08 && db[k+1]=='_' && db[k+2]=='H' && db[k+3]=='R' && db[k+4]=='V' &&
                    db[k+5]==0x0A && db[k+6]==0x02) {
                    needs_pmic_patch = 1;
                    break;
                }
            }
        }
    }

    if (!needs_pmic_patch) return;

    /* Clone DSDT, FACP, XSDT/RSDT, and RSDP into EfiACPIReclaimMemory (< 4 GiB) and bump _HRV 2->3 */
    uint32_t dsdt_pages = (dsdt->Length + 4095U) / 4096U;
    uint32_t new_dsdt_phys = alloc_low_pages(EfiACPIReclaimMemory, dsdt_pages);
    uint32_t meta_phys     = alloc_low_pages(EfiACPIReclaimMemory, 2);
    if (!new_dsdt_phys || !meta_phys) return;

    uint8_t *nd = (uint8_t *)(uintptr_t)new_dsdt_phys;
    c64_memcpy(nd, dsdt, dsdt->Length);
    for (uint32_t i = 36; i + 16 < dsdt->Length; i++) {
        if (nd[i]=='I' && nd[i+1]=='N' && nd[i+2]=='T' && nd[i+3]=='3' && nd[i+4]=='3' && nd[i+5]=='F' &&
            (nd[i+6]=='4' || nd[i+6]=='D' || nd[i+6]=='5')) {
            uint32_t lim = (i + 128 < dsdt->Length) ? (i + 128) : (dsdt->Length - 7);
            for (uint32_t k = i + 7; k < lim; k++) {
                if (nd[k]==0x08 && nd[k+1]=='_' && nd[k+2]=='H' && nd[k+3]=='R' && nd[k+4]=='V' &&
                    nd[k+5]==0x0A && nd[k+6]==0x02) {
                    nd[k+6] = 0x03;
                    dbg_puts("[THUNK] Auto-patched Bay Trail PMIC _HRV 0x02 -> 0x03 in DSDT!\r\n");
                    break;
                }
            }
        }
    }
    ((ACPI_SDT_HDR *)nd)->Checksum = 0;
    ((ACPI_SDT_HDR *)nd)->Checksum = (uint8_t)(0U - acpi_sum8(nd, dsdt->Length));

    uint8_t *nf = (uint8_t *)(uintptr_t)meta_phys;
    c64_memcpy(nf, facp, facp_hdr->Length);
    *(uint32_t *)(nf + 40) = new_dsdt_phys;
    if (facp_hdr->Length >= 148) *(uint64_t *)(nf + 140) = (uint64_t)new_dsdt_phys;
    ((ACPI_SDT_HDR *)nf)->Checksum = 0;
    ((ACPI_SDT_HDR *)nf)->Checksum = (uint8_t)(0U - acpi_sum8(nf, facp_hdr->Length));

    ACPI_RSDP *nr = (ACPI_RSDP *)(uintptr_t)(meta_phys + 1024U);
    c64_memcpy(nr, rsdp, (rsdp->Revision >= 2 && rsdp->Length >= 36) ? 36 : 20);

    if (rsdt && rsdt->Length <= 1024U) {
        ACPI_SDT_HDR *nrsdt = (ACPI_SDT_HDR *)(uintptr_t)(meta_phys + 2048U);
        c64_memcpy(nrsdt, rsdt, rsdt->Length);
        uint32_t *ents = (uint32_t *)((uint8_t *)nrsdt + sizeof(ACPI_SDT_HDR));
        size_t n = (nrsdt->Length - sizeof(ACPI_SDT_HDR)) / 4;
        for (size_t i = 0; i < n; i++) {
            ACPI_SDT_HDR *t = (ACPI_SDT_HDR *)(uintptr_t)ents[i];
            if (t && t->Signature[0]=='F' && t->Signature[1]=='A' && t->Signature[2]=='C' && t->Signature[3]=='P') {
                ents[i] = meta_phys;
            }
        }
        nrsdt->Checksum = 0;
        nrsdt->Checksum = (uint8_t)(0U - acpi_sum8(nrsdt, nrsdt->Length));
        nr->RsdtAddress = meta_phys + 2048U;
    }

    if (xsdt && xsdt->Length <= 2048U) {
        ACPI_SDT_HDR *nxsdt = (ACPI_SDT_HDR *)(uintptr_t)(meta_phys + 4096U);
        c64_memcpy(nxsdt, xsdt, xsdt->Length);
        uint64_t *ents = (uint64_t *)((uint8_t *)nxsdt + sizeof(ACPI_SDT_HDR));
        size_t n = (nxsdt->Length - sizeof(ACPI_SDT_HDR)) / 8;
        for (size_t i = 0; i < n; i++) {
            ACPI_SDT_HDR *t = (ACPI_SDT_HDR *)(uintptr_t)ents[i];
            if (t && t->Signature[0]=='F' && t->Signature[1]=='A' && t->Signature[2]=='C' && t->Signature[3]=='P') {
                ents[i] = (uint64_t)meta_phys;
            }
        }
        nxsdt->Checksum = 0;
        nxsdt->Checksum = (uint8_t)(0U - acpi_sum8(nxsdt, nxsdt->Length));
        nr->XsdtAddress = (uint64_t)(meta_phys + 4096U);
    }

    con64_print(L"[+] Auto-patched Bay Trail PMIC _HRV (0x02 -> 0x03) in DSDT\r\n");

    nr->Checksum = 0;
    nr->Checksum = (uint8_t)(0U - acpi_sum8(nr, 20));
    if (nr->Revision >= 2) {
        nr->ExtendedChecksum = 0;
        nr->ExtendedChecksum = (uint8_t)(0U - acpi_sum8(nr, 36));
    }

    if (idx_acpi20 >= 0) gRtStBlock->CfgTables[idx_acpi20].VendorTable = nr;
    if (idx_acpi10 >= 0) gRtStBlock->CfgTables[idx_acpi10].VendorTable = nr;
    gST64->Hdr.CRC32 = 0;
    gST64->Hdr.CRC32 = efi_crc32(gST64, gST64->Hdr.HeaderSize);
}

/* =========================================================================
 * Automatic 64-Bit Payload Finder & Chainloader
 * ========================================================================= */
static const CHAR16 *gQuibbleCandidates[] = {
    L"\\EFI\\quibble\\quibble.efi",
    L"\\efi\\quibble\\quibble.efi",
};

static const CHAR16 *gCandidatePayloads[] = {
    L"\\EFI\\Microsoft\\Boot\\bootmgfw_x64.efi",
    L"\\efi\\microsoft\\boot\\bootmgfw_x64.efi",
    L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi",
    L"\\efi\\microsoft\\boot\\bootmgfw.efi",
    L"\\EFI\\BOOT\\BOOTX64_REAL.EFI",
    L"\\EFI\\BOOT\\BOOTX64.EFI",
    L"\\efi\\boot\\bootx64.efi",
    L"\\EFI\\BOOT\\grubx64.efi",
    L"\\EFI\\BOOT\\test_payload_x64.efi",
};

static int volume_pe64_exists(EFI_HANDLE vol_handle, const CHAR16 *path) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_64 *sfs = NULL;
    if (EFI_ERROR(bs64_handle_protocol(vol_handle, (EFI_GUID *)&gGuidSimpleFileSystem, (void **)&sfs)) || !sfs)
        return 0;
    EFI_FILE_PROTOCOL_64 *root = NULL;
    if (EFI_ERROR(sfs->OpenVolume(sfs, &root)) || !root)
        return 0;
    EFI_FILE_PROTOCOL_64 *file = NULL;
    EFI_STATUS st = root->Open(root, &file, (CHAR16 *)path, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(st) || !file) {
        root->Close(root);
        return 0;
    }
    uint8_t hdr[512];
    UINTN rd = sizeof(hdr);
    c64_memset(hdr, 0, sizeof(hdr));
    st = file->Read(file, &rd, hdr);
    file->Close(file);
    root->Close(root);
    if (EFI_ERROR(st) || rd < 0x44 || hdr[0] != 'M' || hdr[1] != 'Z')
        return 0;
    uint32_t pe_off = (uint32_t)hdr[0x3C] | ((uint32_t)hdr[0x3D] << 8) |
                      ((uint32_t)hdr[0x3E] << 16) | ((uint32_t)hdr[0x3F] << 24);
    if (pe_off + 6 > rd)
        return 0;
    if (hdr[pe_off] != 'P' || hdr[pe_off + 1] != 'E' || hdr[pe_off + 2] != 0 || hdr[pe_off + 3] != 0)
        return 0;
    uint16_t mach = (uint16_t)hdr[pe_off + 4] | ((uint16_t)hdr[pe_off + 5] << 8);
    return (mach == 0x8664U) ? 1 : 0;
}

static int dp_contains_ascii_ci(const EFI_DEVICE_PATH_PROTOCOL *dp, const char *needle) {
    if (!dp || !needle) return 0;
    const uint8_t *p = (const uint8_t *)dp;
    size_t nlen_s = 0;
    while (needle[nlen_s]) nlen_s++;
    if (nlen_s == 0) return 0;

    for (int guard = 0; guard < 32; guard++) {
        uint16_t len = (uint16_t)p[2] | ((uint16_t)p[3] << 8);
        if (len < 4 || (p[0] == 0x7F && p[1] == 0xFF)) break;
        if (p[0] == 0x04 && p[1] == 0x04 && len > 4) {
            const CHAR16 *w = (const CHAR16 *)(p + 4);
            size_t wcnt = (len - 4) / sizeof(CHAR16);
            for (size_t i = 0; i + nlen_s <= wcnt && w[i] != 0; i++) {
                size_t k = 0;
                for (; k < nlen_s; k++) {
                    char c1 = (char)(w[i + k] & 0xFFU);
                    char c2 = needle[k];
                    if (c1 >= 'A' && c1 <= 'Z') c1 = (char)(c1 - 'A' + 'a');
                    if (c2 >= 'A' && c2 <= 'Z') c2 = (char)(c2 - 'A' + 'a');
                    if (c1 != c2) break;
                }
                if (k == nlen_s) return 1;
            }
        }
        p += len;
    }
    return 0;
}

/* Returns 1 for Quibble, 2 for Microsoft/standard bootloader */
static int prompt_dual_boot_choice(int default_choice) {
    con64_print(L"\r\n============================================================\r\n");
    con64_print(L" EfiThunk32to64 Boot Selector (32-bit UEFI -> 64-bit OS)\r\n");
    con64_print(L"============================================================\r\n");
    con64_print(L"  [1] Quibble Open-Source Windows Kernel Loader (quibble.efi)\r\n");
    con64_print(L"  [2] Microsoft Windows Boot Manager (bootmgfw.efi)\r\n\r\n");
    con64_print(default_choice == 1
                ? L"Press [1] or [2] (auto-booting [1] Quibble in 3 seconds)...\r\n"
                : L"Press [1] or [2] (auto-booting [2] Windows Boot Manager in 3 seconds)...\r\n");

    if (gST64 && gST64->ConIn) {
        EFI_INPUT_KEY key;
        /* Drain stale keystrokes */
        while (!EFI_ERROR(gST64->ConIn->ReadKeyStroke(gST64->ConIn, &key))) {}

        for (int tick = 0; tick < 30; tick++) {
            if (!EFI_ERROR(gST64->ConIn->ReadKeyStroke(gST64->ConIn, &key))) {
                if (key.UnicodeChar == L'1') return 1;
                if (key.UnicodeChar == L'2') return 2;
                if (key.UnicodeChar == L'\r' || key.UnicodeChar == L'\n') return default_choice;
            }
            (void)bs64_stall(100000ULL); /* 100 ms */
        }
    }
    return default_choice;
}

static EFI_STATUS try_boot_from_volume(EFI_HANDLE vol_handle, const CHAR16 *path);

static int volume_flag_exists(EFI_HANDLE vol_handle, const CHAR16 *path) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_64 *sfs = NULL;
    if (EFI_ERROR(bs64_handle_protocol(vol_handle, (EFI_GUID *)&gGuidSimpleFileSystem, (void **)&sfs)) || !sfs)
        return 0;
    EFI_FILE_PROTOCOL_64 *root = NULL;
    if (EFI_ERROR(sfs->OpenVolume(sfs, &root)) || !root)
        return 0;
    EFI_FILE_PROTOCOL_64 *file = NULL;
    EFI_STATUS st = root->Open(root, &file, (CHAR16 *)path, EFI_FILE_MODE_READ, 0);
    if (!EFI_ERROR(st) && file) {
        file->Close(file);
        root->Close(root);
        return 1;
    }
    root->Close(root);
    return 0;
}

static EFI_STATUS boot_candidates_on_volume(EFI_HANDLE vol_handle, int force_quibble) {
    const CHAR16 *quib_path = NULL;
    for (size_t i = 0; i < sizeof(gQuibbleCandidates) / sizeof(gQuibbleCandidates[0]); i++) {
        if (volume_pe64_exists(vol_handle, gQuibbleCandidates[i])) {
            quib_path = gQuibbleCandidates[i];
            break;
        }
    }

    const CHAR16 *std_path = NULL;
    size_t num_cands = sizeof(gCandidatePayloads) / sizeof(gCandidatePayloads[0]);
    for (size_t c = 0; c < num_cands; c++) {
        if (volume_pe64_exists(vol_handle, gCandidatePayloads[c])) {
            std_path = gCandidatePayloads[c];
            break;
        }
    }

    if (!quib_path && !std_path) return EFI_NOT_FOUND;

    if (quib_path && (force_quibble || !std_path)) {
        EFI_STATUS st = try_boot_from_volume(vol_handle, quib_path);
        if (st == EFI_SUCCESS) return EFI_SUCCESS;
    } else if (quib_path && std_path) {
        int def_choice = volume_flag_exists(vol_handle, L"\\EFI\\quibble\\default_windows.cfg") ? 2 : 1;
        int choice = prompt_dual_boot_choice(def_choice);
        if (choice == 1) {
            EFI_STATUS st = try_boot_from_volume(vol_handle, quib_path);
            if (st == EFI_SUCCESS) return EFI_SUCCESS;
            con64_print(L"[!] Quibble returned/aborted; falling back to Microsoft Boot Manager...\r\n");
        }
    }

    for (size_t c = 0; c < num_cands; c++) {
        if (!volume_pe64_exists(vol_handle, gCandidatePayloads[c])) continue;
        EFI_STATUS st = try_boot_from_volume(vol_handle, gCandidatePayloads[c]);
        if (st == EFI_SUCCESS) return EFI_SUCCESS;
    }
    return EFI_NOT_FOUND;
}

static EFI_STATUS try_boot_from_volume(EFI_HANDLE vol_handle, const CHAR16 *path) {
    uint8_t *raw = NULL;
    UINTN    sz  = 0;
    EFI_STATUS st = read_file_from_volume(vol_handle, path, &raw, &sz);
    if (EFI_ERROR(st)) return st;

    dbg_puts("[THUNK] Found 64-bit payload ");
    dbg_str16(path);
    dbg_puts(" (size="); dbg_hex64(sz); dbg_puts(")\r\n");

    con64_print(L"[+] Loading 64-bit UEFI payload: ");
    con64_print(path);
    con64_print(L"\r\n");

    EFI_DEVICE_PATH_PROTOCOL *vol_dp = NULL;
    (void)bs64_handle_protocol(vol_handle, (EFI_GUID *)&gGuidDevicePath, (void **)&vol_dp);
    EFI_DEVICE_PATH_PROTOCOL *file_dp = make_filepath_dp(path);
    EFI_DEVICE_PATH_PROTOCOL *full_dp = concat_dp(vol_dp, file_dp);

    EFI_HANDLE img_handle = NULL;
    st = load_pe64_from_memory(raw, sz, (EFI_HANDLE)(uintptr_t)gCtx->ImageHandle32,
                               vol_handle, file_dp, full_dp, &img_handle);
    bs64_free_pages((EFI_PHYSICAL_ADDRESS)(uintptr_t)raw, (sz + 4095ULL) / 4096ULL);
    if (EFI_ERROR(st)) {
        dbg_puts("[THUNK] load_pe64_from_memory failed: "); dbg_hex64(st); dbg_puts("\r\n");
        return st;
    }

    dbg_puts("[THUNK] Starting 64-bit payload ImageHandle="); dbg_hex64((uint64_t)(uintptr_t)img_handle); dbg_puts("...\r\n");
    st = bs64_start_image(img_handle, NULL, NULL);
    dbg_puts("[THUNK] Payload returned status="); dbg_hex64(st); dbg_puts("\r\n");
    return st;
}

/* =========================================================================
 * Core64 Entry Point (invoked in 64-bit Long Mode by switch32to64.S)
 * ========================================================================= */
EFI_STATUS core64_entry(THUNK_CONTEXT *ctx) {
    gCtx    = ctx;
    gST32   = (EFI_SYSTEM_TABLE_32 *)(uintptr_t)ctx->SystemTable32;
    gBS32   = (EFI_BOOT_SERVICES_32 *)(uintptr_t)gST32->BootServices;
    gRT32   = (EFI_RUNTIME_SERVICES_32 *)(uintptr_t)gST32->RuntimeServices;
    gRtData = (RT64_SHARED_DATA *)(uintptr_t)ctx->Rt64DataAddr;

    init_debug_idt64();
    dbg_puts("[THUNK] Entered core64_entry in 64-bit Long Mode!\r\n");

    /* 1. Allocate < 2 GiB THUNK_LOW_SCRATCH buffer */
    uint32_t scratch_pages = ((uint32_t)sizeof(THUNK_LOW_SCRATCH) + 4095U) / 4096U;
    uint32_t scratch_phys  = alloc_low_pages(EfiBootServicesData, scratch_pages);
    if (!scratch_phys) return EFI_OUT_OF_RESOURCES;
    gScratch = (THUNK_LOW_SCRATCH *)(uintptr_t)scratch_phys;

    /* 2. Allocate RUNTIME_ST64_BLOCK in EfiRuntimeServicesData */
    uint32_t st_pages = ((uint32_t)sizeof(RUNTIME_ST64_BLOCK) + 4095U) / 4096U;
    uint32_t st_phys  = alloc_low_pages(EfiRuntimeServicesData, st_pages);
    if (!st_phys) return EFI_OUT_OF_RESOURCES;
    gRtStBlock = (RUNTIME_ST64_BLOCK *)(uintptr_t)st_phys;
    gST64      = &gRtStBlock->ST64;
    gRtData->SystemTable64Addr = (uint64_t)st_phys;

    /* 3. Initialize pure 64-bit Runtime Services module (rt64) */
    RT64_INIT_FN rt_init = (RT64_INIT_FN)(uintptr_t)ctx->Rt64EntryAddr;
    EFI_STATUS st = rt_init(gRtData);
    if (EFI_ERROR(st)) return st;

    /* 4. Populate EFI_BOOT_SERVICES_64 */
    c64_memset(&gBS64, 0, sizeof(gBS64));
    /* EFI_BOOT_SERVICES_SIGNATURE = 0x56524553544f4f42 ('BOOTSERV') */
    gBS64.Hdr.Signature  = 0x56524553544f4f42ULL;
    gBS64.Hdr.Revision   = 0x00020046U; /* UEFI 2.70 */
    gBS64.Hdr.HeaderSize = (uint32_t)sizeof(EFI_BOOT_SERVICES_64);

    gBS64.RaiseTPL                              = bs64_raise_tpl;
    gBS64.RestoreTPL                            = bs64_restore_tpl;
    gBS64.AllocatePages                         = bs64_allocate_pages;
    gBS64.FreePages                             = bs64_free_pages;
    gBS64.GetMemoryMap                          = bs64_get_memory_map;
    gBS64.AllocatePool                          = bs64_allocate_pool;
    gBS64.FreePool                              = bs64_free_pool;
    gBS64.CreateEvent                           = bs64_create_event;
    gBS64.SetTimer                              = bs64_set_timer;
    gBS64.WaitForEvent                          = bs64_wait_for_event;
    gBS64.SignalEvent                           = bs64_signal_event;
    gBS64.CloseEvent                            = bs64_close_event;
    gBS64.CheckEvent                            = bs64_check_event;
    gBS64.InstallProtocolInterface              = bs64_install_protocol_interface;
    gBS64.ReinstallProtocolInterface            = bs64_reinstall_protocol_interface;
    gBS64.UninstallProtocolInterface            = bs64_uninstall_protocol_interface;
    gBS64.HandleProtocol                        = bs64_handle_protocol;
    gBS64.RegisterProtocolNotify                = bs64_register_protocol_notify;
    gBS64.LocateHandle                          = bs64_locate_handle;
    gBS64.LocateDevicePath                      = bs64_locate_device_path;
    gBS64.InstallConfigurationTable             = bs64_install_configuration_table;
    gBS64.LoadImage                             = bs64_load_image;
    gBS64.StartImage                            = bs64_start_image;
    gBS64.Exit                                  = bs64_exit;
    gBS64.UnloadImage                           = bs64_unload_image;
    gBS64.ExitBootServices                      = bs64_exit_boot_services;
    gBS64.GetNextMonotonicCount                 = bs64_get_next_monotonic_count;
    gBS64.Stall                                 = bs64_stall;
    gBS64.SetWatchdogTimer                      = bs64_set_watchdog_timer;
    gBS64.ConnectController                     = bs64_connect_controller;
    gBS64.DisconnectController                  = bs64_disconnect_controller;
    gBS64.OpenProtocol                          = bs64_open_protocol;
    gBS64.CloseProtocol                         = bs64_close_protocol;
    gBS64.OpenProtocolInformation               = bs64_open_protocol_information;
    gBS64.ProtocolsPerHandle                    = bs64_protocols_per_handle;
    gBS64.LocateHandleBuffer                    = bs64_locate_handle_buffer;
    gBS64.LocateProtocol                        = bs64_locate_protocol;
    gBS64.InstallMultipleProtocolInterfaces     = bs64_install_multiple_protocol_interfaces;
    gBS64.UninstallMultipleProtocolInterfaces   = bs64_uninstall_multiple_protocol_interfaces;
    gBS64.CalculateCrc32                        = bs64_calculate_crc32;
    gBS64.CopyMem                               = bs64_copy_mem;
    gBS64.SetMem                                = bs64_set_mem;
    gBS64.CreateEventEx                         = bs64_create_event_ex;
    gBS64.Hdr.CRC32 = efi_crc32(&gBS64, gBS64.Hdr.HeaderSize);

    /* 5. Populate EFI_SYSTEM_TABLE_64 & ConfigurationTable (filtering 32-bit MemAttr tables) */
    /* EFI_SYSTEM_TABLE_SIGNATURE = 0x5453595320494249 ('IBI SYST') */
    gST64->Hdr.Signature  = 0x5453595320494249ULL;
    gST64->Hdr.Revision   = 0x00020046U;
    gST64->Hdr.HeaderSize = (uint32_t)sizeof(EFI_SYSTEM_TABLE_64);

    const CHAR16 *fw_str = gST32->FirmwareVendor
                           ? (const CHAR16 *)(uintptr_t)gST32->FirmwareVendor
                           : L"EfiThunk32to64";
    size_t vlen = str16_len(fw_str);
    if (vlen > 62) vlen = 62;
    c64_memcpy(gRtStBlock->VendorStr, fw_str, vlen * sizeof(CHAR16));
    gRtStBlock->VendorStr[vlen] = 0;

    gST64->FirmwareVendor      = gRtStBlock->VendorStr;
    gST64->FirmwareRevision    = gST32->FirmwareRevision;
    gST64->ConsoleInHandle     = (EFI_HANDLE)(uintptr_t)gST32->ConsoleInHandle;
    gST64->ConIn               = wrap_text_in(gST32->ConIn);
    gST64->ConsoleOutHandle    = (EFI_HANDLE)(uintptr_t)gST32->ConsoleOutHandle;
    gST64->ConOut              = wrap_text_out(gST32->ConOut);
    gST64->StandardErrorHandle = (EFI_HANDLE)(uintptr_t)gST32->StandardErrorHandle;
    gST64->StdErr              = gST32->StdErr ? wrap_text_out(gST32->StdErr) : gST64->ConOut;
    gST64->RuntimeServices     = (EFI_RUNTIME_SERVICES_64 *)(uintptr_t)gRtData->RuntimeServices64Addr;
    gST64->BootServices        = &gBS64;
    gST64->ConfigurationTable  = gRtStBlock->CfgTables;

    const EFI_CONFIGURATION_TABLE_32 *cfg32 = (const EFI_CONFIGURATION_TABLE_32 *)(uintptr_t)gST32->ConfigurationTable;
    UINTN n64 = 0;
    for (uint32_t i = 0; i < gST32->NumberOfTableEntries && n64 < MAX_CFG_TABLES; i++) {
        if (guid_eq(&cfg32[i].VendorGuid, &gGuidMemoryAttributesTable) ||
            guid_eq(&cfg32[i].VendorGuid, &gGuidPropertiesTable)) {
            continue;
        }
        gRtStBlock->CfgTables[n64].VendorGuid  = cfg32[i].VendorGuid;
        gRtStBlock->CfgTables[n64].VendorTable = (void *)(uintptr_t)cfg32[i].VendorTable;
        n64++;
    }
    gST64->NumberOfTableEntries = n64;
    gST64->Hdr.CRC32 = 0;
    gST64->Hdr.CRC32 = efi_crc32(gST64, gST64->Hdr.HeaderSize);

    con64_print(L"[+] 64-bit Long Mode & synthesized UEFI 2.70 System Table online!\r\n");

    /* 6. Snapshot 32-bit NVRAM variables & apply dynamic Bay Trail ACPI fixups */
    dbg_puts("[THUNK] Step 6a: sync_nvram_from_32bit_bios...\r\n");
    sync_nvram_from_32bit_bios();
    dbg_puts("[THUNK] Step 6b: inspect_and_patch_acpi...\r\n");
    inspect_and_patch_acpi();

    /* 7. Discover and launch 64-bit UEFI OS bootloader!
     *    First check our own boot volume (BOOTIA32.EFI's DeviceHandle), then scan all SFS volumes. */
    dbg_puts("[THUNK] Step 7: locating boot volume...\r\n");
    EFI_HANDLE own_dev = NULL;
    int force_quibble = 0;
    EFI_LOADED_IMAGE_PROTOCOL_64 *own_li = NULL;
    if (!EFI_ERROR(bs64_handle_protocol((EFI_HANDLE)(uintptr_t)ctx->ImageHandle32, (EFI_GUID *)&gGuidLoadedImage, (void **)&own_li)) && own_li) {
        own_dev = own_li->DeviceHandle;
        if (dp_contains_ascii_ci(own_li->FilePath, "quibble")) {
            force_quibble = 1;
        }
    }

    if (own_dev) {
        st = boot_candidates_on_volume(own_dev, force_quibble);
        if (st == EFI_SUCCESS) return EFI_SUCCESS;
    }

    /* If not on boot volume, connect all block controllers and scan all SFS volumes */
    dbg_puts("[THUNK] Step 8: scanning other SimpleFileSystem volumes...\r\n");
    UINTN blk_bytes = 0;
    if (bs64_locate_handle(ByProtocol, (EFI_GUID *)&gGuidBlockIo, NULL, &blk_bytes, NULL) == EFI_BUFFER_TOO_SMALL) {
        EFI_HANDLE *blks = NULL;
        if (!EFI_ERROR(bs64_allocate_pool(EfiBootServicesData, blk_bytes, (void **)&blks))) {
            if (!EFI_ERROR(bs64_locate_handle(ByProtocol, (EFI_GUID *)&gGuidBlockIo, NULL, &blk_bytes, blks))) {
                UINTN cnt = blk_bytes / sizeof(EFI_HANDLE);
                for (UINTN i = 0; i < cnt; i++) {
                    (void)bs64_connect_controller(blks[i], NULL, NULL, TRUE);
                }
            }
            bs64_free_pool(blks);
        }
    }

    UINTN sfs_cnt = 0;
    EFI_HANDLE *sfs_handles = NULL;
    if (!EFI_ERROR(bs64_locate_handle_buffer(ByProtocol, (EFI_GUID *)&gGuidSimpleFileSystem, NULL, &sfs_cnt, &sfs_handles))) {
        for (UINTN v = 0; v < sfs_cnt; v++) {
            if (sfs_handles[v] == own_dev) continue;
            st = boot_candidates_on_volume(sfs_handles[v], force_quibble);
            if (st == EFI_SUCCESS) return EFI_SUCCESS;
        }
        bs64_free_pool(sfs_handles);
    }

    con64_print(L"[!] No 64-bit bootloader (\\EFI\\Microsoft\\Boot\\bootmgfw.efi or \\EFI\\BOOT\\BOOTX64.EFI) found!\r\n");
    dbg_puts("[THUNK] ERROR: No 64-bit payload found on any SimpleFileSystem volume.\r\n");
    for (;;) { (void)bs64_stall(1000000ULL); }
}
