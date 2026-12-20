/*
 * vtx_uefi.c
 *
 * Bare-Metal 64-Bit UEFI Intel VT-x + EPT + Unrestricted Guest Legacy-PC
 * Micro-Hypervisor (XpVtx.efi / BOOTX64.EFI) for Intel Compute Stick STCK1A8LFC.
 *
 * Architecture:
 *   - Runs in 64-bit VMX Root Mode while keeping UEFI Boot Services alive!
 *   - Allocates 256..384 MB isolated Guest Physical RAM mapped via 4-level EPT,
 *     plus 16 MB Bochs VBE Linear Framebuffer and SeaBIOS + SeaVGABIOS ROMs.
 *   - Uses UEFI SimpleFileSystem + a 16 MB RAM LRU block cache to back Primary
 *     ATA Hard Disk (\winxp.img or \freedos.img) and optional Secondary ATAPI
 *     CD-ROM (\cdrom.iso or \winxp.iso).
 *   - Bridges UEFI SimpleTextInputEx / ConIn and SimplePointer directly to
 *     emulated i8042 PS/2 Keyboard (IRQ1) and Mouse (IRQ12).
 *   - Composites VGA Text, 4-Plane Planar Graphics (XP boot logo), Mode 13h,
 *     and VBE 32-bit TrueColor + live Telemetry HUD onto HDMI UEFI GOP at 30 FPS.
 */

#include "../include/pc_machine.h"
#include "../build/seabios_blob.h"
#include "../build/vgabios_blob.h"

/* =========================================================================
 * Minimal Standalone 64-Bit UEFI Definitions (ms_abi)
 * ========================================================================= */
typedef uint64_t EFI_STATUS;
typedef uint64_t UINTN;
typedef void    *EFI_HANDLE;
typedef void    *EFI_EVENT;
typedef uint16_t CHAR16;
typedef uint8_t  BOOLEAN;
typedef uint64_t EFI_PHYSICAL_ADDRESS;

#define EFI_SUCCESS           0ULL
#define EFI_ERROR(s)          (((int64_t)(s)) < 0)
#define AllocateAnyPages      0
#define AllocateMaxAddress    1
#define EfiLoaderData         2
#define EFI_FILE_MODE_READ    0x0000000000000001ULL
#define EFI_FILE_MODE_WRITE   0x0000000000000002ULL
#define EFI_FILE_MODE_CREATE  0x8000000000000000ULL

typedef struct { uint32_t Data1; uint16_t Data2, Data3; uint8_t Data4[8]; } EFI_GUID;
typedef struct { uint64_t Signature; uint32_t Revision, HeaderSize, CRC32, Reserved; } EFI_TABLE_HEADER;
typedef struct { uint16_t Year; uint8_t Month, Day, Hour, Minute, Second, Pad1; uint32_t Nanosecond; int16_t TimeZone; uint8_t Daylight, Pad2; } EFI_TIME;
typedef struct { uint16_t ScanCode; CHAR16 UnicodeChar; } EFI_INPUT_KEY;
typedef struct { uint32_t KeyShiftState; uint8_t KeyToggleState; } EFI_KEY_STATE;
typedef struct { EFI_INPUT_KEY Key; EFI_KEY_STATE KeyState; } EFI_KEY_DATA;

typedef struct _EFI_SIMPLE_TEXT_INPUT_PROTOCOL {
    EFI_STATUS (*Reset)(struct _EFI_SIMPLE_TEXT_INPUT_PROTOCOL *This, BOOLEAN Ext);
    EFI_STATUS (*ReadKeyStroke)(struct _EFI_SIMPLE_TEXT_INPUT_PROTOCOL *This, EFI_INPUT_KEY *Key);
    EFI_EVENT  WaitForKey;
} EFI_SIMPLE_TEXT_INPUT_PROTOCOL;

typedef struct _EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL {
    EFI_STATUS (*Reset)(struct _EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *This, BOOLEAN Ext);
    EFI_STATUS (*ReadKeyStrokeEx)(struct _EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *This, EFI_KEY_DATA *KeyData);
    EFI_EVENT  WaitForKeyEx;
    void      *SetState;
    void      *RegisterKeyNotify;
    void      *UnregisterKeyNotify;
} EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL;

typedef struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL {
    void       *Reset;
    EFI_STATUS (*OutputString)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, const CHAR16 *String);
    void *TestString, *QueryMode, *SetMode, *SetAttribute;
    EFI_STATUS (*ClearScreen)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This);
    void *SetCursorPosition, *EnableCursor, *Mode;
} EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL;

typedef struct {
    int32_t RelativeMovementX;
    int32_t RelativeMovementY;
    int32_t RelativeMovementZ;
    BOOLEAN LeftButton;
    BOOLEAN RightButton;
} EFI_SIMPLE_POINTER_STATE;

typedef struct {
    uint64_t ResolutionX, ResolutionY, ResolutionZ;
    BOOLEAN  LeftButton, RightButton;
} EFI_SIMPLE_POINTER_MODE;

typedef struct _EFI_SIMPLE_POINTER_PROTOCOL {
    EFI_STATUS (*Reset)(struct _EFI_SIMPLE_POINTER_PROTOCOL *This, BOOLEAN Ext);
    EFI_STATUS (*GetState)(struct _EFI_SIMPLE_POINTER_PROTOCOL *This, EFI_SIMPLE_POINTER_STATE *State);
    EFI_EVENT                WaitForInput;
    EFI_SIMPLE_POINTER_MODE *Mode;
} EFI_SIMPLE_POINTER_PROTOCOL;

typedef struct {
    uint64_t AbsoluteMinX, AbsoluteMinY, AbsoluteMinZ;
    uint64_t AbsoluteMaxX, AbsoluteMaxY, AbsoluteMaxZ;
    uint32_t Attributes;
} EFI_ABSOLUTE_POINTER_MODE;

typedef struct {
    uint64_t CurrentX, CurrentY, CurrentZ;
    uint32_t ActiveButtons; /* bit 0 = TouchActive (Left), bit 1 = AltActive (Right) */
} EFI_ABSOLUTE_POINTER_STATE;

typedef struct _EFI_ABSOLUTE_POINTER_PROTOCOL {
    EFI_STATUS (*Reset)(struct _EFI_ABSOLUTE_POINTER_PROTOCOL *This, BOOLEAN Ext);
    EFI_STATUS (*GetState)(struct _EFI_ABSOLUTE_POINTER_PROTOCOL *This, EFI_ABSOLUTE_POINTER_STATE *State);
    EFI_EVENT                  WaitForInput;
    EFI_ABSOLUTE_POINTER_MODE *Mode;
} EFI_ABSOLUTE_POINTER_PROTOCOL;

#pragma pack(push, 1)
typedef struct {
    uint8_t  RequestType;
    uint8_t  Request;
    uint16_t Value;
    uint16_t Index;
    uint16_t Length;
} EFI_USB_DEVICE_REQUEST;

typedef struct {
    uint8_t Length;
    uint8_t DescriptorType;
    uint8_t InterfaceNumber;
    uint8_t AlternateSetting;
    uint8_t NumEndpoints;
    uint8_t InterfaceClass;
    uint8_t InterfaceSubClass;
    uint8_t InterfaceProtocol;
    uint8_t Interface;
} EFI_USB_INTERFACE_DESCRIPTOR;

typedef struct {
    uint8_t  Length;
    uint8_t  DescriptorType;
    uint8_t  EndpointAddress;
    uint8_t  Attributes;
    uint16_t MaxPacketSize;
    uint8_t  Interval;
} EFI_USB_ENDPOINT_DESCRIPTOR;
#pragma pack(pop)

typedef EFI_STATUS (*EFI_ASYNC_USB_TRANSFER_CALLBACK)(
    void *Data, UINTN DataLength, void *Context, uint32_t Status);

typedef struct _EFI_USB_IO_PROTOCOL {
    EFI_STATUS (*UsbControlTransfer)(struct _EFI_USB_IO_PROTOCOL *This, EFI_USB_DEVICE_REQUEST *Request,
                                     int Direction, uint32_t Timeout, void *Data, UINTN DataLength, uint32_t *Status);
    void       *UsbBulkTransfer;
    EFI_STATUS (*UsbAsyncInterruptTransfer)(struct _EFI_USB_IO_PROTOCOL *This, uint8_t DeviceEndpoint,
                                            BOOLEAN IsNewTransfer, UINTN PollingInterval, UINTN DataLength,
                                            EFI_ASYNC_USB_TRANSFER_CALLBACK InterruptCallBack, void *Context);
    EFI_STATUS (*UsbSyncInterruptTransfer)(struct _EFI_USB_IO_PROTOCOL *This, uint8_t DeviceEndpoint,
                                           void *Data, UINTN *DataLength, UINTN Timeout, uint32_t *Status);
    void       *UsbIsochronousTransfer;
    void       *UsbAsyncIsochronousTransfer;
    EFI_STATUS (*UsbGetDeviceDescriptor)(struct _EFI_USB_IO_PROTOCOL *This, void *DeviceDescriptor);
    EFI_STATUS (*UsbGetConfigDescriptor)(struct _EFI_USB_IO_PROTOCOL *This, void *ConfigDescriptor);
    EFI_STATUS (*UsbGetInterfaceDescriptor)(struct _EFI_USB_IO_PROTOCOL *This, EFI_USB_INTERFACE_DESCRIPTOR *InterfaceDescriptor);
    EFI_STATUS (*UsbGetEndpointDescriptor)(struct _EFI_USB_IO_PROTOCOL *This, uint8_t EndpointIndex, EFI_USB_ENDPOINT_DESCRIPTOR *EndpointDescriptor);
    void       *UsbPortReset;
    void       *UsbGetStringDescriptor;
    void       *UsbGetSupportedLanguages;
} EFI_USB_IO_PROTOCOL;

typedef struct {
    uint32_t Version, HorizontalResolution, VerticalResolution, PixelFormat;
    uint32_t RedMask, GreenMask, BlueMask, ReservedMask, PixelsPerScanLine;
} EFI_GOP_MODE_INFO;

typedef struct {
    uint32_t              MaxMode, Mode;
    EFI_GOP_MODE_INFO    *Info;
    UINTN                 SizeOfInfo;
    EFI_PHYSICAL_ADDRESS  FrameBufferBase;
    UINTN                 FrameBufferSize;
} EFI_GOP_MODE;

typedef struct _EFI_GOP {
    EFI_STATUS (*QueryMode)(struct _EFI_GOP *This, uint32_t ModeNum, UINTN *SizeOfInfo, EFI_GOP_MODE_INFO **Info);
    EFI_STATUS (*SetMode)(struct _EFI_GOP *This, uint32_t ModeNum);
    void        *Blt;
    EFI_GOP_MODE *Mode;
} EFI_GOP;

typedef struct _EFI_FILE {
    uint64_t   Revision;
    EFI_STATUS (*Open)(struct _EFI_FILE *This, struct _EFI_FILE **NewH, const CHAR16 *Name, uint64_t Mode, uint64_t Attr);
    EFI_STATUS (*Close)(struct _EFI_FILE *This);
    void      *Delete;
    EFI_STATUS (*Read)(struct _EFI_FILE *This, UINTN *BufSize, void *Buf);
    EFI_STATUS (*Write)(struct _EFI_FILE *This, UINTN *BufSize, const void *Buf);
    EFI_STATUS (*GetPosition)(struct _EFI_FILE *This, uint64_t *Pos);
    EFI_STATUS (*SetPosition)(struct _EFI_FILE *This, uint64_t Pos);
    void      *GetInfo;
    void      *SetInfo;
    EFI_STATUS (*Flush)(struct _EFI_FILE *This);
} EFI_FILE;

typedef struct _EFI_SFS {
    uint64_t   Revision;
    EFI_STATUS (*OpenVolume)(struct _EFI_SFS *This, EFI_FILE **Root);
} EFI_SFS;

typedef struct {
    uint32_t Revision, Pad0;
    EFI_HANDLE ParentHandle;
    void *SystemTable;
    EFI_HANDLE DeviceHandle;
    void *FilePath, *Reserved;
    uint32_t LoadOptionsSize, Pad1;
    void *LoadOptions, *ImageBase;
    uint64_t ImageSize;
    int ImageCodeType, ImageDataType;
    void *Unload;
} EFI_LOADED_IMAGE;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    EFI_STATUS (*GetTime)(EFI_TIME *Time, void *Caps);
    void *SetTime, *GetWakeupTime, *SetWakeupTime, *SetVirtualAddressMap, *ConvertPointer;
    void *GetVariable, *GetNextVariableName, *SetVariable, *GetNextHighMonotonicCount;
    void (*ResetSystem)(int Type, EFI_STATUS Status, UINTN Size, void *Data);
} EFI_RUNTIME_SERVICES;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    void *RaiseTPL, *RestoreTPL;
    EFI_STATUS (*AllocatePages)(int Type, int MemType, UINTN Pages, EFI_PHYSICAL_ADDRESS *Memory);
    EFI_STATUS (*FreePages)(EFI_PHYSICAL_ADDRESS Memory, UINTN Pages);
    void *GetMemoryMap, *AllocatePool;
    EFI_STATUS (*FreePool)(void *Buffer);
    void *CreateEvent, *SetTimer, *WaitForEvent, *SignalEvent, *CloseEvent;
    EFI_STATUS (*CheckEvent)(EFI_EVENT Event);
    void *InstallProtocolInterface, *ReinstallProtocolInterface, *UninstallProtocolInterface;
    EFI_STATUS (*HandleProtocol)(EFI_HANDLE Handle, const EFI_GUID *Protocol, void **Interface);
    void *Reserved, *RegisterProtocolNotify, *LocateHandle, *LocateDevicePath, *InstallConfigurationTable;
    void *LoadImage, *StartImage, *Exit, *UnloadImage, *ExitBootServices;
    void *GetNextMonotonicCount;
    EFI_STATUS (*Stall)(UINTN Microseconds);
    EFI_STATUS (*SetWatchdogTimer)(UINTN Timeout, uint64_t Code, UINTN Size, const CHAR16 *Data);
    EFI_STATUS (*ConnectController)(EFI_HANDLE Ctrl, EFI_HANDLE *Drv, void *RemDp, BOOLEAN Rec);
    EFI_STATUS (*DisconnectController)(EFI_HANDLE Ctrl, EFI_HANDLE Drv, EFI_HANDLE Child);
    void *OpenProtocol, *CloseProtocol, *OpenProtocolInformation;
    void *ProtocolsPerHandle;
    EFI_STATUS (*LocateHandleBuffer)(int SearchType, const EFI_GUID *Protocol, void *Key, UINTN *NoHandles, EFI_HANDLE **Buffer);
    EFI_STATUS (*LocateProtocol)(const EFI_GUID *Protocol, void *Registration, void **Interface);
} EFI_BOOT_SERVICES;

typedef struct {
    EFI_TABLE_HEADER                 Hdr;
    CHAR16                          *FirmwareVendor;
    uint32_t                         FirmwareRevision, Pad;
    EFI_HANDLE                       ConsoleInHandle;
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *ConIn;
    EFI_HANDLE                       ConsoleOutHandle;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *ConOut;
    EFI_HANDLE                       StandardErrorHandle;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *StdErr;
    EFI_RUNTIME_SERVICES            *RuntimeServices;
    EFI_BOOT_SERVICES               *BootServices;
} EFI_SYSTEM_TABLE;

/* =========================================================================
 * Intel VT-x VMCS Field Encodings & Assembly Prototypes
 * ========================================================================= */
typedef struct {
    uint64_t rax, rcx, rdx, rbx;
    uint64_t rsp_unused, rbp, rsi, rdi;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t cr2;
} GUEST_GPRS;

#pragma pack(push, 1)
typedef struct { uint16_t Limit; uint64_t Base; } DESC_PTR64;
typedef struct { uint64_t Eptp; uint64_t Reserved; } INVEPT_DESC;
#pragma pack(pop)

extern int      vmx_on(uint64_t *phys_ptr);
extern int      vmx_off(void);
extern int      vmx_clear(uint64_t *phys_ptr);
extern int      vmx_ptrld(uint64_t *phys_ptr);
extern int      vmx_write(uint64_t field, uint64_t val);
extern uint64_t vmx_read(uint64_t field);
extern int      vmx_invept(uint64_t type, void *desc128);
extern int      vmx_run_guest(GUEST_GPRS *g, int launched, void *host_fx, void *guest_fx);
extern void     asm_sgdt(DESC_PTR64 *gdtr);
extern void     asm_lgdt(const DESC_PTR64 *gdtr);
extern void     asm_sidt(DESC_PTR64 *idtr);
extern uint16_t asm_str(void);
extern void     asm_ltr(uint16_t sel);
extern void     asm_pulse_interrupts(void);

/* VMCS encodings */
#define VMCS_GUEST_ES_SEL            0x0800
#define VMCS_GUEST_CS_SEL            0x0802
#define VMCS_GUEST_SS_SEL            0x0804
#define VMCS_GUEST_DS_SEL            0x0806
#define VMCS_GUEST_FS_SEL            0x0808
#define VMCS_GUEST_GS_SEL            0x080A
#define VMCS_GUEST_LDTR_SEL          0x080C
#define VMCS_GUEST_TR_SEL            0x080E

#define VMCS_HOST_ES_SEL             0x0C00
#define VMCS_HOST_CS_SEL             0x0C02
#define VMCS_HOST_SS_SEL             0x0C04
#define VMCS_HOST_DS_SEL             0x0C06
#define VMCS_HOST_FS_SEL             0x0C08
#define VMCS_HOST_GS_SEL             0x0C0A
#define VMCS_HOST_TR_SEL             0x0C0C

#define VMCS_EPT_POINTER             0x201A
#define VMCS_TSC_OFFSET              0x2010
#define VMCS_VIRTUAL_APIC_ADDR       0x2012
#define VMCS_APIC_ACCESS_ADDR        0x2014
#define VMCS_LINK_POINTER            0x2800
#define VMCS_GUEST_IA32_PAT          0x2804
#define VMCS_GUEST_IA32_EFER         0x2806
#define VMCS_HOST_IA32_PAT           0x2C00
#define VMCS_HOST_IA32_EFER          0x2C02

#define VMCS_PIN_BASED_CTLS          0x4000
#define VMCS_PRI_PROC_CTLS           0x4002
#define VMCS_EXCEPTION_BITMAP        0x4004
#define VMCS_VM_EXIT_CTLS            0x400C
#define VMCS_VM_ENTRY_CTLS           0x4012
#define VMCS_VM_ENTRY_INTR_INFO      0x4016
#define VMCS_VM_ENTRY_ERR_CODE       0x4018
#define VMCS_VM_ENTRY_INSTR_LEN      0x401A
#define VMCS_TPR_THRESHOLD           0x401C
#define VMCS_SEC_PROC_CTLS           0x401E

#define VMCS_VM_INSTR_ERROR          0x4400
#define VMCS_EXIT_REASON             0x4402
#define VMCS_EXIT_INTR_INFO          0x4404
#define VMCS_IDT_VEC_INFO            0x4408
#define VMCS_IDT_VEC_ERR_CODE        0x440A
#define VMCS_EXIT_INSTR_LEN          0x440C

#define VMCS_GUEST_ES_LIMIT          0x4800
#define VMCS_GUEST_CS_LIMIT          0x4802
#define VMCS_GUEST_SS_LIMIT          0x4804
#define VMCS_GUEST_DS_LIMIT          0x4806
#define VMCS_GUEST_FS_LIMIT          0x4808
#define VMCS_GUEST_GS_LIMIT          0x480A
#define VMCS_GUEST_LDTR_LIMIT        0x480C
#define VMCS_GUEST_TR_LIMIT          0x480E
#define VMCS_GUEST_GDTR_LIMIT        0x4810
#define VMCS_GUEST_IDTR_LIMIT        0x4812
#define VMCS_GUEST_ES_AR             0x4814
#define VMCS_GUEST_CS_AR             0x4816
#define VMCS_GUEST_SS_AR             0x4818
#define VMCS_GUEST_DS_AR             0x481A
#define VMCS_GUEST_FS_AR             0x481C
#define VMCS_GUEST_GS_AR             0x481E
#define VMCS_GUEST_LDTR_AR           0x4820
#define VMCS_GUEST_TR_AR             0x4822
#define VMCS_GUEST_INTR_STATE        0x4824
#define VMCS_GUEST_ACTIVITY_STATE    0x4826
#define VMCS_GUEST_SYSENTER_CS       0x482A
#define VMCS_PREEMPT_TIMER_VAL       0x482E
#define VMCS_HOST_SYSENTER_CS        0x4C00

#define VMCS_CR0_GH_MASK             0x6000
#define VMCS_CR4_GH_MASK             0x6002
#define VMCS_CR0_READ_SHADOW         0x6004
#define VMCS_CR4_READ_SHADOW         0x6006
#define VMCS_EXIT_QUALIFICATION      0x6400
#define VMCS_GUEST_PHYSICAL_ADDR     0x2400

#define VMCS_GUEST_CR0               0x6800
#define VMCS_GUEST_CR3               0x6802
#define VMCS_GUEST_CR4               0x6804
#define VMCS_GUEST_ES_BASE           0x6806
#define VMCS_GUEST_CS_BASE           0x6808
#define VMCS_GUEST_SS_BASE           0x680A
#define VMCS_GUEST_DS_BASE           0x680C
#define VMCS_GUEST_FS_BASE           0x680E
#define VMCS_GUEST_GS_BASE           0x6810
#define VMCS_GUEST_LDTR_BASE         0x6812
#define VMCS_GUEST_TR_BASE           0x6814
#define VMCS_GUEST_GDTR_BASE         0x6816
#define VMCS_GUEST_IDTR_BASE         0x6818
#define VMCS_GUEST_DR7               0x681A
#define VMCS_GUEST_RSP               0x681C
#define VMCS_GUEST_RIP               0x681E
#define VMCS_GUEST_RFLAGS            0x6820
#define VMCS_GUEST_SYSENTER_ESP      0x6824
#define VMCS_GUEST_SYSENTER_EIP      0x6826

#define VMCS_HOST_CR0                0x6C00
#define VMCS_HOST_CR3                0x6C02
#define VMCS_HOST_CR4                0x6C04
#define VMCS_HOST_FS_BASE            0x6C06
#define VMCS_HOST_GS_BASE            0x6C08
#define VMCS_HOST_TR_BASE            0x6C0A
#define VMCS_HOST_GDTR_BASE          0x6C0C
#define VMCS_HOST_IDTR_BASE          0x6C0E
#define VMCS_HOST_SYSENTER_ESP       0x6C10
#define VMCS_HOST_SYSENTER_EIP       0x6C12

/* =========================================================================
 * Low-Level Helpers & Global State
 * ========================================================================= */
static EFI_SYSTEM_TABLE *gST = NULL;
static EFI_BOOT_SERVICES *gBS = NULL;
static EFI_FILE *gBootRoot = NULL;
static PC_MACHINE gPc;

static uint8_t  gHostGdtBuf[512] __attribute__((aligned(16)));
static uint8_t  gHostTss64[104]  __attribute__((aligned(16)));
static uint8_t  gHostFxBuf[512]  __attribute__((aligned(16)));
static uint8_t  gGuestFxBuf[512] __attribute__((aligned(16)));

static uint64_t gTscPerUs = 1333ULL; /* Calibrated dynamically at startup */
static uint64_t gBootTsc  = 0;
static int      gHasPreemptTimer = 0;
static uint32_t gPreemptReload   = 50000U;
static int      gShowHud         = 1;

static void u_memset(void *p, uint8_t v, size_t n) {
    uint64_t q = 0x0101010101010101ULL * (uint64_t)v;
    void *di = p;
    size_t qcnt = n >> 3, bcnt = n & 7ULL;
    __asm__ volatile ("cld; rep stosq" : "+D"(di), "+c"(qcnt) : "a"(q) : "memory");
    __asm__ volatile ("rep stosb"      : "+D"(di), "+c"(bcnt) : "a"(v) : "memory");
}

static void u_memcpy(void *dst, const void *src, size_t n) {
    void *di = dst;
    const void *si = src;
    size_t qcnt = n >> 3, bcnt = n & 7ULL;
    __asm__ volatile ("cld; rep movsq" : "+D"(di), "+S"(si), "+c"(qcnt) :: "memory");
    __asm__ volatile ("rep movsb"      : "+D"(di), "+S"(si), "+c"(bcnt) :: "memory");
}

static inline uint64_t rdmsr64(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

static inline void wrmsr64(uint32_t msr, uint64_t v) {
    __asm__ volatile ("wrmsr" :: "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

static inline uint64_t rdtsc64(void) {
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static inline uint64_t read_cr0(void) { uint64_t v; __asm__ volatile ("movq %%cr0, %0":"=r"(v)); return v; }
static inline void     write_cr0(uint64_t v) { __asm__ volatile ("movq %0, %%cr0"::"r"(v)); }
static inline uint64_t read_cr3(void) { uint64_t v; __asm__ volatile ("movq %%cr3, %0":"=r"(v)); return v; }
static inline uint64_t read_cr4(void) { uint64_t v; __asm__ volatile ("movq %%cr4, %0":"=r"(v)); return v; }
static inline void     write_cr4(uint64_t v) { __asm__ volatile ("movq %0, %%cr4"::"r"(v)); }

static void con_print(const CHAR16 *s) {
    if (gST && gST->ConOut) gST->ConOut->OutputString(gST->ConOut, s);
}

/* Diagnostics Log Buffer flushed to \vtx_boot.log on USB */
static char     gDiagLog[32768];
static uint32_t gDiagLen = 0;

static void log_str(const char *s) {
    while (*s && gDiagLen + 1 < sizeof(gDiagLog)) gDiagLog[gDiagLen++] = *s++;
    gDiagLog[gDiagLen] = '\0';
}

static void log_hex(uint64_t v) {
    const char *hx = "0123456789ABCDEF";
    log_str("0x");
    int started = 0;
    for (int i = 60; i >= 0; i -= 4) {
        uint8_t nib = (uint8_t)((v >> i) & 0xFU);
        if (nib || started || i == 0) {
            if (gDiagLen + 1 < sizeof(gDiagLog)) gDiagLog[gDiagLen++] = hx[nib];
            started = 1;
        }
    }
    gDiagLog[gDiagLen] = '\0';
}

static void flush_boot_log_to_usb(void) {
    if (!gBootRoot) return;
    EFI_FILE *lf = NULL;
    if (EFI_ERROR(gBootRoot->Open(gBootRoot, &lf, L"\\vtx_boot.log",
                  EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0)) || !lf) {
        return;
    }
    (void)lf->SetPosition(lf, 0);
    UINTN sz = gDiagLen;
    (void)lf->Write(lf, &sz, gDiagLog);
    if (gPc.BiosLogLen > 0) {
        const char *hdr = "\r\n=== SeaBIOS / Guest 0x402+COM1 Console Log ===\r\n";
        UINTN hsz = 0; while (hdr[hsz]) hsz++;
        (void)lf->Write(lf, &hsz, hdr);
        UINTN bsz = gPc.BiosLogLen;
        (void)lf->Write(lf, &bsz, gPc.BiosLog);
    }
    (void)lf->Flush(lf);
    (void)lf->Close(lf);
}

static void *alloc_aligned_pages(UINTN pages, EFI_PHYSICAL_ADDRESS *out_phys) {
    EFI_PHYSICAL_ADDRESS phys = 0;
    if (EFI_ERROR(gBS->AllocatePages(AllocateAnyPages, EfiLoaderData, pages, &phys))) {
        return NULL;
    }
    void *p = (void *)(uintptr_t)phys;
    u_memset(p, 0, pages * 4096ULL);
    if (out_phys) *out_phys = phys;
    return p;
}

/* =========================================================================
 * Cached UEFI File Disk Backing Store (RAM preload <= 64MB, else 16MB LRU)
 * ========================================================================= */
#define CACHE_CHUNK_SIZE (64U * 1024U)
#define CACHE_SLOTS      256U          /* 256 x 64 KB = 16 MB RAM cache */

typedef struct {
    EFI_FILE *File;
    uint64_t  FileBytes;
    uint8_t  *RamDisk;     /* Non-NULL if entire image fit in RAM */
    uint8_t  *CacheMem;    /* 16 MB chunk cache for large winxp.img */
    uint64_t  SlotChunkIdx[CACHE_SLOTS];
    uint64_t  SlotLastUsed[CACHE_SLOTS];
    uint8_t   SlotValid[CACHE_SLOTS];
    uint64_t  UseClock;
    int       ReadOnly;
} UEFI_DISK_STORE;

static UEFI_DISK_STORE gHddStore;
static UEFI_DISK_STORE gCdStore;

static int uefi_disk_io(void *ctx, uint64_t byte_off, uint32_t byte_len, void *buf, int is_write) {
    UEFI_DISK_STORE *s = (UEFI_DISK_STORE *)ctx;
    if (!s || byte_off + byte_len > s->FileBytes) return -1;

    if (s->RamDisk) {
        if (is_write) {
            if (s->ReadOnly) return -1;
            u_memcpy(s->RamDisk + byte_off, buf, byte_len);
            if (s->File && s->FileBytes <= (64ULL * 1024ULL * 1024ULL)) {
                if (!EFI_ERROR(s->File->SetPosition(s->File, byte_off))) {
                    UINTN wsz = byte_len;
                    (void)s->File->Write(s->File, &wsz, buf);
                }
            }
        } else {
            u_memcpy(buf, s->RamDisk + byte_off, byte_len);
        }
        return 0;
    }

    if (!s->File) return -1;
    if (is_write) {
        if (s->ReadOnly) return -1;
        /* Write through to UEFI file and update any cached 64 KB chunks */
        if (EFI_ERROR(s->File->SetPosition(s->File, byte_off))) return -1;
        UINTN wsz = byte_len;
        if (EFI_ERROR(s->File->Write(s->File, &wsz, buf)) || wsz != byte_len) return -1;

        uint8_t *src = (uint8_t *)buf;
        uint64_t cur = byte_off, end = byte_off + byte_len;
        while (cur < end) {
            uint64_t cidx = cur / CACHE_CHUNK_SIZE;
            uint32_t coff = (uint32_t)(cur % CACHE_CHUNK_SIZE);
            uint32_t clen = CACHE_CHUNK_SIZE - coff;
            if (cur + clen > end) clen = (uint32_t)(end - cur);
            for (uint32_t i = 0; i < CACHE_SLOTS; i++) {
                if (s->SlotValid[i] && s->SlotChunkIdx[i] == cidx) {
                    u_memcpy(s->CacheMem + (size_t)i * CACHE_CHUNK_SIZE + coff, src, clen);
                    s->SlotLastUsed[i] = ++s->UseClock;
                    break;
                }
            }
            src += clen;
            cur += clen;
        }
        return 0;
    }

    /* Cached Read Path */
    uint8_t *dst = (uint8_t *)buf;
    uint64_t cur = byte_off, end = byte_off + byte_len;
    while (cur < end) {
        uint64_t cidx = cur / CACHE_CHUNK_SIZE;
        uint32_t coff = (uint32_t)(cur % CACHE_CHUNK_SIZE);
        uint32_t clen = CACHE_CHUNK_SIZE - coff;
        if (cur + clen > end) clen = (uint32_t)(end - cur);

        int hit = -1;
        uint32_t lru_slot = 0;
        uint64_t lru_min  = 0xFFFFFFFFFFFFFFFFULL;
        for (uint32_t i = 0; i < CACHE_SLOTS; i++) {
            if (s->SlotValid[i] && s->SlotChunkIdx[i] == cidx) { hit = (int)i; break; }
            if (!s->SlotValid[i]) { lru_slot = i; lru_min = 0; }
            else if (s->SlotLastUsed[i] < lru_min) { lru_min = s->SlotLastUsed[i]; lru_slot = i; }
        }
        if (hit < 0) {
            uint64_t chunk_off = cidx * CACHE_CHUNK_SIZE;
            UINTN rdsz = CACHE_CHUNK_SIZE;
            if (chunk_off + rdsz > s->FileBytes) rdsz = (UINTN)(s->FileBytes - chunk_off);
            uint8_t *slot_ptr = s->CacheMem + (size_t)lru_slot * CACHE_CHUNK_SIZE;
            if (EFI_ERROR(s->File->SetPosition(s->File, chunk_off)) ||
                EFI_ERROR(s->File->Read(s->File, &rdsz, slot_ptr))) {
                return -1;
            }
            s->SlotValid[lru_slot]    = 1;
            s->SlotChunkIdx[lru_slot] = cidx;
            hit = (int)lru_slot;
        }
        s->SlotLastUsed[hit] = ++s->UseClock;
        u_memcpy(dst, s->CacheMem + (size_t)hit * CACHE_CHUNK_SIZE + coff, clen);
        dst += clen;
        cur += clen;
    }
    return 0;
}

static int open_disk_image(EFI_FILE *root, const CHAR16 *path, int read_only, UEFI_DISK_STORE *store) {
    u_memset(store, 0, sizeof(*store));
    store->ReadOnly = read_only;
    uint64_t mode = read_only ? EFI_FILE_MODE_READ : (EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE);
    EFI_FILE *f = NULL;
    if (EFI_ERROR(root->Open(root, &f, path, mode, 0)) || !f) {
        if (!read_only) {
            if (EFI_ERROR(root->Open(root, &f, path, EFI_FILE_MODE_READ, 0)) || !f) return -1;
            store->ReadOnly = 1;
        } else {
            return -1;
        }
    }
    uint64_t fsz = 0;
    if (EFI_ERROR(f->SetPosition(f, 0xFFFFFFFFFFFFFFFFULL)) ||
        EFI_ERROR(f->GetPosition(f, &fsz)) || fsz < 512ULL) {
        f->Close(f);
        return -1;
    }
    (void)f->SetPosition(f, 0);
    store->File      = f;
    store->FileBytes = fsz;

    /* Preload entire disk image into RAM whenever host has enough spare RAM (>= fsz + 256 MB)!
     * On 1 GB Compute Stick, AllocatePages fails in 1 us for 2.5 GB winxp.img and falls back
     * to the 16 MB LRU cache; on >= 4 GB hosts (or <= 32 MB images), runs at RAM-disk speed! */
    {
        UINTN pages = ((UINTN)fsz + 4095ULL) / 4096ULL;
        UINTN guard_pages = (256ULL * 1024ULL * 1024ULL) / 4096ULL;
        EFI_PHYSICAL_ADDRESS ram_phys = 0, guard_phys = 0;
        if (!EFI_ERROR(gBS->AllocatePages(AllocateAnyPages, EfiLoaderData, guard_pages, &guard_phys))) {
            if (!EFI_ERROR(gBS->AllocatePages(AllocateAnyPages, EfiLoaderData, pages, &ram_phys))) {
                (void)gBS->FreePages(guard_phys, guard_pages);
                uint8_t *ram_buf = (uint8_t *)(uintptr_t)ram_phys;
                uint64_t off = 0;
                int ok = 1;
                while (off < fsz) {
                    UINTN chunk = (fsz - off > 16ULL * 1024ULL * 1024ULL)
                                ? (16ULL * 1024ULL * 1024ULL) : (UINTN)(fsz - off);
                    UINTN got = chunk;
                    if (EFI_ERROR(f->Read(f, &got, ram_buf + off)) || got != chunk) { ok = 0; break; }
                    off += got;
                }
                if (ok) {
                    store->RamDisk = ram_buf;
                    log_str("Preloaded full disk image into RAM! bytes="); log_hex(fsz); log_str("\r\n");
                    return 0;
                }
                (void)gBS->FreePages(ram_phys, pages);
                (void)f->SetPosition(f, 0);
            } else {
                (void)gBS->FreePages(guard_phys, guard_pages);
            }
        }
    }

    store->CacheMem = (uint8_t *)alloc_aligned_pages((CACHE_SLOTS * CACHE_CHUNK_SIZE) / 4096U, NULL);
    return store->CacheMem ? 0 : -1;
}

/* =========================================================================
 * Dynamic 4-Level EPT (Extended Page Tables) Manager (0 .. 4 GiB GPA)
 * ========================================================================= */
#define EPT_R       (1ULL << 0)
#define EPT_W       (1ULL << 1)
#define EPT_X       (1ULL << 2)
#define EPT_MEM_WB  (6ULL << 3)
#define EPT_MEM_UC  (0ULL << 3)

typedef struct {
    uint64_t *Pml4;
    uint64_t *Pdpt;
    uint64_t *Pd[4];      /* 4 x 1 GiB PDs covering 0..4 GiB in 2 MiB / 4 KB entries */
    uint64_t *PtLow0;     /* 4 KB PT for 0x00000000..0x001FFFFF (allows A0000 trap) */
    uint64_t *PtHighTop;  /* 4 KB PT for 0xFFE00000..0xFFFFFFFF (SeaBIOS 256KB ROM + VGA ROM) */
    uint64_t *PtDynamicRom; /* 4 KB PT for whichever 2 MiB window holds 00:02.0 BAR6 VGA ROM */
    uint64_t *PtLapic;    /* 4 KB PT for 0xFEE00000..0xFEFFFFFF (EPT_R zero-exit LAPIC TPR reads!) */
    uint64_t  Eptp;
} EPT_TABLES;

static EPT_TABLES gEpt;
static EFI_PHYSICAL_ADDRESS gRamHpa = 0;
static EFI_PHYSICAL_ADDRESS gBiosRomHpa = 0;
static EFI_PHYSICAL_ADDRESS gVgaRomHpa = 0;
static EFI_PHYSICAL_ADDRESS gVbeLfbHpa = 0;
static EFI_PHYSICAL_ADDRESS gLapicHpa      = 0;
static EFI_PHYSICAL_ADDRESS gApicAccessHpa = 0;
static uint32_t *gLapicPage      = NULL;
static uint8_t  *gApicAccessPage = NULL;

static int init_ept_tables(uint32_t ram_size, int use_apic_access) {
    EFI_PHYSICAL_ADDRESS p = 0;
    uint8_t *blk = (uint8_t *)alloc_aligned_pages(10, &p);
    if (!blk) return -1;

    gEpt.Pml4         = (uint64_t *)(blk + 0 * 4096);
    gEpt.Pdpt         = (uint64_t *)(blk + 1 * 4096);
    gEpt.Pd[0]        = (uint64_t *)(blk + 2 * 4096);
    gEpt.Pd[1]        = (uint64_t *)(blk + 3 * 4096);
    gEpt.Pd[2]        = (uint64_t *)(blk + 4 * 4096);
    gEpt.Pd[3]        = (uint64_t *)(blk + 5 * 4096);
    gEpt.PtLow0       = (uint64_t *)(blk + 6 * 4096);
    gEpt.PtHighTop    = (uint64_t *)(blk + 7 * 4096);
    gEpt.PtDynamicRom = (uint64_t *)(blk + 8 * 4096);
    gEpt.PtLapic      = (uint64_t *)(blk + 9 * 4096);

    gEpt.Pml4[0] = (p + 1 * 4096) | EPT_R | EPT_W | EPT_X;
    for (int g = 0; g < 4; g++) {
        gEpt.Pdpt[g] = (p + (2 + g) * 4096) | EPT_R | EPT_W | EPT_X;
    }

    /* First 2 MiB (0x000000..0x1FFFFF) uses 4 KB pages via PtLow0 */
    gEpt.Pd[0][0] = (p + 6 * 4096) | EPT_R | EPT_W | EPT_X;
    for (uint32_t pg = 0; pg < 512; pg++) {
        gEpt.PtLow0[pg] = (gRamHpa + (uint64_t)pg * 4096ULL) | EPT_MEM_WB | EPT_R | EPT_W | EPT_X;
    }

    /* Remaining Guest RAM (2 MiB .. ram_size) uses 4 KB PT loops or 2 MiB huge pages?
     * Note: Check IA32_VMX_EPT_VPID_CAP (0x48C) bit 16 for 2 MiB EPT page support!
     * Just in case 2 MiB EPT pages are disabled or HPA isn't 2 MiB-aligned, allocate 4 KB PTs! */
    uint32_t total_2m_chunks = (ram_size + 0x1FFFFFU) >> 21;
    if (total_2m_chunks > 1) {
        EFI_PHYSICAL_ADDRESS pt_ram_phys = 0;
        uint64_t *pt_ram = (uint64_t *)alloc_aligned_pages(total_2m_chunks - 1, &pt_ram_phys);
        if (!pt_ram) return -1;
        for (uint32_t c = 1; c < total_2m_chunks; c++) {
            uint64_t pd_pt_phys = pt_ram_phys + (uint64_t)(c - 1) * 4096ULL;
            gEpt.Pd[c >> 9][c & 511U] = pd_pt_phys | EPT_R | EPT_W | EPT_X;
            uint64_t *pt = pt_ram + (size_t)(c - 1) * 512ULL;
            for (uint32_t pg = 0; pg < 512; pg++) {
                uint64_t gpa = ((uint64_t)c << 21) | ((uint64_t)pg << 12);
                if (gpa < ram_size) {
                    pt[pg] = (gRamHpa + gpa) | EPT_MEM_WB | EPT_R | EPT_W | EPT_X;
                }
            }
        }
    }

    /* Allocate 8 x 4 KB PTs for the 16 MB VBE Linear Framebuffer (works at ANY alignment!) */
    EFI_PHYSICAL_ADDRESS pt_vbe_phys = 0;
    uint64_t *pt_vbe = (uint64_t *)alloc_aligned_pages(8, &pt_vbe_phys);
    if (!pt_vbe) return -1;
    for (uint32_t c = 0; c < 8; c++) {
        uint64_t *pt = pt_vbe + (size_t)c * 512ULL;
        for (uint32_t pg = 0; pg < 512; pg++) {
            pt[pg] = (gVbeLfbHpa + ((uint64_t)c << 21) + ((uint64_t)pg << 12))
                   | EPT_MEM_WB | EPT_R | EPT_W | EPT_X;
        }
        uint32_t idx_2m = (gPc.VbeLfbGpa >> 21) + c;
        gEpt.Pd[idx_2m >> 9][idx_2m & 511U] = (pt_vbe_phys + (uint64_t)c * 4096ULL) | EPT_R | EPT_W | EPT_X;
    }

    /* Map 0xFEE00000 (PD[3][0x1F7], PT[0]):
     * - When VT-x Virtualize APIC Accesses + TPR Shadow are supported, map R|W|X to
     *   gApicAccessHpa so ALL guest TPR (0xFEE00080) reads AND writes execute in
     *   silicon with ZERO VM-exits (and non-TPR offsets trigger APIC_ACCESS exit 44).
     * - Fallback: map Read-Only (EPT_R) directly to gLapicHpa. */
    if (use_apic_access && gApicAccessHpa) {
        gEpt.Pd[3][0x1F7] = (p + 9 * 4096) | EPT_R | EPT_W | EPT_X;
        gEpt.PtLapic[0]   = gApicAccessHpa | EPT_MEM_WB | EPT_R | EPT_W | EPT_X;
    } else if (gLapicHpa) {
        gEpt.Pd[3][0x1F7] = (p + 9 * 4096) | EPT_R | EPT_W | EPT_X;
        gEpt.PtLapic[0]   = gLapicHpa | EPT_MEM_WB | EPT_R;
    }

    /* Top 2 MiB of 4 GiB (0xFFE00000..0xFFFFFFFF): map 256 KB SeaBIOS ROM at 0xFFFC0000..0xFFFFFFFF (R|X) */
    gEpt.Pd[3][511] = (p + 7 * 4096) | EPT_R | EPT_W | EPT_X;
    for (uint32_t pg = 0; pg < 64; pg++) {
        gEpt.PtHighTop[448 + pg] = (gBiosRomHpa + (uint64_t)pg * 4096ULL) | EPT_MEM_WB | EPT_R | EPT_X;
    }

    /* EPTP: Memory type WB (6) if supported in EPT_VPID_CAP bit 14, else UC (0); Page-walk length 4 (3 << 3) */
    uint64_t ept_cap = rdmsr64(0x48C);
    uint64_t mem_type = (ept_cap & (1ULL << 14)) ? 6ULL : 0ULL;
    gEpt.Eptp = p | mem_type | (3ULL << 3);
    return 0;
}

/* Callback invoked whenever Guest changes 00:02.0 BAR0, BAR6 ROM, or Planar VGA A0000 mode */
static uint32_t gMappedVbeGpa = 0xE0000000U;
static uint32_t gMappedRom2m  = 0;

static void on_pc_ept_remap(void *ctx) {
    (void)ctx;

    /* 1. Toggle 0xA0000..0xAFFFF between direct RAM and unmapped (EPT planar VGA trap) */
    for (uint32_t pg = 0xA0; pg < 0xB0; pg++) {
        if (gPc.PlanarA0000Active) {
            gEpt.PtLow0[pg] = 0; /* Unmapped -> EPT_VIOLATION -> 4-plane latch engine */
        } else {
            gEpt.PtLow0[pg] = (gRamHpa + (uint64_t)pg * 4096ULL) | EPT_MEM_WB | EPT_R | EPT_W | EPT_X;
        }
    }

    /* 2. Relocate 16 MB VBE Linear Framebuffer if SeaBIOS changed 00:02.0 BAR0 */
    if (gPc.VbeLfbGpa && gPc.VbeLfbGpa != gMappedVbeGpa && gPc.VbeLfbGpa >= gPc.RamSize) {
        uint32_t old_2m = gMappedVbeGpa >> 21;
        uint32_t new_2m = gPc.VbeLfbGpa >> 21;
        uint64_t saved_pdes[8];
        for (uint32_t c = 0; c < 8; c++) {
            uint32_t oi = old_2m + c;
            saved_pdes[c] = gEpt.Pd[oi >> 9][oi & 511U];
            gEpt.Pd[oi >> 9][oi & 511U] = 0;
        }
        for (uint32_t c = 0; c < 8; c++) {
            uint32_t ni = new_2m + c;
            gEpt.Pd[ni >> 9][ni & 511U] = saved_pdes[c];
        }
        gMappedVbeGpa = gPc.VbeLfbGpa;
    }

    /* 3. Map or unmap 64 KB SeaVGABIOS Expansion ROM BAR6 (e.g. 0xFEBE0000) */
    if (gMappedRom2m != 0 && gMappedRom2m != 0x7FFU) {
        gEpt.Pd[gMappedRom2m >> 9][gMappedRom2m & 511U] = 0;
        gMappedRom2m = 0;
    }
    u_memset(gEpt.PtDynamicRom, 0, 4096);
    if (gPc.VgaRomMapped && gPc.VgaRomGpa >= gPc.RamSize) {
        uint32_t rom_2m = gPc.VgaRomGpa >> 21;
        uint32_t pg_off = (gPc.VgaRomGpa >> 12) & 511U;
        if (rom_2m == 0x7FFU) {
            for (uint32_t i = 0; i < 16 && pg_off + i < 448; i++) {
                gEpt.PtHighTop[pg_off + i] = (gVgaRomHpa + (uint64_t)i * 4096ULL) | EPT_MEM_WB | EPT_R | EPT_X;
            }
        } else {
            EFI_PHYSICAL_ADDRESS dyn_phys = (EFI_PHYSICAL_ADDRESS)(uintptr_t)gEpt.PtDynamicRom;
            for (uint32_t i = 0; i < 16 && pg_off + i < 512; i++) {
                gEpt.PtDynamicRom[pg_off + i] = (gVgaRomHpa + (uint64_t)i * 4096ULL) | EPT_MEM_WB | EPT_R | EPT_X;
            }
            gEpt.Pd[rom_2m >> 9][rom_2m & 511U] = dyn_phys | EPT_R | EPT_W | EPT_X;
            gMappedRom2m = rom_2m;
        }
    }

    INVEPT_DESC desc = { gEpt.Eptp, 0 };
    (void)vmx_invept(1, &desc);
    (void)vmx_invept(2, &desc);
}

/* =========================================================================
 * Guest Virtual -> Guest Physical Translator & MMIO / String I/O Emulator
 * ========================================================================= */
static uint8_t *gpa_to_host_ram(uint64_t gpa) {
    if (gpa < gPc.RamSize) return gPc.Ram + gpa;
    if (gpa >= gPc.VbeLfbGpa && gpa < (uint64_t)gPc.VbeLfbGpa + VBE_VRAM_SIZE) {
        return gPc.VbeLfb + (gpa - gPc.VbeLfbGpa);
    }
    if (gpa >= 0xFFFC0000ULL && gpa <= 0xFFFFFFFFULL) {
        return gPc.BiosRom + (gpa - 0xFFFC0000ULL);
    }
    if (gPc.VgaRomMapped && gpa >= gPc.VgaRomGpa && gpa < (uint64_t)gPc.VgaRomGpa + VGABIOS_ROM_SIZE) {
        return gPc.VgaBiosRom + (gpa - gPc.VgaRomGpa);
    }
    return NULL;
}

static int gva_to_gpa_cached(uint64_t gva, uint64_t cr0, uint64_t cr3, uint64_t cr4, uint64_t *out_gpa) {
    if (!(cr0 & 0x80000000ULL)) { /* Paging disabled */
        *out_gpa = gva & 0xFFFFFFFFULL;
        return 0;
    }

    if (cr4 & (1ULL << 5)) {
        /* 32-bit PAE Paging (Windows XP SP2/SP3 with DEP/NX!) */
        uint32_t pdpt_base = (uint32_t)(cr3 & 0xFFFFFFE0ULL);
        uint32_t pdpte_idx = (uint32_t)((gva >> 30) & 3ULL);
        if (pdpt_base + 32 > gPc.RamSize) return -1;
        uint64_t pdpte = *(uint64_t *)(gPc.Ram + pdpt_base + pdpte_idx * 8U);
        if (!(pdpte & 1ULL)) return -1;

        uint64_t pd_base = pdpte & 0x0000000FFFFFF000ULL;
        uint32_t pde_idx = (uint32_t)((gva >> 21) & 0x1FFULL);
        if (pd_base + 4096 > gPc.RamSize) return -1;
        uint64_t pde = *(uint64_t *)(gPc.Ram + pd_base + pde_idx * 8U);
        if (!(pde & 1ULL)) return -1;
        if (pde & 0x80ULL) { /* 2 MiB huge page */
            *out_gpa = (pde & 0x0000000FFFE00000ULL) | (gva & 0x1FFFFFULL);
            return 0;
        }
        uint64_t pt_base = pde & 0x0000000FFFFFF000ULL;
        uint32_t pte_idx = (uint32_t)((gva >> 12) & 0x1FFULL);
        if (pt_base + 4096 > gPc.RamSize) return -1;
        uint64_t pte = *(uint64_t *)(gPc.Ram + pt_base + pte_idx * 8U);
        if (!(pte & 1ULL)) return -1;
        *out_gpa = (pte & 0x0000000FFFFFF000ULL) | (gva & 0xFFFULL);
        return 0;
    }

    /* Classic 32-bit 2-Level Paging */
    uint32_t pd_base = (uint32_t)(cr3 & 0xFFFFF000ULL);
    uint32_t pde_idx = (uint32_t)((gva >> 22) & 0x3FFULL);
    if (pd_base + 4096 > gPc.RamSize) return -1;
    uint32_t pde = *(uint32_t *)(gPc.Ram + pd_base + pde_idx * 4U);
    if (!(pde & 1U)) return -1;
    if ((pde & 0x80U) && (cr4 & 0x10ULL)) { /* 4 MiB PSE page */
        *out_gpa = (uint64_t)(pde & 0xFFC00000U) | (gva & 0x3FFFFFULL);
        return 0;
    }
    uint32_t pt_base = pde & 0xFFFFF000U;
    uint32_t pte_idx = (uint32_t)((gva >> 12) & 0x3FFULL);
    if (pt_base + 4096 > gPc.RamSize) return -1;
    uint32_t pte = *(uint32_t *)(gPc.Ram + pt_base + pte_idx * 4U);
    if (!(pte & 1U)) return -1;
    *out_gpa = (uint64_t)(pte & 0xFFFFF000U) | (gva & 0xFFFULL);
    return 0;
}

static void read_paging_crs(uint64_t *cr0, uint64_t *cr3, uint64_t *cr4) {
    *cr0 = vmx_read(VMCS_GUEST_CR0);
    if (*cr0 & 0x80000000ULL) {
        *cr3 = vmx_read(VMCS_GUEST_CR3);
        *cr4 = vmx_read(VMCS_GUEST_CR4);
    } else {
        *cr3 = *cr4 = 0;
    }
}

static void fetch_guest_bytes(uint64_t gva, uint64_t cr0, uint64_t cr3, uint64_t cr4, uint8_t *dst, uint32_t len) {
    uint32_t off = 0;
    while (off < len) {
        uint64_t cur_gva = gva + off;
        uint32_t chunk = 4096U - (uint32_t)(cur_gva & 0xFFFULL);
        if (chunk > len - off) chunk = len - off;
        uint64_t gpa = 0;
        uint8_t *hp = (gva_to_gpa_cached(cur_gva, cr0, cr3, cr4, &gpa) == 0) ? gpa_to_host_ram(gpa) : NULL;
        if (hp) u_memcpy(dst + off, hp, chunk);
        else    u_memset(dst + off, 0x90, chunk);
        off += chunk;
    }
}

static uint64_t *gpr_ptr(GUEST_GPRS *g, uint64_t *rsp_cache, int reg) {
    switch (reg & 7) {
        case 0: return &g->rax;
        case 1: return &g->rcx;
        case 2: return &g->rdx;
        case 3: return &g->rbx;
        case 4: return rsp_cache;
        case 5: return &g->rbp;
        case 6: return &g->rsi;
        default: return &g->rdi;
    }
}

static uint32_t read_gpr_sized(GUEST_GPRS *g, uint64_t *rsp_cache, int reg, int size) {
    if (size == 1) {
        uint64_t *p = gpr_ptr(g, rsp_cache, reg & 3);
        return (reg & 4) ? (uint32_t)((*p >> 8) & 0xFFULL) : (uint32_t)(*p & 0xFFULL);
    }
    uint64_t v = *gpr_ptr(g, rsp_cache, reg);
    return (size == 2) ? (uint32_t)(v & 0xFFFFULL) : (uint32_t)(v & 0xFFFFFFFFULL);
}

static void write_gpr_sized(GUEST_GPRS *g, uint64_t *rsp_cache, int reg, int size, uint32_t val) {
    if (size == 1) {
        uint64_t *p = gpr_ptr(g, rsp_cache, reg & 3);
        if (reg & 4) *p = (*p & ~0xFF00ULL) | (((uint64_t)val & 0xFFULL) << 8);
        else         *p = (*p & ~0xFFULL)   | ((uint64_t)val & 0xFFULL);
        return;
    }
    uint64_t *p = gpr_ptr(g, rsp_cache, reg);
    if (size == 2) *p = (*p & ~0xFFFFULL) | (val & 0xFFFFULL);
    else           *p = (*p & ~0xFFFFFFFFULL) | (uint64_t)val;
}

static uint64_t guest_seg_base(int seg_idx) {
    static const uint16_t fields[6] = {
        VMCS_GUEST_ES_BASE, VMCS_GUEST_CS_BASE, VMCS_GUEST_SS_BASE,
        VMCS_GUEST_DS_BASE, VMCS_GUEST_FS_BASE, VMCS_GUEST_GS_BASE
    };
    return vmx_read(fields[seg_idx % 6]);
}

/* Emulate Port I/O (single IN/OUT and fast batched REP INS / REP OUTS!) */
static void handle_io_exit(GUEST_GPRS *g, uint64_t qual, uint32_t instr_len) {
    uint8_t  size   = (uint8_t)((qual & 7ULL) + 1ULL);
    int      is_in  = (int)((qual >> 3) & 1ULL);
    int      is_str = (int)((qual >> 4) & 1ULL);
    int      is_rep = (int)((qual >> 5) & 1ULL);
    uint16_t port   = (uint16_t)((qual >> 16) & 0xFFFFULL);

    if (!is_str) {
        if (is_in) {
            uint32_t v = pc_io_read(&gPc, port, size);
            uint64_t rsp_dummy = 0;
            write_gpr_sized(g, &rsp_dummy, 0 /* EAX */, size, v);
        } else {
            uint64_t rsp_dummy = 0;
            uint32_t v = read_gpr_sized(g, &rsp_dummy, 0 /* EAX */, size);
            pc_io_write(&gPc, port, size, v);
        }
        vmx_write(VMCS_GUEST_RIP, vmx_read(VMCS_GUEST_RIP) + instr_len);
        return;
    }

    /* String I/O: INS (ES:EDI/DI) or OUTS (Seg:ESI/SI) */
    uint32_t cs_ar = (uint32_t)vmx_read(VMCS_GUEST_CS_AR);
    int d32 = (cs_ar >> 14) & 1; /* Default 32-bit vs 16-bit operand/address size */

    /* Fetch prefix bytes at CS:RIP to check 0x67 address-size override & segment override */
    uint64_t cs_base = vmx_read(VMCS_GUEST_CS_BASE);
    uint64_t rip     = vmx_read(VMCS_GUEST_RIP);
    uint64_t cr0, cr3, cr4;
    read_paging_crs(&cr0, &cr3, &cr4);
    uint8_t pbuf[8];
    uint32_t plen = (instr_len < 8) ? instr_len : 8;
    fetch_guest_bytes(cs_base + rip, cr0, cr3, cr4, pbuf, plen);
    int addr32 = d32;
    int src_seg = 3; /* DS */
    for (uint32_t i = 0; i < plen; i++) {
        uint8_t b = pbuf[i];
        if (b == 0x67) addr32 = !d32;
        else if (b == 0x26) src_seg = 0; /* ES */
        else if (b == 0x2E) src_seg = 1; /* CS */
        else if (b == 0x36) src_seg = 2; /* SS */
        else if (b == 0x3E) src_seg = 3; /* DS */
        else if (b == 0x64) src_seg = 4; /* FS */
        else if (b == 0x65) src_seg = 5; /* GS */
        else if (b != 0x66 && b != 0xF2 && b != 0xF3) break;
    }

    uint64_t rflags = vmx_read(VMCS_GUEST_RFLAGS);
    int df = (rflags >> 10) & 1;
    int64_t step = df ? -(int64_t)size : (int64_t)size;
    uint64_t count = is_rep ? (addr32 ? (g->rcx & 0xFFFFFFFFULL) : (g->rcx & 0xFFFFULL)) : 1ULL;
    uint64_t seg_base = is_in ? vmx_read(VMCS_GUEST_ES_BASE) : guest_seg_base(src_seg);

    while (count > 0) {
        uint64_t off = is_in
                     ? (addr32 ? (g->rdi & 0xFFFFFFFFULL) : (g->rdi & 0xFFFFULL))
                     : (addr32 ? (g->rsi & 0xFFFFFFFFULL) : (g->rsi & 0xFFFFULL));
        uint64_t gpa = 0;
        if (gva_to_gpa_cached(seg_base + off, cr0, cr3, cr4, &gpa) != 0) break;

        if (is_in) {
            uint32_t v = pc_io_read(&gPc, port, size);
            uint8_t *dst = gpa_to_host_ram(gpa);
            if (dst) u_memcpy(dst, &v, size);
            else     pc_mmio_write(&gPc, gpa, size, v);
            uint64_t next = (uint64_t)((int64_t)off + step);
            if (addr32) g->rdi = (g->rdi & ~0xFFFFFFFFULL) | (next & 0xFFFFFFFFULL);
            else        g->rdi = (g->rdi & ~0xFFFFULL)     | (next & 0xFFFFULL);
        } else {
            uint32_t v = 0;
            uint8_t *src = gpa_to_host_ram(gpa);
            if (src) u_memcpy(&v, src, size);
            else     v = pc_mmio_read(&gPc, gpa, size);
            pc_io_write(&gPc, port, size, v);
            uint64_t next = (uint64_t)((int64_t)off + step);
            if (addr32) g->rsi = (g->rsi & ~0xFFFFFFFFULL) | (next & 0xFFFFFFFFULL);
            else        g->rsi = (g->rsi & ~0xFFFFULL)     | (next & 0xFFFFULL);
        }
        count--;
        if (is_rep) {
            if (addr32) g->rcx = (g->rcx & ~0xFFFFFFFFULL) | (count & 0xFFFFFFFFULL);
            else        g->rcx = (g->rcx & ~0xFFFFULL)     | (count & 0xFFFFULL);
        }
    }

    vmx_write(VMCS_GUEST_RIP, rip + instr_len);
}

/* Decode & Emulate x86 MMIO Instructions (Planar VGA 0xA0000, IOAPIC, LAPIC) */
#define RFL_CF 0x001U
#define RFL_PF 0x004U
#define RFL_AF 0x010U
#define RFL_ZF 0x040U
#define RFL_SF 0x080U
#define RFL_OF 0x800U
#define RFL_ARITH (RFL_CF | RFL_PF | RFL_AF | RFL_ZF | RFL_SF | RFL_OF)

static uint32_t sz_mask(int sz) { return (sz == 1) ? 0xFFU : (sz == 2) ? 0xFFFFU : 0xFFFFFFFFU; }
static uint32_t sz_sign(int sz) { return (sz == 1) ? 0x80U : (sz == 2) ? 0x8000U : 0x80000000U; }

/* Compute arithmetic flags for op: 0=ADD 1=OR 4=AND 5=SUB 6=XOR 7=CMP, plus 8=TEST */
static void set_alu_flags(int op, uint32_t a, uint32_t b, uint32_t r, int sz) {
    uint32_t m = sz_mask(sz), s = sz_sign(sz);
    a &= m; b &= m; r &= m;
    uint64_t f = vmx_read(VMCS_GUEST_RFLAGS) & ~(uint64_t)RFL_ARITH;
    if (r == 0) f |= RFL_ZF;
    if (r & s)  f |= RFL_SF;
    uint8_t lo = (uint8_t)r; lo ^= lo >> 4; lo ^= lo >> 2; lo ^= lo >> 1;
    if (!(lo & 1)) f |= RFL_PF;
    if (op == 0) { /* ADD */
        if (r < a) f |= RFL_CF;
        if ((~(a ^ b) & (a ^ r)) & s) f |= RFL_OF;
        if ((a ^ b ^ r) & 0x10U) f |= RFL_AF;
    } else if (op == 5 || op == 7) { /* SUB / CMP */
        if (a < b) f |= RFL_CF;
        if (((a ^ b) & (a ^ r)) & s) f |= RFL_OF;
        if ((a ^ b ^ r) & 0x10U) f |= RFL_AF;
    }
    vmx_write(VMCS_GUEST_RFLAGS, f);
}

static uint32_t alu_apply(int op, uint32_t a, uint32_t b) {
    switch (op) {
        case 0: return a + b;
        case 1: return a | b;
        case 4: case 8: return a & b;
        case 5: case 7: return a - b;
        case 6: return a ^ b;
        default: return a;
    }
}
static void handle_ept_mmio_exit(GUEST_GPRS *g, uint64_t fault_gpa) {
    uint64_t cs_base = vmx_read(VMCS_GUEST_CS_BASE);
    uint64_t rip     = vmx_read(VMCS_GUEST_RIP);
    uint32_t cs_ar   = (uint32_t)vmx_read(VMCS_GUEST_CS_AR);
    int d32 = (cs_ar >> 14) & 1;
    uint64_t cr0, cr3, cr4;
    read_paging_crs(&cr0, &cr3, &cr4);

    uint8_t ibuf[15];
    fetch_guest_bytes(cs_base + rip, cr0, cr3, cr4, ibuf, 15);
    uint64_t rsp_orig = 0, rsp_val = 0;
    int rsp_loaded = 0;
    /* Load RSP lazily only if rare stack-pointer MMIO operand occurs */
    #define ENSURE_RSP() do { if (!rsp_loaded) { rsp_orig = rsp_val = vmx_read(VMCS_GUEST_RSP); rsp_loaded = 1; } } while (0)

    int pos = 0, op_size = d32 ? 4 : 2, addr32 = d32, is_rep = 0;
    while (pos < 6) {
        uint8_t p = ibuf[pos];
        if (p == 0x66) { op_size = d32 ? 2 : 4; pos++; }
        else if (p == 0x67) { addr32 = !d32; pos++; }
        else if (p == 0xF2 || p == 0xF3) { is_rep = 1; pos++; }
        else if (p == 0x26 || p == 0x2E || p == 0x36 || p == 0x3E || p == 0x64 || p == 0x65 || p == 0xF0) { pos++; }
        else break;
    }

    uint8_t op = ibuf[pos++];

    /* Helper lambda-style macro to compute ModR/M byte length (fault_gpa already known from VMCS!) */
    #define SKIP_MODRM() \
        uint8_t modrm = ibuf[pos++]; \
        uint8_t mod = (modrm >> 6) & 3U; \
        uint8_t reg = (modrm >> 3) & 7U; \
        uint8_t rm  = modrm & 7U; \
        if (reg == 4) ENSURE_RSP(); \
        (void)reg; \
        if (mod != 3) { \
            if (addr32) { \
                if (rm == 4) { uint8_t sib = ibuf[pos++]; if (mod == 0 && (sib & 7U) == 5) pos += 4; } \
                if (mod == 0 && rm == 5) pos += 4; \
                else if (mod == 1) pos += 1; \
                else if (mod == 2) pos += 4; \
            } else { \
                if (mod == 0 && rm == 6) pos += 2; \
                else if (mod == 1) pos += 1; \
                else if (mod == 2) pos += 2; \
            } \
        }

    if (op == 0x88 || op == 0x89) { /* MOV r/m, r */
        int sz = (op == 0x88) ? 1 : op_size;
        SKIP_MODRM();
        pc_mmio_write(&gPc, fault_gpa, (uint8_t)sz, read_gpr_sized(g, &rsp_val, reg, sz));
    } else if (op == 0x8A || op == 0x8B) { /* MOV r, r/m */
        int sz = (op == 0x8A) ? 1 : op_size;
        SKIP_MODRM();
        write_gpr_sized(g, &rsp_val, reg, sz, pc_mmio_read(&gPc, fault_gpa, (uint8_t)sz));
    } else if (op == 0xC6 || op == 0xC7) { /* MOV r/m, imm */
        int sz = (op == 0xC6) ? 1 : op_size;
        SKIP_MODRM();
        uint32_t imm = 0;
        u_memcpy(&imm, &ibuf[pos], (size_t)sz);
        pos += sz;
        pc_mmio_write(&gPc, fault_gpa, (uint8_t)sz, imm);
    } else if (op >= 0xA0 && op <= 0xA3) { /* MOV AL/AX/EAX <-> moffs */
        int sz = (op & 1) ? op_size : 1;
        pos += addr32 ? 4 : 2;
        if (op <= 0xA1) write_gpr_sized(g, &rsp_val, 0, sz, pc_mmio_read(&gPc, fault_gpa, (uint8_t)sz));
        else            pc_mmio_write(&gPc, fault_gpa, (uint8_t)sz, read_gpr_sized(g, &rsp_val, 0, sz));
    } else if (op == 0x86 || op == 0x87) { /* XCHG r, r/m (used by VGA latch loads!) */
        int sz = (op == 0x86) ? 1 : op_size;
        SKIP_MODRM();
        uint32_t old_m = pc_mmio_read(&gPc, fault_gpa, (uint8_t)sz);
        uint32_t old_r = read_gpr_sized(g, &rsp_val, reg, sz);
        pc_mmio_write(&gPc, fault_gpa, (uint8_t)sz, old_r);
        write_gpr_sized(g, &rsp_val, reg, sz, old_m);
    } else if (op == 0x84 || op == 0x85) { /* TEST r/m, r */
        int sz = (op & 1) ? op_size : 1;
        SKIP_MODRM();
        uint32_t mv = pc_mmio_read(&gPc, fault_gpa, (uint8_t)sz);
        uint32_t rv = read_gpr_sized(g, &rsp_val, reg, sz);
        set_alu_flags(8, mv, rv, mv & rv, sz);
    } else if (op >= 0x38 && op <= 0x3B) { /* CMP r/m,r (38/39) or CMP r,r/m (3A/3B) */
        int sz = (op & 1) ? op_size : 1;
        SKIP_MODRM();
        uint32_t mv = pc_mmio_read(&gPc, fault_gpa, (uint8_t)sz);
        uint32_t rv = read_gpr_sized(g, &rsp_val, reg, sz);
        if (op <= 0x39) set_alu_flags(7, mv, rv, mv - rv, sz);
        else            set_alu_flags(7, rv, mv, rv - mv, sz);
    } else if (op == 0xF6 || op == 0xF7) { /* TEST r/m, imm (/0) */
        int sz = (op == 0xF6) ? 1 : op_size;
        SKIP_MODRM();
        uint32_t mv = pc_mmio_read(&gPc, fault_gpa, (uint8_t)sz);
        if (reg == 0 || reg == 1) {
            uint32_t imm = 0;
            u_memcpy(&imm, &ibuf[pos], (size_t)sz);
            pos += sz;
            set_alu_flags(8, mv, imm, mv & imm, sz);
        } else if (reg == 2) { /* NOT */
            pc_mmio_write(&gPc, fault_gpa, (uint8_t)sz, ~mv);
        }
    } else if (op == 0x08 || op == 0x09 || op == 0x20 || op == 0x21 || op == 0x30 || op == 0x31 ||
               op == 0x00 || op == 0x01 || op == 0x28 || op == 0x29) {
        /* ADD / OR / AND / SUB / XOR r/m, r */
        int sz = (op & 1) ? op_size : 1;
        int aop = (op >> 3) & 7; /* 0=ADD 1=OR 4=AND 5=SUB 6=XOR */
        SKIP_MODRM();
        uint32_t mv = pc_mmio_read(&gPc, fault_gpa, (uint8_t)sz);
        uint32_t rv = read_gpr_sized(g, &rsp_val, reg, sz);
        uint32_t res = alu_apply(aop, mv, rv);
        pc_mmio_write(&gPc, fault_gpa, (uint8_t)sz, res);
        set_alu_flags(aop, mv, rv, res, sz);
    } else if (op == 0x0A || op == 0x0B || op == 0x22 || op == 0x23 || op == 0x32 || op == 0x33 ||
               op == 0x02 || op == 0x03 || op == 0x2A || op == 0x2B) {
        /* ADD / OR / AND / SUB / XOR r, r/m */
        int sz = (op & 1) ? op_size : 1;
        int aop = (op >> 3) & 7;
        SKIP_MODRM();
        uint32_t mv = pc_mmio_read(&gPc, fault_gpa, (uint8_t)sz);
        uint32_t rv = read_gpr_sized(g, &rsp_val, reg, sz);
        uint32_t res = alu_apply(aop, rv, mv);
        write_gpr_sized(g, &rsp_val, reg, sz, res);
        set_alu_flags(aop, rv, mv, res, sz);
    } else if (op == 0x80 || op == 0x81 || op == 0x83) {
        /* ALU r/m, imm */
        int sz = (op == 0x80) ? 1 : op_size;
        int imm_sz = (op == 0x83) ? 1 : sz;
        SKIP_MODRM();
        uint32_t imm = 0;
        if (imm_sz == 1) imm = (uint32_t)(int32_t)(int8_t)ibuf[pos];
        else u_memcpy(&imm, &ibuf[pos], (size_t)imm_sz);
        pos += imm_sz;
        uint32_t mv = pc_mmio_read(&gPc, fault_gpa, (uint8_t)sz);
        uint32_t res = alu_apply(reg, mv, imm);
        if (reg != 7) pc_mmio_write(&gPc, fault_gpa, (uint8_t)sz, res);
        set_alu_flags(reg, mv, imm, res, sz);
    } else if (op == 0xAA || op == 0xAB) {
        /* STOSB / STOSW / STOSD (+ REP) */
        int sz = (op == 0xAA) ? 1 : op_size;
        uint32_t val = read_gpr_sized(g, &rsp_val, 0, sz);
        uint64_t rflags = vmx_read(VMCS_GUEST_RFLAGS);
        int64_t step = ((rflags >> 10) & 1) ? -(int64_t)sz : (int64_t)sz;
        uint64_t cnt = is_rep ? (addr32 ? (g->rcx & 0xFFFFFFFFULL) : (g->rcx & 0xFFFFULL)) : 1ULL;
        uint64_t es_base = vmx_read(VMCS_GUEST_ES_BASE);
        while (cnt > 0) {
            uint64_t di = addr32 ? (g->rdi & 0xFFFFFFFFULL) : (g->rdi & 0xFFFFULL);
            uint64_t gpa = 0;
            if (gva_to_gpa_cached(es_base + di, cr0, cr3, cr4, &gpa) != 0) break;
            uint8_t *hp = (!gPc.PlanarA0000Active || gpa < 0xA0000ULL || gpa >= 0xB0000ULL) ? gpa_to_host_ram(gpa) : NULL;
            if (hp) u_memcpy(hp, &val, (size_t)sz);
            else    pc_mmio_write(&gPc, gpa, (uint8_t)sz, val);
            uint64_t ndi = (uint64_t)((int64_t)di + step);
            if (addr32) g->rdi = (g->rdi & ~0xFFFFFFFFULL) | (ndi & 0xFFFFFFFFULL);
            else        g->rdi = (g->rdi & ~0xFFFFULL)     | (ndi & 0xFFFFULL);
            cnt--;
            if (is_rep) {
                if (addr32) g->rcx = (g->rcx & ~0xFFFFFFFFULL) | (cnt & 0xFFFFFFFFULL);
                else        g->rcx = (g->rcx & ~0xFFFFULL)     | (cnt & 0xFFFFULL);
            }
        }
    } else if (op == 0xA4 || op == 0xA5) {
        /* MOVSB / MOVSW / MOVSD (+ REP) */
        int sz = (op == 0xA4) ? 1 : op_size;
        uint64_t rflags = vmx_read(VMCS_GUEST_RFLAGS);
        int64_t step = ((rflags >> 10) & 1) ? -(int64_t)sz : (int64_t)sz;
        uint64_t cnt = is_rep ? (addr32 ? (g->rcx & 0xFFFFFFFFULL) : (g->rcx & 0xFFFFULL)) : 1ULL;
        uint64_t ds_base = vmx_read(VMCS_GUEST_DS_BASE);
        uint64_t es_base = vmx_read(VMCS_GUEST_ES_BASE);
        while (cnt > 0) {
            uint64_t si = addr32 ? (g->rsi & 0xFFFFFFFFULL) : (g->rsi & 0xFFFFULL);
            uint64_t di = addr32 ? (g->rdi & 0xFFFFFFFFULL) : (g->rdi & 0xFFFFULL);
            uint64_t sgpa = 0, dgpa = 0;
            if (gva_to_gpa_cached(ds_base + si, cr0, cr3, cr4, &sgpa) != 0 ||
                gva_to_gpa_cached(es_base + di, cr0, cr3, cr4, &dgpa) != 0) break;
            uint32_t v = 0;
            uint8_t *shp = (!gPc.PlanarA0000Active || sgpa < 0xA0000ULL || sgpa >= 0xB0000ULL) ? gpa_to_host_ram(sgpa) : NULL;
            if (shp) u_memcpy(&v, shp, (size_t)sz);
            else     v = pc_mmio_read(&gPc, sgpa, (uint8_t)sz);
            uint8_t *dhp = (!gPc.PlanarA0000Active || dgpa < 0xA0000ULL || dgpa >= 0xB0000ULL) ? gpa_to_host_ram(dgpa) : NULL;
            if (dhp) u_memcpy(dhp, &v, (size_t)sz);
            else     pc_mmio_write(&gPc, dgpa, (uint8_t)sz, v);
            uint64_t nsi = (uint64_t)((int64_t)si + step), ndi = (uint64_t)((int64_t)di + step);
            if (addr32) {
                g->rsi = (g->rsi & ~0xFFFFFFFFULL) | (nsi & 0xFFFFFFFFULL);
                g->rdi = (g->rdi & ~0xFFFFFFFFULL) | (ndi & 0xFFFFFFFFULL);
            } else {
                g->rsi = (g->rsi & ~0xFFFFULL) | (nsi & 0xFFFFULL);
                g->rdi = (g->rdi & ~0xFFFFULL) | (ndi & 0xFFFFULL);
            }
            cnt--;
            if (is_rep) {
                if (addr32) g->rcx = (g->rcx & ~0xFFFFFFFFULL) | (cnt & 0xFFFFFFFFULL);
                else        g->rcx = (g->rcx & ~0xFFFFULL)     | (cnt & 0xFFFFULL);
            }
        }
    } else if (op == 0x0F) {
        uint8_t op2 = ibuf[pos++];
        if (op2 == 0xB6 || op2 == 0xB7) { /* MOVZX r, r/m8/16 */
            int sz = (op2 == 0xB6) ? 1 : 2;
            SKIP_MODRM();
            uint32_t v = pc_mmio_read(&gPc, fault_gpa, (uint8_t)sz);
            write_gpr_sized(g, &rsp_val, reg, op_size, v);
        } else {
            uint32_t hw_len = (uint32_t)vmx_read(VMCS_EXIT_INSTR_LEN);
            static int unk0f = 0;
            if (unk0f++ < 16) { log_str("MMIO: unhandled 0F op="); log_hex(op2); log_str(" RIP="); log_hex(rip); log_str(" GPA="); log_hex(fault_gpa); log_str("\r\n"); }
            pos = (hw_len > 0 && hw_len <= 15) ? (int)hw_len : (pos + 1);
        }
    } else {
        uint32_t hw_len = (uint32_t)vmx_read(VMCS_EXIT_INSTR_LEN);
        static int unk = 0;
        if (unk++ < 16) { log_str("MMIO: unhandled op="); log_hex(op); log_str(" RIP="); log_hex(rip); log_str(" GPA="); log_hex(fault_gpa); log_str("\r\n"); }
        pos = (hw_len > 0 && hw_len <= 15) ? (int)hw_len : 1;
    }
    #undef SKIP_MODRM
    #undef ENSURE_RSP

    if (rsp_loaded && rsp_val != rsp_orig) vmx_write(VMCS_GUEST_RSP, rsp_val);
    vmx_write(VMCS_GUEST_RIP, rip + (uint64_t)pos);
}

/* =========================================================================
 * UEFI Keyboard & Mouse (Multi-Handle SimplePointer + Direct UsbIo HID Fallback)
 * ========================================================================= */
#define MAX_UEFI_MICE 8
static EFI_SIMPLE_POINTER_PROTOCOL   *gMice[MAX_UEFI_MICE];
static uint8_t                        gMousePrevBtns[MAX_UEFI_MICE];
static uint32_t                       gMouseCount = 0;

static EFI_ABSOLUTE_POINTER_PROTOCOL *gAbsMice[MAX_UEFI_MICE];
static uint32_t                       gAbsMouseCount = 0;

typedef struct {
    EFI_USB_IO_PROTOCOL *UsbIo;
    uint8_t              Endpoint;
    uint8_t              PktLen;
    uint8_t              SyncMode;    /* 1 = switched from async timer to 1ms SyncInterrupt SMI poll */
    uint8_t              BootMode;    /* 1 = standard 3/4-byte HID Boot Protocol */
    uint8_t              HasReportId; /* 1 = byte[0] is ReportId */
    uint8_t              ReportId;
    uint8_t              IsAbsolute;  /* 1 = Absolute 0..32767 tablet (e.g. GL.iNet IP-KVM If=1 / usb-tablet) */
    uint16_t             BtnBit, BtnCnt;
    uint16_t             XBit, XBits;
    uint16_t             YBit, YBits;
    uint16_t             WBit, WBits;
    int32_t              XMin, XMax;
    int32_t              YMin, YMax;
} RAW_USB_MOUSE_HOOK;

static RAW_USB_MOUSE_HOOK gRawUsbHooks[6];
static uint32_t           gRawUsbHookCount = 0;
static volatile int32_t   gRawUsbDx = 0, gRawUsbDy = 0, gRawUsbDz = 0;
static volatile int32_t   gRawAbsX  = 16384, gRawAbsY = 16384;
static volatile uint8_t   gRawUsbBtns = 0, gRawUsbDirty = 0, gRawAbsDirty = 0;
static volatile uint32_t  gRawUsbPkts = 0, gRawUsbSyncPkts = 0, gRawUsbCbCalls = 0;
static uint32_t           gSimpPtrEvts = 0, gAbsPtrEvts = 0, gInputPolls = 0, gMaxAbsBatch = 0;
static int                gAbsTrackInit = 0;
static int32_t            gAbsEstX = 400, gAbsEstY = 300;
static uint8_t            gLastPushedBtns = 0;
static uint8_t            gLastQueuedBtns = 0;
static uint8_t            gBtnQueue[16];
static uint8_t            gBtnQHead = 0, gBtnQTail = 0, gBtnQCount = 0;

static void enqueue_abs_btn_state(uint8_t b) {
    b &= 0x07U;
    if (b == gLastQueuedBtns) return;
    gLastQueuedBtns = b;
    if (gBtnQCount < sizeof(gBtnQueue)) {
        gBtnQueue[gBtnQTail] = b;
        gBtnQTail = (uint8_t)((gBtnQTail + 1U) % sizeof(gBtnQueue));
        gBtnQCount++;
    } else {
        /* Overwrite oldest last slot so latest release state is never lost */
        uint8_t last = (uint8_t)((gBtnQTail + sizeof(gBtnQueue) - 1U) % sizeof(gBtnQueue));
        gBtnQueue[last] = b;
    }
}

static uint8_t pop_abs_btn_state(void) {
    if (gBtnQCount == 0) return gLastPushedBtns;
    uint8_t b = gBtnQueue[gBtnQHead];
    gBtnQHead = (uint8_t)((gBtnQHead + 1U) % sizeof(gBtnQueue));
    gBtnQCount--;
    return b;
}

/* Pure-C zero-overhead PS/2 cursor & click pump:
 * Advances Windows XP's PS/2 cursor smoothly to (gRawAbsX, gRawAbsY) as soon as the virtual
 * i8042 finishes delivering the previous 3/4-byte packet, then delivers queued clicks/taps
 * at the exact destination pixel with <10 ms latency and zero trailing glide! */
static void pump_abs_mouse_fast(void) {
    if (!gRawAbsDirty && gBtnQCount == 0 && (!gAbsTrackInit || gRawUsbDz == 0)) return;
    if (!gPc.Ps2.MouseReporting || (gPc.Ps2.CmdByte & 0x20U)) return;
    if (gPc.Ps2.AuxCount != 0U || (gPc.Ps2.Status & 0x20U)) return;

    int32_t gw = 800, gh = 600;
    if ((gPc.Vga.VbeRegs[VBE_DISPI_INDEX_ENABLE] & VBE_DISPI_ENABLED) &&
        gPc.Vga.VbeRegs[VBE_DISPI_INDEX_XRES] >= 320 &&
        gPc.Vga.VbeRegs[VBE_DISPI_INDEX_YRES] >= 200) {
        gw = (int32_t)gPc.Vga.VbeRegs[VBE_DISPI_INDEX_XRES];
        gh = (int32_t)gPc.Vga.VbeRegs[VBE_DISPI_INDEX_YRES];
    } else {
        gw = 640; gh = 480;
    }

    int32_t tx = (gRawAbsX * gw) / 32768;
    int32_t ty = (gRawAbsY * gh) / 32768;
    if (!gAbsTrackInit) {
        gAbsEstX = tx;
        gAbsEstY = ty;
        gAbsTrackInit = 1;
    }

    int32_t rem_x = tx - gAbsEstX;
    int32_t rem_y = ty - gAbsEstY;
    int32_t dz = -gRawUsbDz;
    gRawUsbDz = 0;
    if (dz > 127) dz = 127; else if (dz < -127) dz = -127;

    if (rem_x != 0 || rem_y != 0) {
        int32_t sx = (rem_x > 12) ? 12 : ((rem_x < -12) ? -12 : rem_x);
        int32_t sy = (rem_y > 12) ? 12 : ((rem_y < -12) ? -12 : rem_y);
        gAbsEstX += sx;
        gAbsEstY += sy;

        int32_t out_dx = sx;
        int32_t out_dy = -sy; /* PS/2 Y is up-positive! */
        if (gAbsEstX == tx) {
            if (tx <= 2 && sx < 0) out_dx -= 8;
            else if (tx >= gw - 3 && sx > 0) out_dx += 8;
        }
        if (gAbsEstY == ty) {
            if (ty <= 2 && sy < 0) out_dy += 8;
            else if (ty >= gh - 3 && sy > 0) out_dy -= 8;
        }
        pc_ps2_push_mouse_ex(&gPc, (int16_t)out_dx, (int16_t)out_dy, (int8_t)dz, gLastPushedBtns);
    } else if (gBtnQCount > 0 || dz != 0) {
        uint8_t nb = (gBtnQCount > 0) ? pop_abs_btn_state() : gLastPushedBtns;
        gLastPushedBtns = nb;
        pc_ps2_push_mouse_ex(&gPc, 0, 0, (int8_t)dz, nb);
    }

    if (gAbsEstX == tx && gAbsEstY == ty && gBtnQCount == 0 && gRawUsbDz == 0) {
        gRawAbsDirty = 0;
    }
}

static uint32_t extract_unsigned_bits(const uint8_t *buf, uint32_t buf_bytes, uint32_t bit_off, uint32_t bit_len) {
    if (bit_len == 0 || bit_len > 24 || (bit_off + bit_len) > buf_bytes * 8U) return 0;
    uint32_t acc = 0;
    for (uint32_t i = 0; i < bit_len; i++) {
        uint32_t bpos = bit_off + i;
        if (buf[bpos >> 3] & (1U << (bpos & 7U))) acc |= (1U << i);
    }
    return acc;
}

static int32_t extract_signed_bits(const uint8_t *buf, uint32_t buf_bytes, uint32_t bit_off, uint32_t bit_len) {
    if (bit_len == 0 || bit_len > 24 || (bit_off + bit_len) > buf_bytes * 8U) return 0;
    uint32_t acc = extract_unsigned_bits(buf, buf_bytes, bit_off, bit_len);
    if (acc & (1U << (bit_len - 1U))) acc |= (~0U << bit_len);
    return (int32_t)acc;
}

/* Parse USB HID Report Descriptor for both Relative Mice AND Absolute Tablets (GL.iNet KVM / PiKVM / usb-tablet!) */
static int parse_hid_mouse_report_desc(const uint8_t *d, uint32_t len, RAW_USB_MOUSE_HOOK *out) {
    uint16_t rep_bit_off[256];
    u_memset(rep_bit_off, 0, sizeof(rep_bit_off));

    uint32_t usage_page = 0, rep_size = 0, rep_count = 0;
    int32_t  log_min = 0, log_max = 0;
    uint8_t  cur_rep_id = 0, has_rep_id = 0;
    uint32_t usages[16];
    uint32_t n_usages = 0, usage_min = 0, has_umin = 0;
    int      coll_depth = 0, in_mouse_app = 0;
    int      found_btn = 0, found_x = 0, found_y = 0, found_w = 0;

    uint32_t pos = 0;
    while (pos < len) {
        uint8_t b = d[pos++];
        if (b == 0xFEU) { /* Long item */
            if (pos + 2 > len) break;
            uint8_t dlen = d[pos];
            pos += 2U + dlen;
            continue;
        }
        uint32_t sz_code = b & 0x03U;
        uint32_t sz      = (sz_code == 3U) ? 4U : sz_code;
        uint32_t type    = (b >> 2) & 0x03U;
        uint32_t tag     = (b >> 4) & 0x0FU;
        if (pos + sz > len) break;

        uint32_t uval = 0;
        for (uint32_t i = 0; i < sz; i++) uval |= ((uint32_t)d[pos + i] << (i * 8U));
        int32_t sval = (sz == 1U) ? (int32_t)(int8_t)uval
                     : ((sz == 2U) ? (int32_t)(int16_t)uval : (int32_t)uval);
        pos += sz;

        if (type == 1U) { /* Global */
            if (tag == 0x0U) usage_page = uval;
            else if (tag == 0x1U) log_min = sval;
            else if (tag == 0x2U) log_max = (log_min >= 0 && sval < log_min) ? (int32_t)uval : sval;
            else if (tag == 0x7U) rep_size = uval;
            else if (tag == 0x8U) { cur_rep_id = (uint8_t)(uval & 0xFFU); has_rep_id = 1; }
            else if (tag == 0x9U) rep_count = uval;
        } else if (type == 2U) { /* Local */
            if (tag == 0x0U && n_usages < 16U) usages[n_usages++] = uval;
            else if (tag == 0x1U) { usage_min = uval; has_umin = 1; }
        } else if (type == 0U) { /* Main */
            if (tag == 0xAU) { /* Collection */
                if (coll_depth == 0 && n_usages > 0) {
                    if ((usage_page == 0x01U && (usages[0] == 0x02U || usages[0] == 0x01U)) ||
                        (usage_page == 0x0DU && usages[0] >= 0x01U && usages[0] <= 0x05U)) {
                        in_mouse_app = 1;
                    }
                }
                coll_depth++;
            } else if (tag == 0xCU) { /* End Collection */
                if (coll_depth > 0) coll_depth--;
                if (coll_depth == 0) in_mouse_app = 0;
            } else if (tag == 0x8U) { /* Input */
                uint16_t boff = rep_bit_off[cur_rep_id];
                if (in_mouse_app && !(uval & 0x01U)) { /* Data (not Constant padding) */
                    if (!found_x && cur_rep_id != out->ReportId) {
                        found_btn = 0; found_w = 0;
                        out->BtnBit = 0; out->BtnCnt = 0; out->WBit = 0; out->WBits = 0;
                    }
                    if (!found_x || cur_rep_id == out->ReportId) {
                        out->HasReportId = has_rep_id;
                        out->ReportId    = cur_rep_id;
                        if ((usage_page == 0x09U || (usage_page == 0x0DU && rep_size == 1U)) && !found_btn && rep_count > 0) {
                            found_btn   = 1;
                            out->BtnBit = boff;
                            out->BtnCnt = (uint16_t)((rep_count > 5U) ? 5U : rep_count);
                        } else if (usage_page == 0x01U && rep_size >= 8U) { /* Generic Desktop Relative OR Absolute! */
                            uint8_t is_abs = (uval & 0x04U) ? 0U : 1U;
                            int32_t lmin = is_abs ? log_min : 0;
                            int32_t lmax = (is_abs && log_max > log_min) ? log_max : (int32_t)((1U << rep_size) - 1U);
                            for (uint32_t c = 0; c < rep_count; c++) {
                                uint32_t u = (c < n_usages) ? usages[c]
                                           : (has_umin ? (usage_min + c) : (n_usages ? usages[n_usages - 1] : 0));
                                uint16_t fbit = (uint16_t)(boff + c * rep_size);
                                if (u == 0x30U && !found_x) {
                                    found_x = 1; out->IsAbsolute = is_abs;
                                    out->XBit = fbit; out->XBits = (uint16_t)rep_size;
                                    out->XMin = lmin; out->XMax = lmax;
                                } else if (u == 0x31U && !found_y) {
                                    found_y = 1; out->IsAbsolute = is_abs;
                                    out->YBit = fbit; out->YBits = (uint16_t)rep_size;
                                    out->YMin = lmin; out->YMax = lmax;
                                } else if (u == 0x38U && !found_w) {
                                    found_w = 1; out->WBit = fbit; out->WBits = (uint16_t)rep_size;
                                }
                            }
                        }
                    }
                }
                rep_bit_off[cur_rep_id] = (uint16_t)(boff + rep_size * rep_count);
            }
            n_usages = 0;
            has_umin = 0;
        }
    }
    if (found_x && found_y && out->XBits >= 8 && out->YBits >= 8) {
        if (!found_btn) { out->BtnBit = 0; out->BtnCnt = 3; }
        out->BootMode = 0;
        return 1;
    }
    return 0;
}

static EFI_STATUS raw_usb_mouse_cb(void *Data, UINTN DataLength, void *Context, uint32_t Status) {
    gRawUsbCbCalls++;
    const RAW_USB_MOUSE_HOOK *h = (const RAW_USB_MOUSE_HOOK *)Context;
    if (Status != 0 || !Data || DataLength < 3 || !h) return EFI_SUCCESS;

    const uint8_t *b = (const uint8_t *)Data;
    uint32_t len = (uint32_t)DataLength;

    if (!h->BootMode) {
        if (h->HasReportId) {
            if (b[0] != h->ReportId || len < 4) return EFI_SUCCESS;
            b++;
            len--;
        }
        uint8_t nb = (uint8_t)(extract_unsigned_bits(b, len, h->BtnBit, h->BtnCnt) & 0x07U);
        gRawUsbBtns = nb;
        if (h->IsAbsolute) {
            enqueue_abs_btn_state(nb);
            int32_t rx = (h->XMin < 0) ? extract_signed_bits(b, len, h->XBit, h->XBits)
                                       : (int32_t)extract_unsigned_bits(b, len, h->XBit, h->XBits);
            int32_t ry = (h->YMin < 0) ? extract_signed_bits(b, len, h->YBit, h->YBits)
                                       : (int32_t)extract_unsigned_bits(b, len, h->YBit, h->YBits);
            int32_t xspan = (h->XMax > h->XMin) ? (h->XMax - h->XMin) : 32767;
            int32_t yspan = (h->YMax > h->YMin) ? (h->YMax - h->YMin) : 32767;
            int32_t nx = (int32_t)(((int64_t)(rx - h->XMin) * 32767LL) / (int64_t)xspan);
            int32_t ny = (int32_t)(((int64_t)(ry - h->YMin) * 32767LL) / (int64_t)yspan);
            if (nx < 0) nx = 0; else if (nx > 32767) nx = 32767;
            if (ny < 0) ny = 0; else if (ny > 32767) ny = 32767;
            gRawAbsX = nx;
            gRawAbsY = ny;
            if (h->WBits > 0) gRawUsbDz += extract_signed_bits(b, len, h->WBit, h->WBits);
            gRawAbsDirty = 1;
        } else {
            gRawUsbDx += extract_signed_bits(b, len, h->XBit, h->XBits);
            gRawUsbDy += extract_signed_bits(b, len, h->YBit, h->YBits);
            if (h->WBits > 0) gRawUsbDz += extract_signed_bits(b, len, h->WBit, h->WBits);
            gRawUsbDirty = 1;
        }
    } else {
        gRawUsbBtns = b[0] & 0x07U;
        gRawUsbDx  += (int32_t)(int8_t)b[1];
        gRawUsbDy  += (int32_t)(int8_t)b[2];
        if (len >= 4) gRawUsbDz += (int32_t)(int8_t)b[3];
        gRawUsbDirty = 1;
    }
    gRawUsbPkts++;
    return EFI_SUCCESS;
}

static uint8_t ascii_to_ps2_set1(CHAR16 ch, int *need_shift, int *need_ctrl) {
    *need_shift = 0;
    *need_ctrl  = 0;
    /* Ctrl+A .. Ctrl+Z (excluding BS=0x08, TAB=0x09, LF=0x0A, CR=0x0D) */
    if (ch >= 1 && ch <= 26 && ch != 0x08 && ch != 0x09 && ch != 0x0A && ch != 0x0D) {
        *need_ctrl = 1;
        ch = (CHAR16)('A' + (ch - 1));
    } else if (ch >= 'a' && ch <= 'z') {
        ch = (CHAR16)(ch - 'a' + 'A');
    } else if (ch >= 'A' && ch <= 'Z') {
        *need_shift = 1;
    }

    switch (ch) {
        case '1': return 0x02; case '!': *need_shift=1; return 0x02;
        case '2': return 0x03; case '@': *need_shift=1; return 0x03;
        case '3': return 0x04; case '#': *need_shift=1; return 0x04;
        case '4': return 0x05; case '$': *need_shift=1; return 0x05;
        case '5': return 0x06; case '%': *need_shift=1; return 0x06;
        case '6': return 0x07; case '^': *need_shift=1; return 0x07;
        case '7': return 0x08; case '&': *need_shift=1; return 0x08;
        case '8': return 0x09; case '*': *need_shift=1; return 0x09;
        case '9': return 0x0A; case '(': *need_shift=1; return 0x0A;
        case '0': return 0x0B; case ')': *need_shift=1; return 0x0B;
        case '-': return 0x0C; case '_': *need_shift=1; return 0x0C;
        case '=': return 0x0D; case '+': *need_shift=1; return 0x0D;
        case 0x08: return 0x0E; /* Backspace */
        case 0x09: return 0x0F; /* Tab */
        case 'Q': return 0x10; case 'W': return 0x11; case 'E': return 0x12; case 'R': return 0x13;
        case 'T': return 0x14; case 'Y': return 0x15; case 'U': return 0x16; case 'I': return 0x17;
        case 'O': return 0x18; case 'P': return 0x19;
        case '[': return 0x1A; case '{': *need_shift=1; return 0x1A;
        case ']': return 0x1B; case '}': *need_shift=1; return 0x1B;
        case 0x0D: case 0x0A: return 0x1C; /* Enter */
        case 'A': return 0x1E; case 'S': return 0x1F; case 'D': return 0x20; case 'F': return 0x21;
        case 'G': return 0x22; case 'H': return 0x23; case 'J': return 0x24; case 'K': return 0x25;
        case 'L': return 0x26;
        case ';': return 0x27; case ':': *need_shift=1; return 0x27;
        case '\'': return 0x28; case '"': *need_shift=1; return 0x28;
        case '`': return 0x29; case '~': *need_shift=1; return 0x29;
        case '\\': return 0x2B; case '|': *need_shift=1; return 0x2B;
        case 'Z': return 0x2C; case 'X': return 0x2D; case 'C': return 0x2E; case 'V': return 0x2F;
        case 'B': return 0x30; case 'N': return 0x31; case 'M': return 0x32;
        case ',': return 0x33; case '<': *need_shift=1; return 0x33;
        case '.': return 0x34; case '>': *need_shift=1; return 0x34;
        case '/': return 0x35; case '?': *need_shift=1; return 0x35;
        case ' ': return 0x39;
        default: return 0;
    }
}

static void translate_pointer_delta(EFI_SIMPLE_POINTER_PROTOCOL *m, const EFI_SIMPLE_POINTER_STATE *ms,
                                    int16_t *out_dx, int16_t *out_dy, int8_t *out_dz) {
    uint64_t rx = (m && m->Mode && m->Mode->ResolutionX > 0) ? m->Mode->ResolutionX : 8ULL;
    uint64_t ry = (m && m->Mode && m->Mode->ResolutionY > 0) ? m->Mode->ResolutionY : 8ULL;
    int32_t dx = ms->RelativeMovementX;
    int32_t dy = ms->RelativeMovementY;
    /* EDK2 / AMI Aptio UsbMouseDxe uses Resolution=8 and raw HID counts; VMware/Touchpads use >=1024 */
    if (rx > 64ULL) {
        int32_t divx = (int32_t)(rx / 4ULL);
        dx = ms->RelativeMovementX / divx;
        if (dx == 0 && ms->RelativeMovementX != 0) dx = (ms->RelativeMovementX > 0) ? 1 : -1;
    }
    if (ry > 64ULL) {
        int32_t divy = (int32_t)(ry / 4ULL);
        dy = ms->RelativeMovementY / divy;
        if (dy == 0 && ms->RelativeMovementY != 0) dy = (ms->RelativeMovementY > 0) ? 1 : -1;
    }
    dy = -dy; /* PS/2 Y-axis is up-positive! */
    if (dx > 255) dx = 255; else if (dx < -255) dx = -255;
    if (dy > 255) dy = 255; else if (dy < -255) dy = -255;
    int32_t dz = 0;
    if (ms->RelativeMovementZ != 0) dz = (ms->RelativeMovementZ > 0) ? -1 : 1;
    *out_dx = (int16_t)dx;
    *out_dy = (int16_t)dy;
    *out_dz = (int8_t)dz;
}

/* Return 1 if user pressed Hypervisor Exit hotkey (F11), F12 toggles HUD, F10 flushes log */
static int poll_uefi_input(EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *con_ex) {
    for (int k = 0; k < 8; k++) {
        EFI_INPUT_KEY key = {0, 0};
        uint32_t shift_st = 0;
        if (con_ex) {
            EFI_KEY_DATA kd;
            u_memset(&kd, 0, sizeof(kd));
            if (EFI_ERROR(con_ex->ReadKeyStrokeEx(con_ex, &kd))) break;
            key = kd.Key;
            shift_st = kd.KeyState.KeyShiftState;
        } else if (gST->ConIn) {
            if (EFI_ERROR(gST->ConIn->ReadKeyStroke(gST->ConIn, &key))) break;
        } else {
            break;
        }

        if (key.ScanCode == 0x15) { /* F11 = Power off (Ctrl+F11 = return to UEFI) */
            if ((shift_st & 0x8000000CU) == 0x80000004U || (shift_st & 0x8000000CU) == 0x80000008U) {
                return 1; /* Ctrl+F11 -> return to UEFI */
            }
            return 2; /* F11 -> save log & shut down computer! */
        }
        if (key.ScanCode == 0x16) { /* F12 = Toggle HUD bar */
            gShowHud = !gShowHud;
            continue;
        }
        if (key.ScanCode == 0x14) { /* F10 = Flush boot log to USB */
            flush_boot_log_to_usb();
            continue;
        }

        uint8_t sc = 0;
        int ext = 0, shift = 0, ctrl = 0, alt = 0;
        if (shift_st & 0x80000000U) {
            if (shift_st & 0x03U) shift = 1;
            if (shift_st & 0x0CU) ctrl  = 1;
            if (shift_st & 0x30U) alt   = 1;
        }
        if (key.ScanCode != 0) {
            switch (key.ScanCode) {
                case 0x01: sc = 0x48; ext = 1; break; /* Up */
                case 0x02: sc = 0x50; ext = 1; break; /* Down */
                case 0x03: sc = 0x4D; ext = 1; break; /* Right */
                case 0x04: sc = 0x4B; ext = 1; break; /* Left */
                case 0x05: sc = 0x47; ext = 1; break; /* Home */
                case 0x06: sc = 0x4F; ext = 1; break; /* End */
                case 0x07: sc = 0x52; ext = 1; break; /* Insert */
                case 0x08: sc = 0x53; ext = 1; break; /* Delete */
                case 0x09: sc = 0x49; ext = 1; break; /* PgUp */
                case 0x0A: sc = 0x51; ext = 1; break; /* PgDn */
                case 0x0B: sc = 0x3B; break;          /* F1 */
                case 0x0C: sc = 0x3C; break;          /* F2 */
                case 0x0D: sc = 0x3D; break;          /* F3 */
                case 0x0E: sc = 0x3E; break;          /* F4 */
                case 0x0F: sc = 0x3F; break;          /* F5 (XP HAL menu!) */
                case 0x10: sc = 0x40; break;          /* F6 */
                case 0x11: sc = 0x41; break;          /* F7 */
                case 0x12: sc = 0x42; break;          /* F8 (XP Safe Mode / EULA!) */
                case 0x13: sc = 0x43; break;          /* F9 */
                case 0x17: sc = 0x01; break;          /* ESC */
                default: break;
            }
        } else if (key.UnicodeChar != 0) {
            int s2 = 0, c2 = 0;
            sc = ascii_to_ps2_set1(key.UnicodeChar, &s2, &c2);
            if (s2) shift = 1;
            if (c2) ctrl  = 1;
        } else if ((shift_st & 0x800000C0U) == 0x80000080U || (shift_st & 0x800000C0U) == 0x80000040U) {
            /* Standalone Windows Logo key tap -> opens XP Start Menu */
            sc = 0x5B; ext = 1;
        }

        if (sc != 0) {
            if (ctrl)  pc_ps2_push_key(&gPc, 0x1DU, 0); /* LCtrl Make */
            if (alt)   pc_ps2_push_key(&gPc, 0x38U, 0); /* LAlt Make */
            if (shift) pc_ps2_push_key(&gPc, 0x2AU, 0); /* LShift Make */
            pc_ps2_push_key(&gPc, sc, ext);
            pc_ps2_push_key(&gPc, (uint8_t)(sc | 0x80U), ext); /* Break */
            if (shift) pc_ps2_push_key(&gPc, 0xAAU, 0); /* LShift Break */
            if (alt)   pc_ps2_push_key(&gPc, 0xB8U, 0); /* LAlt Break */
            if (ctrl)  pc_ps2_push_key(&gPc, 0x9DU, 0); /* LCtrl Break */
        }
    }

    gInputPolls++;

    /* 1a. Drain ALL queued UEFI AbsolutePointer states:
     *     CRITICAL AMI Aptio AmiUsb detail: EfiUsbPoint keeps a 1-packet DXE latch fed from an SMM
     *     ring buffer ONLY when CheckEvent(WaitForInput) is called! Calling CheckEvent INSIDE the
     *     drain loop empties the entire 250 Hz SMM ring buffer every 8 ms so clicks & stops have 0 lag! */
    for (uint32_t i = 0; i < gAbsMouseCount; i++) {
        uint64_t minx = 0, maxx = 32767ULL, miny = 0, maxy = 32767ULL;
        if (gAbsMice[i]->Mode) {
            minx = gAbsMice[i]->Mode->AbsoluteMinX;
            maxx = gAbsMice[i]->Mode->AbsoluteMaxX;
            miny = gAbsMice[i]->Mode->AbsoluteMinY;
            maxy = gAbsMice[i]->Mode->AbsoluteMaxY;
        }
        if (maxx <= minx) maxx = minx + 32767ULL;
        if (maxy <= miny) maxy = miny + 32767ULL;

        uint32_t batch = 0;
        for (int drain = 0; drain < 256; drain++) {
            if (gBS->CheckEvent && gAbsMice[i]->WaitForInput) {
                (void)gBS->CheckEvent(gAbsMice[i]->WaitForInput);
            }
            EFI_ABSOLUTE_POINTER_STATE as;
            u_memset(&as, 0, sizeof(as));
            if (EFI_ERROR(gAbsMice[i]->GetState(gAbsMice[i], &as))) break;
            if (as.CurrentX > maxx) maxx = as.CurrentX;
            if (as.CurrentY > maxy) maxy = as.CurrentY;
            uint64_t cx = (as.CurrentX > minx) ? (as.CurrentX - minx) : 0ULL;
            uint64_t cy = (as.CurrentY > miny) ? (as.CurrentY - miny) : 0ULL;
            int32_t nx = (int32_t)((cx * 32767ULL) / (maxx - minx));
            int32_t ny = (int32_t)((cy * 32767ULL) / (maxy - miny));
            if (nx < 0) nx = 0; else if (nx > 32767) nx = 32767;
            if (ny < 0) ny = 0; else if (ny > 32767) ny = 32767;
            gRawAbsX = nx;
            gRawAbsY = ny;
            uint8_t b = (uint8_t)(as.ActiveButtons & 0x03U);
            gRawUsbBtns  = b;
            enqueue_abs_btn_state(b);
            gRawAbsDirty = 1;
            gAbsPtrEvts++;
            batch++;
        }
        if (batch > gMaxAbsBatch) gMaxAbsBatch = batch;
    }

    /* 1b. Drain ALL queued UEFI SimplePointer states (CheckEvent inside loop for AMI EfiUsbMs too!) */
    for (uint32_t i = 0; i < gMouseCount; i++) {
        int32_t sum_dx = 0, sum_dy = 0, sum_dz = 0;
        uint8_t cur_b = gMousePrevBtns[i];
        uint8_t saw_b = 0;
        int got_rel = 0;
        for (int drain = 0; drain < 256; drain++) {
            if (gBS->CheckEvent && gMice[i]->WaitForInput) {
                (void)gBS->CheckEvent(gMice[i]->WaitForInput);
            }
            EFI_SIMPLE_POINTER_STATE ms;
            u_memset(&ms, 0, sizeof(ms));
            if (EFI_ERROR(gMice[i]->GetState(gMice[i], &ms))) break;
            int16_t dx = 0, dy = 0;
            int8_t  dz = 0;
            translate_pointer_delta(gMice[i], &ms, &dx, &dy, &dz);
            cur_b = (ms.LeftButton ? 1U : 0U) | (ms.RightButton ? 2U : 0U);
            saw_b |= cur_b;
            sum_dx += dx;
            sum_dy += dy;
            sum_dz += dz;
            got_rel = 1;
            gSimpPtrEvts++;
        }
        if (got_rel && (sum_dx != 0 || sum_dy != 0 || sum_dz != 0 || cur_b != gMousePrevBtns[i] || saw_b != cur_b)) {
            if (sum_dx > 255) sum_dx = 255; else if (sum_dx < -255) sum_dx = -255;
            if (sum_dy > 255) sum_dy = 255; else if (sum_dy < -255) sum_dy = -255;
            if (sum_dz > 127) sum_dz = 127; else if (sum_dz < -127) sum_dz = -127;
            if (saw_b != cur_b && saw_b != gMousePrevBtns[i]) {
                pc_ps2_push_mouse_ex(&gPc, (int16_t)sum_dx, (int16_t)sum_dy, (int8_t)sum_dz, saw_b);
                pc_ps2_push_mouse_ex(&gPc, 0, 0, 0, cur_b);
            } else {
                pc_ps2_push_mouse_ex(&gPc, (int16_t)sum_dx, (int16_t)sum_dy, (int8_t)sum_dz, cur_b);
            }
            gMousePrevBtns[i] = cur_b;
        }
    }

    /* 2. Drain direct USB HID Relative Mouse packets */
    if (gRawUsbDirty) {
        int32_t dx = gRawUsbDx;
        int32_t dy = -gRawUsbDy; /* USB HID Y is down-positive; PS/2 Y is up-positive! */
        int32_t dz = -gRawUsbDz;
        uint8_t btns = gRawUsbBtns;
        gRawUsbDx = 0; gRawUsbDy = 0; gRawUsbDz = 0;
        gRawUsbDirty = 0;
        gLastPushedBtns = btns;
        if (dx > 255) dx = 255; else if (dx < -255) dx = -255;
        if (dy > 255) dy = 255; else if (dy < -255) dy = -255;
        if (dz > 127) dz = 127; else if (dz < -127) dz = -127;
        pc_ps2_push_mouse_ex(&gPc, (int16_t)dx, (int16_t)dy, (int8_t)dz, btns);
    }

    /* 3. Kick off first PS/2 cursor/click step immediately (subsequent steps pump at >1 kHz on HLT/timer!) */
    pump_abs_mouse_fast();
    return 0;
}

/* =========================================================================
 * HUD Formatter & VMCS Setup Helpers
 * ========================================================================= */
static void fmt_hud_line(char *out, uint64_t exits) {
    const char *hx = "0123456789ABCDEF";
    char *p = out;
    const char *pre = "XpVtx VT-x+EPT | ";
    while (*pre) *p++ = *pre++;

    uint64_t cr0 = vmx_read(VMCS_GUEST_CR0);
    const char *mode = (cr0 & 0x80000000ULL) ? "PM32+PG " : ((cr0 & 1ULL) ? "PM32 " : "REAL16 ");
    while (*mode) *p++ = *mode++;

    *p++ = 'C'; *p++ = 'S'; *p++ = ':';
    uint16_t cs = (uint16_t)vmx_read(VMCS_GUEST_CS_SEL);
    for (int i = 12; i >= 0; i -= 4) *p++ = hx[(cs >> i) & 0xF];
    *p++ = ':';
    uint32_t eip = (uint32_t)vmx_read(VMCS_GUEST_RIP);
    for (int i = 28; i >= 0; i -= 4) *p++ = hx[(eip >> i) & 0xF];

    const char *s1 = " Exits:";
    while (*s1) *p++ = *s1++;
    for (int i = 28; i >= 0; i -= 4) *p++ = hx[(exits >> i) & 0xF];

    const char *s2 = " DiskR:";
    while (*s2) *p++ = *s2++;
    uint32_t dr = (uint32_t)gPc.IdeReadSectors;
    for (int i = 20; i >= 0; i -= 4) *p++ = hx[(dr >> i) & 0xF];

    const char *s3 = " [F12:HUD F10:Log F11:Off] ";
    while (*s3) *p++ = *s3++;

    for (uint32_t i = 0; gPc.LastBiosLine[i] && (p - out) < 155; i++) {
        *p++ = gPc.LastBiosLine[i];
    }
    *p = '\0';
}

static uint32_t adjust_vmx_ctl(uint32_t desired, uint64_t cap_msr) {
    desired |= (uint32_t)(cap_msr & 0xFFFFFFFFULL);
    desired &= (uint32_t)(cap_msr >> 32);
    return desired;
}

static uint64_t read_host_seg_base(const uint8_t *gdt, uint16_t sel) {
    uint16_t idx = sel & ~7U;
    if (idx == 0) return 0;
    const uint8_t *d = gdt + idx;
    uint64_t base = (uint64_t)d[2] | ((uint64_t)d[3] << 8) | ((uint64_t)d[4] << 16) | ((uint64_t)d[7] << 24);
    /* System descriptor (S == 0, e.g. 64-bit TSS) has 64-bit base across 16 bytes */
    if (!(d[5] & 0x10U)) {
        base |= ((uint64_t)(*(const uint32_t *)(d + 8)) << 32);
    }
    return base;
}

static void reset_guest_vcpu_state(GUEST_GPRS *gprs) {
    u_memset(gprs, 0, sizeof(*gprs));
    u_memset(gGuestFxBuf, 0, sizeof(gGuestFxBuf));
    *(uint16_t *)(gGuestFxBuf + 0)  = 0x037FU; /* FCW */
    *(uint32_t *)(gGuestFxBuf + 24) = 0x1F80U; /* MXCSR */

    /* Unrestricted Guest relaxes PE(0) and PG(31) in CR0_FIXED0! */
    uint64_t cr0_f0 = rdmsr64(0x486) & ~0x80000001ULL;
    uint64_t cr0_f1 = rdmsr64(0x487);
    uint64_t cr4_f0 = rdmsr64(0x488);
    uint64_t cr4_f1 = rdmsr64(0x489);

    vmx_write(VMCS_GUEST_CR0, (0x00000030ULL | cr0_f0) & cr0_f1 & ~0x60000000ULL);
    vmx_write(VMCS_GUEST_CR3, 0);
    vmx_write(VMCS_GUEST_CR4, cr4_f0 & cr4_f1);
    /* Trap CD(30), NW(29), NE(5) so Guest RAM always runs at full Write-Back cache speed */
    vmx_write(VMCS_CR0_GH_MASK, 0x60000020ULL);
    vmx_write(VMCS_CR0_READ_SHADOW, 0x00000010ULL);
    vmx_write(VMCS_CR4_GH_MASK, (1ULL << 13));  /* Hide forced VMXE bit */
    vmx_write(VMCS_CR4_READ_SHADOW, 0);

    /* x86 Power-On Reset Vector: CS = F000, CS.Base = 0xFFFF0000, RIP = 0xFFF0 */
    vmx_write(VMCS_GUEST_CS_SEL,   0xF000);
    vmx_write(VMCS_GUEST_CS_BASE,  0xFFFF0000ULL);
    vmx_write(VMCS_GUEST_CS_LIMIT, 0xFFFF);
    vmx_write(VMCS_GUEST_CS_AR,    0x009B);

    const uint16_t d_sels[5]  = { VMCS_GUEST_ES_SEL, VMCS_GUEST_SS_SEL, VMCS_GUEST_DS_SEL, VMCS_GUEST_FS_SEL, VMCS_GUEST_GS_SEL };
    const uint16_t d_bases[5] = { VMCS_GUEST_ES_BASE, VMCS_GUEST_SS_BASE, VMCS_GUEST_DS_BASE, VMCS_GUEST_FS_BASE, VMCS_GUEST_GS_BASE };
    const uint16_t d_lims[5]  = { VMCS_GUEST_ES_LIMIT, VMCS_GUEST_SS_LIMIT, VMCS_GUEST_DS_LIMIT, VMCS_GUEST_FS_LIMIT, VMCS_GUEST_GS_LIMIT };
    const uint16_t d_ars[5]   = { VMCS_GUEST_ES_AR, VMCS_GUEST_SS_AR, VMCS_GUEST_DS_AR, VMCS_GUEST_FS_AR, VMCS_GUEST_GS_AR };
    for (int i = 0; i < 5; i++) {
        vmx_write(d_sels[i],  0x0000);
        vmx_write(d_bases[i], 0x00000000ULL);
        vmx_write(d_lims[i],  0xFFFF);
        vmx_write(d_ars[i],   0x0093);
    }

    vmx_write(VMCS_GUEST_LDTR_SEL,   0);
    vmx_write(VMCS_GUEST_LDTR_BASE,  0);
    vmx_write(VMCS_GUEST_LDTR_LIMIT, 0xFFFF);
    vmx_write(VMCS_GUEST_LDTR_AR,    0x0082);

    vmx_write(VMCS_GUEST_TR_SEL,     0);
    vmx_write(VMCS_GUEST_TR_BASE,    0);
    vmx_write(VMCS_GUEST_TR_LIMIT,   0xFFFF);
    vmx_write(VMCS_GUEST_TR_AR,      0x008B); /* 32-bit Busy TSS required by VT-x! */

    vmx_write(VMCS_GUEST_GDTR_BASE,  0);
    vmx_write(VMCS_GUEST_GDTR_LIMIT, 0xFFFF);
    vmx_write(VMCS_GUEST_IDTR_BASE,  0);
    vmx_write(VMCS_GUEST_IDTR_LIMIT, 0xFFFF);

    vmx_write(VMCS_GUEST_DR7,    0x00000400ULL);
    vmx_write(VMCS_GUEST_RSP,    0x00000000ULL);
    vmx_write(VMCS_GUEST_RIP,    0x0000FFF0ULL);
    vmx_write(VMCS_GUEST_RFLAGS, 0x00000002ULL);

    vmx_write(VMCS_GUEST_IA32_PAT,     0x0007040600070406ULL);
    vmx_write(VMCS_GUEST_IA32_EFER,    0ULL);
    vmx_write(VMCS_GUEST_SYSENTER_CS,  0);
    vmx_write(VMCS_GUEST_SYSENTER_ESP, 0);
    vmx_write(VMCS_GUEST_SYSENTER_EIP, 0);
    vmx_write(VMCS_GUEST_INTR_STATE,   0);
    vmx_write(VMCS_GUEST_ACTIVITY_STATE, 0);
    vmx_write(VMCS_VM_ENTRY_INTR_INFO, 0);
    vmx_write(VMCS_LINK_POINTER,       0xFFFFFFFFFFFFFFFFULL);
    if (gHasPreemptTimer) vmx_write(VMCS_PREEMPT_TIMER_VAL, gPreemptReload);

    gprs->rdx = 0x00000630ULL; /* Standard Pentium/P6 reset signature in EDX */
}

/* =========================================================================
 * Main UEFI Entry Point
 * ========================================================================= */
EFI_STATUS efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
    gST = SystemTable;
    gBS = SystemTable->BootServices;

    if (gST->ConOut) gST->ConOut->ClearScreen(gST->ConOut);
    con_print(L"=== XpVtx v1.0: Bare-Metal UEFI Intel VT-x + EPT Legacy PC Micro-Hypervisor ===\r\n");
    log_str("=== XpVtx v1.0 Boot Log ===\r\n");

    if (gBS->SetWatchdogTimer) gBS->SetWatchdogTimer(0, 0, 0, NULL);

    /* 1. Locate our boot filesystem root so we can write \vtx_boot.log and open disk images */
    static const EFI_GUID guid_li    = { 0x5b1b31a1, 0x9562, 0x11d2, { 0x8e,0x3f,0x00,0xa0,0xc9,0x69,0x72,0x3b } };
    static const EFI_GUID guid_sfs   = { 0x964e5b22, 0x6459, 0x11d2, { 0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b } };
    static const EFI_GUID guid_gop   = { 0x9042a9de, 0x23dc, 0x4a38, { 0x96,0xfb,0x7a,0xde,0xd0,0x80,0x51,0x6a } };
    static const EFI_GUID guid_tex   = { 0xdd9e7534, 0x7762, 0x4698, { 0x8c,0x14,0xf5,0x85,0x17,0xa6,0x25,0xaa } };
    static const EFI_GUID guid_ptr   = { 0x31878c87, 0x0b75, 0x11d5, { 0x9a,0x4f,0x00,0x90,0x27,0x3f,0xc1,0x4d } };
    static const EFI_GUID guid_abs   = { 0x8d59d32b, 0xc655, 0x4ae9, { 0x9b,0x15,0xf2,0x59,0x04,0x99,0x2a,0x43 } };
    static const EFI_GUID guid_usbio = { 0x2b2f68d6, 0x0cd2, 0x44cf, { 0x8e,0x8b,0xbb,0xa2,0x0b,0x1b,0x5b,0x75 } };

    EFI_LOADED_IMAGE *li = NULL;
    if (!EFI_ERROR(gBS->HandleProtocol(ImageHandle, &guid_li, (void **)&li)) && li && li->DeviceHandle) {
        EFI_SFS *sfs = NULL;
        if (!EFI_ERROR(gBS->HandleProtocol(li->DeviceHandle, &guid_sfs, (void **)&sfs)) && sfs) {
            (void)sfs->OpenVolume(sfs, &gBootRoot);
        }
    }

    /* 2. Check Intel VT-x (CPUID.1:ECX.VMX + IA32_FEATURE_CONTROL + EPT + Unrestricted Guest) */
    uint32_t eax, ebx, ecx, edx;
    __asm__ volatile ("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1U));
    log_str("CPUID(1): EAX="); log_hex(eax); log_str(" ECX="); log_hex(ecx); log_str(" EDX="); log_hex(edx); log_str("\r\n");

    if (!(ecx & (1U << 5))) {
        con_print(L"[!] FATAL: CPU does not support Intel VT-x (CPUID.1:ECX.VMX=0)!\r\n");
        log_str("FATAL: No CPUID.VMX\r\n");
        flush_boot_log_to_usb();
        for (;;) gBS->Stall(1000000);
    }

    uint64_t feat = rdmsr64(0x3A);
    log_str("IA32_FEATURE_CONTROL (0x3A) = "); log_hex(feat); log_str("\r\n");
    if (!(feat & 1ULL)) {
        wrmsr64(0x3A, feat | 0x5ULL); /* Enable VMX outside SMX + Lock */
        feat = rdmsr64(0x3A);
    }
    if (!(feat & 4ULL)) {
        con_print(L"[!] FATAL: Intel VT-x is disabled in BIOS Setup! Enable Intel Virtualization Technology.\r\n");
        log_str("FATAL: MSR 0x3A locked without bit 2\r\n");
        flush_boot_log_to_usb();
        for (;;) gBS->Stall(1000000);
    }

    uint64_t vmx_basic = rdmsr64(0x480);
    uint64_t sec_cap   = rdmsr64(0x48B);
    log_str("VMX_BASIC="); log_hex(vmx_basic); log_str(" SEC_CAP="); log_hex(sec_cap); log_str("\r\n");
    if (!((sec_cap >> 32) & ((1ULL << 1) | (1ULL << 7)))) {
        con_print(L"[!] FATAL: CPU lacks EPT or Unrestricted Guest support!\r\n");
        flush_boot_log_to_usb();
        for (;;) gBS->Stall(1000000);
    }

    /* 3. Calibrate TSC frequency over 20 ms via UEFI Stall */
    uint64_t t0 = rdtsc64();
    gBS->Stall(20000);
    uint64_t t1 = rdtsc64();
    gTscPerUs = (t1 > t0 + 20000ULL) ? ((t1 - t0) / 20000ULL) : 1333ULL;
    gBootTsc  = rdtsc64();
    log_str("Calibrated TSC ticks/us = "); log_hex(gTscPerUs); log_str("\r\n");

    /* 4. Locate GraphicsOutput (GOP) and switch to native 1920x1080 (or best 16:9 mode) so 4:3 XP is pillarboxed cleanly */
    EFI_GOP *gop = NULL;
    if (EFI_ERROR(gBS->LocateProtocol(&guid_gop, NULL, (void **)&gop)) || !gop || !gop->Mode) {
        con_print(L"[!] FATAL: No UEFI GraphicsOutput (GOP) framebuffer!\r\n");
        flush_boot_log_to_usb();
        for (;;) gBS->Stall(1000000);
    }
    if (gop->QueryMode && gop->SetMode && gop->Mode->MaxMode > 1) {
        uint32_t best_mode  = gop->Mode->Mode;
        uint64_t best_score = 0;
        for (uint32_t m = 0; m < gop->Mode->MaxMode; m++) {
            UINTN isz = 0;
            EFI_GOP_MODE_INFO *inf = NULL;
            if (EFI_ERROR(gop->QueryMode(gop, m, &isz, &inf)) || !inf) continue;
            uint32_t mw = inf->HorizontalResolution;
            uint32_t mh = inf->VerticalResolution;
            uint32_t pf = inf->PixelFormat;
            int ok_fmt = (pf == 0 || pf == 1 || (pf == 2 && (inf->RedMask == 0xFF0000U || inf->RedMask == 0xFFU)));
            if (ok_fmt && mw >= 800 && mh >= 600 && mw <= 1920 && mh <= 1200) {
                uint64_t score = (uint64_t)mw * (uint64_t)mh;
                if (mw == 1920 && mh == 1080) score += 100000000ULL;
                else if (mw * 9U == mh * 16U || mw * 10U == mh * 16U) score += 50000000ULL;
                if (score > best_score) {
                    best_score = score;
                    best_mode  = m;
                }
            }
            if (gBS->FreePool) gBS->FreePool(inf);
        }
        if (best_mode != gop->Mode->Mode) {
            (void)gop->SetMode(gop, best_mode);
        }
    }
    uint32_t fb_w = gop->Mode->Info->HorizontalResolution;
    uint32_t fb_h = gop->Mode->Info->VerticalResolution;
    uint32_t fb_pitch = gop->Mode->Info->PixelsPerScanLine;
    int is_rgbx = (gop->Mode->Info->PixelFormat == 0 ||
                   (gop->Mode->Info->PixelFormat == 2 && gop->Mode->Info->RedMask == 0xFFU));
    uint32_t *gop_fb = (uint32_t *)(uintptr_t)gop->Mode->FrameBufferBase;
    UINTN fb_pages = ((UINTN)fb_pitch * fb_h * 4ULL + 4095ULL) / 4096ULL;
    /* Double-buffer + delta shadow buffer in cached RAM so we only write changed
     * 64-bit pixels to uncached GOP MMIO (0x40000000), cutting 24 ms blits to <0.1 ms! */
    uint32_t *back_fb = (uint32_t *)alloc_aligned_pages(fb_pages, NULL);
    uint32_t *prev_fb = back_fb ? (uint32_t *)alloc_aligned_pages(fb_pages, NULL) : NULL;
    if (prev_fb) u_memset(prev_fb, 0xFFU, (size_t)fb_pitch * fb_h * 4ULL);
    log_str("GOP: W="); log_hex(fb_w); log_str(" H="); log_hex(fb_h);
    log_str(" Pitch="); log_hex(fb_pitch);
    log_str(" FB="); log_hex(gop->Mode->FrameBufferBase); log_str("\r\n");

    /* Connect all USB interfaces first so keyboards bind to ConIn */
    UINTN usb_cnt = 0;
    EFI_HANDLE *usb_handles = NULL;
    if (gBS->ConnectController && !EFI_ERROR(gBS->LocateHandleBuffer(2 /*ByProtocol*/, &guid_usbio, NULL, &usb_cnt, &usb_handles))) {
        for (UINTN u = 0; u < usb_cnt; u++) {
            (void)gBS->ConnectController(usb_handles[u], NULL, NULL, 1);
        }
    }

    /* Take direct USB HID ownership of every USB Mouse interface (detaching 2015 AMI Aptio's
     * UsbMouseDxe, which fails on 12-bit + Report-ID Logitech wireless receivers like 046d:c526!)
     * while leaving Keyboard interfaces (InterfaceProtocol == 1) untouched on ConIn! */
    gRawUsbHookCount = 0;
    if (usb_handles) {
        static uint8_t rdesc_buf[512];
        for (UINTN u = 0; u < usb_cnt && gRawUsbHookCount < 6; u++) {
            EFI_USB_IO_PROTOCOL *uio = NULL;
            if (EFI_ERROR(gBS->HandleProtocol(usb_handles[u], &guid_usbio, (void **)&uio)) || !uio) continue;
            EFI_USB_INTERFACE_DESCRIPTOR idesc;
            u_memset(&idesc, 0, sizeof(idesc));
            if (EFI_ERROR(uio->UsbGetInterfaceDescriptor(uio, &idesc))) continue;
            if (idesc.InterfaceClass != 3U || idesc.InterfaceProtocol == 1U) continue; /* Skip non-HID & Keyboards! */

            RAW_USB_MOUSE_HOOK cand;
            u_memset(&cand, 0, sizeof(cand));
            int is_mouse = 0;

            /* Discover exact HID Report Descriptor length from Configuration Descriptor (type 0x21)
             * so EDK2 UsbControlTransfer never fails on short-packet length mismatch! */
            uint16_t rdesc_len = 0;
            static uint8_t cfg_buf[1024];
            u_memset(cfg_buf, 0, 9);
            EFI_USB_DEVICE_REQUEST creq0 = { 0x80U, 0x06U, 0x0200U, 0, 9 };
            uint32_t cst = 0;
            if (!EFI_ERROR(uio->UsbControlTransfer(uio, &creq0, 0, 100, cfg_buf, 9, &cst))) {
                uint16_t tot = (uint16_t)cfg_buf[2] | ((uint16_t)cfg_buf[3] << 8);
                if (tot > 9 && tot <= sizeof(cfg_buf)) {
                    EFI_USB_DEVICE_REQUEST creq1 = { 0x80U, 0x06U, 0x0200U, 0, tot };
                    if (!EFI_ERROR(uio->UsbControlTransfer(uio, &creq1, 0, 100, cfg_buf, tot, &cst))) {
                        int cur_if = -1;
                        uint16_t p = 0;
                        while (p + 2 <= tot && cfg_buf[p] >= 2 && p + cfg_buf[p] <= tot) {
                            uint8_t dlen  = cfg_buf[p];
                            uint8_t dtype = cfg_buf[p + 1];
                            if (dtype == 0x04U && dlen >= 9) {
                                cur_if = cfg_buf[p + 2];
                            } else if (dtype == 0x21U && dlen >= 9 && cur_if == (int)idesc.InterfaceNumber && cfg_buf[p + 6] == 0x22U) {
                                rdesc_len = (uint16_t)cfg_buf[p + 7] | ((uint16_t)cfg_buf[p + 8] << 8);
                                break;
                            }
                            p = (uint16_t)(p + dlen);
                        }
                    }
                }
            }
            if (rdesc_len >= 16 && rdesc_len <= sizeof(rdesc_buf)) {
                u_memset(rdesc_buf, 0, sizeof(rdesc_buf));
                EFI_USB_DEVICE_REQUEST rreq = { 0x81U, 0x06U, 0x2200U, idesc.InterfaceNumber, rdesc_len };
                uint32_t ust = 0;
                if (!EFI_ERROR(uio->UsbControlTransfer(uio, &rreq, 0 /*EfiUsbDataIn*/, 100, rdesc_buf, rdesc_len, &ust))) {
                    if (parse_hid_mouse_report_desc(rdesc_buf, rdesc_len, &cand)) {
                        is_mouse = 1;
                    }
                }
            }
            if (!is_mouse && idesc.InterfaceProtocol == 2U) {
                cand.BootMode = 1;
                is_mouse = 1;
            }
            if (!is_mouse) continue;

            /* Keep AMI Aptio's SMM SimplePointer / AbsolutePointer intact if already bound to this handle!
             * Calling DisconnectController on AMI Aptio AmiUsb unlinks the DXE protocol while SMM keeps eating packets! */
            void *has_sp = NULL, *has_ap = NULL;
            (void)gBS->HandleProtocol(usb_handles[u], &guid_ptr, &has_sp);
            (void)gBS->HandleProtocol(usb_handles[u], &guid_abs, &has_ap);
            if (has_sp || has_ap) {
                log_str("USB Mouse If="); log_hex(idesc.InterfaceNumber);
                log_str(" Abs="); log_hex(cand.IsAbsolute);
                log_str(" BoundByFirmware SP="); log_hex(has_sp ? 1 : 0);
                log_str(" AP="); log_hex(has_ap ? 1 : 0); log_str("\r\n");
                continue;
            }

            for (uint8_t ep_i = 0; ep_i < idesc.NumEndpoints; ep_i++) {
                EFI_USB_ENDPOINT_DESCRIPTOR edesc;
                u_memset(&edesc, 0, sizeof(edesc));
                if (EFI_ERROR(uio->UsbGetEndpointDescriptor(uio, ep_i, &edesc))) continue;
                if ((edesc.EndpointAddress & 0x80U) && (edesc.Attributes & 0x03U) == 0x03U) {
                    /* Set Report Protocol (1) if we parsed the Report Descriptor, else Boot Protocol (0) */
                    EFI_USB_DEVICE_REQUEST preq = { 0x21U, 0x0BU, cand.BootMode ? 0x0000U : 0x0001U, idesc.InterfaceNumber, 0x0000U };
                    uint32_t usb_st = 0;
                    (void)uio->UsbControlTransfer(uio, &preq, 2 /*EfiUsbNoData*/, 50, NULL, 0, &usb_st);

                    UINTN pkt_len = (edesc.MaxPacketSize >= 3 && edesc.MaxPacketSize <= 32) ? edesc.MaxPacketSize : 8;
                    UINTN poll_ms = (edesc.Interval >= 2 && edesc.Interval <= 16) ? edesc.Interval : 8;
                    uint32_t idx  = gRawUsbHookCount;
                    gRawUsbHooks[idx]          = cand;
                    gRawUsbHooks[idx].UsbIo    = uio;
                    gRawUsbHooks[idx].Endpoint = edesc.EndpointAddress;
                    gRawUsbHooks[idx].PktLen   = (uint8_t)pkt_len;
                    EFI_STATUS arc = uio->UsbAsyncInterruptTransfer(
                        uio, edesc.EndpointAddress, 1, poll_ms, pkt_len, raw_usb_mouse_cb, &gRawUsbHooks[idx]);
                    log_str("USB Mouse If="); log_hex(idesc.InterfaceNumber);
                    log_str(" Abs="); log_hex(cand.IsAbsolute);
                    log_str(" Boot="); log_hex(cand.BootMode);
                    log_str(" RepId="); log_hex(cand.ReportId);
                    log_str(" XBits="); log_hex(cand.XBits);
                    log_str(" YBits="); log_hex(cand.YBits);
                    log_str(" HookRc="); log_hex(arc); log_str("\r\n");
                    if (!EFI_ERROR(arc)) {
                        gRawUsbHookCount++;
                    }
                    break;
                }
            }
        }
        if (gBS->FreePool) gBS->FreePool(usb_handles);
    }

    EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *con_ex = NULL;
    (void)gBS->HandleProtocol(gST->ConsoleInHandle, &guid_tex, (void **)&con_ex);
    if (!con_ex) (void)gBS->LocateProtocol(&guid_tex, NULL, (void **)&con_ex);

    /* Collect ALL SimplePointer handles (e.g. AMI EfiUsbMs on GL.iNet If=2 / physical USB mice) */
    gMouseCount = 0;
    UINTN ptr_cnt = 0;
    EFI_HANDLE *ptr_handles = NULL;
    if (!EFI_ERROR(gBS->LocateHandleBuffer(2 /*ByProtocol*/, &guid_ptr, NULL, &ptr_cnt, &ptr_handles))) {
        for (UINTN i = 0; i < ptr_cnt && gMouseCount < MAX_UEFI_MICE; i++) {
            EFI_SIMPLE_POINTER_PROTOCOL *mp = NULL;
            if (!EFI_ERROR(gBS->HandleProtocol(ptr_handles[i], &guid_ptr, (void **)&mp)) && mp) {
                int dup = 0;
                for (uint32_t j = 0; j < gMouseCount; j++) if (gMice[j] == mp) dup = 1;
                if (!dup) gMice[gMouseCount++] = mp;
            }
        }
        if (gBS->FreePool) gBS->FreePool(ptr_handles);
    }
    for (uint32_t i = 0; i < gMouseCount; i++) {
        (void)gMice[i]->Reset(gMice[i], 0);
    }

    /* Collect ALL AbsolutePointer handles (e.g. AMI EfiUsbPoint on GL.iNet If=1 Absolute Mouse!) */
    gAbsMouseCount = 0;
    UINTN aptr_cnt = 0;
    EFI_HANDLE *aptr_handles = NULL;
    if (!EFI_ERROR(gBS->LocateHandleBuffer(2 /*ByProtocol*/, &guid_abs, NULL, &aptr_cnt, &aptr_handles))) {
        for (UINTN i = 0; i < aptr_cnt && gAbsMouseCount < MAX_UEFI_MICE; i++) {
            EFI_ABSOLUTE_POINTER_PROTOCOL *ap = NULL;
            if (!EFI_ERROR(gBS->HandleProtocol(aptr_handles[i], &guid_abs, (void **)&ap)) && ap) {
                int dup = 0;
                for (uint32_t j = 0; j < gAbsMouseCount; j++) if (gAbsMice[j] == ap) dup = 1;
                if (!dup) gAbsMice[gAbsMouseCount++] = ap;
            }
        }
        if (gBS->FreePool) gBS->FreePool(aptr_handles);
    }
    for (uint32_t i = 0; i < gAbsMouseCount; i++) {
        (void)gAbsMice[i]->Reset(gAbsMice[i], 0);
    }

    log_str("Input: SimplePointer="); log_hex(gMouseCount);
    log_str(" AbsolutePointer="); log_hex(gAbsMouseCount);
    log_str(" RawUsbMouseHooks="); log_hex(gRawUsbHookCount); log_str("\r\n");

    /* 5. Allocate Guest RAM (try 384 MB -> 256 MB -> 192 MB -> 128 MB so 1 GB stick fits comfortably!) */
    static const uint32_t try_mb[4] = { 320, 256, 192, 128 };
    uint8_t *guest_ram = NULL;
    uint32_t guest_ram_bytes = 0;
    for (int i = 0; i < 4; i++) {
        UINTN pgs = ((UINTN)try_mb[i] * 1024ULL * 1024ULL) / 4096ULL;
        guest_ram = (uint8_t *)alloc_aligned_pages(pgs, &gRamHpa);
        if (guest_ram) { guest_ram_bytes = try_mb[i] * 1024U * 1024U; break; }
    }
    uint8_t *bios_rom    = (uint8_t *)alloc_aligned_pages(BIOS_ROM_SIZE / 4096U, &gBiosRomHpa);
    uint8_t *vgabios_rom = (uint8_t *)alloc_aligned_pages(VGABIOS_ROM_SIZE / 4096U, &gVgaRomHpa);
    uint8_t *vga_planes  = (uint8_t *)alloc_aligned_pages((4U * VGA_PLANE_SIZE) / 4096U, NULL);
    uint8_t *vbe_lfb     = (uint8_t *)alloc_aligned_pages(VBE_VRAM_SIZE / 4096U, &gVbeLfbHpa);
    gLapicPage           = (uint32_t *)alloc_aligned_pages(1, &gLapicHpa);
    gApicAccessPage      = (uint8_t *)alloc_aligned_pages(1, &gApicAccessHpa);

    if (!guest_ram || !bios_rom || !vgabios_rom || !vga_planes || !vbe_lfb || !gLapicPage) {
        con_print(L"[!] FATAL: Out of memory allocating Guest RAM / VRAM!\r\n");
        flush_boot_log_to_usb();
        for (;;) gBS->Stall(1000000);
    }
    log_str("Allocated Guest RAM bytes = "); log_hex(guest_ram_bytes); log_str(" at HPA "); log_hex(gRamHpa); log_str("\r\n");

    u_memcpy(bios_rom, gSeaBiosBlob, BIOS_ROM_SIZE);
    u_memcpy(vgabios_rom, gVgaBiosBlob, VGABIOS_ROM_SIZE);

    /* 6. Initialize Virtual PC Chipset & Discover Disk Images Across All Mounted Volumes */
    pc_machine_init(&gPc, guest_ram, guest_ram_bytes, bios_rom, vgabios_rom, vga_planes, vbe_lfb);
    u_memcpy(gLapicPage, gPc.LapicRegsStorage, sizeof(gPc.LapicRegsStorage));
    gPc.LapicRegs = gLapicPage;
    if (gST->RuntimeServices && gST->RuntimeServices->GetTime) {
        EFI_TIME tm;
        if (!EFI_ERROR(gST->RuntimeServices->GetTime(&tm, NULL)) && tm.Year >= 2020) {
            gPc.HostYear = tm.Year; gPc.HostMonth = tm.Month; gPc.HostDay = tm.Day;
            gPc.HostHour = tm.Hour; gPc.HostMin   = tm.Minute; gPc.HostSec = tm.Second;
        }
    }

    static const CHAR16 *hdd_names[] = { L"\\winxp.img", L"\\xp.img", L"\\disk.img", L"\\freedos.img" };
    static const CHAR16 *cd_names[]  = { L"\\winxp.iso", L"\\cdrom.iso", L"\\boot.iso" };
    UINTN sfs_cnt = 0;
    EFI_HANDLE *sfs_handles = NULL;
    int hdd_ok = 0, cd_ok = 0;

    /* Search our own volume first, then all SimpleFileSystem volumes */
    if (gBootRoot) {
        for (int i = 0; i < 4 && !hdd_ok; i++) {
            if (open_disk_image(gBootRoot, hdd_names[i], 0, &gHddStore) == 0) {
                pc_machine_attach_hdd(&gPc, gHddStore.FileBytes / 512ULL, uefi_disk_io, &gHddStore);
                hdd_ok = 1;
                log_str("Attached Primary HDD bytes="); log_hex(gHddStore.FileBytes); log_str("\r\n");
            }
        }
        for (int i = 0; i < 3 && !cd_ok; i++) {
            if (open_disk_image(gBootRoot, cd_names[i], 1, &gCdStore) == 0) {
                pc_machine_attach_cdrom(&gPc, gCdStore.FileBytes / 2048ULL, uefi_disk_io, &gCdStore);
                cd_ok = 1;
                log_str("Attached Secondary CD-ROM bytes="); log_hex(gCdStore.FileBytes); log_str("\r\n");
            }
        }
    }
    if ((!hdd_ok || !cd_ok) && !EFI_ERROR(gBS->LocateHandleBuffer(2 /*ByProtocol*/, &guid_sfs, NULL, &sfs_cnt, &sfs_handles))) {
        for (UINTN v = 0; v < sfs_cnt; v++) {
            EFI_SFS *sfs = NULL; EFI_FILE *rt = NULL;
            if (EFI_ERROR(gBS->HandleProtocol(sfs_handles[v], &guid_sfs, (void **)&sfs)) || !sfs) continue;
            if (EFI_ERROR(sfs->OpenVolume(sfs, &rt)) || !rt) continue;
            if (!gBootRoot) gBootRoot = rt;
            for (int i = 0; i < 4 && !hdd_ok; i++) {
                if (open_disk_image(rt, hdd_names[i], 0, &gHddStore) == 0) {
                    pc_machine_attach_hdd(&gPc, gHddStore.FileBytes / 512ULL, uefi_disk_io, &gHddStore);
                    hdd_ok = 1;
                    log_str("Attached Primary HDD from secondary volume bytes="); log_hex(gHddStore.FileBytes); log_str("\r\n");
                }
            }
            for (int i = 0; i < 3 && !cd_ok; i++) {
                if (open_disk_image(rt, cd_names[i], 1, &gCdStore) == 0) {
                    pc_machine_attach_cdrom(&gPc, gCdStore.FileBytes / 2048ULL, uefi_disk_io, &gCdStore);
                    cd_ok = 1;
                    log_str("Attached Secondary CD-ROM from secondary volume bytes="); log_hex(gCdStore.FileBytes); log_str("\r\n");
                }
            }
        }
        gBS->FreePool(sfs_handles);
    }

    /* 7. Detect Hardware VT-x TPR Shadow + Virtualize APIC Accesses & Build 4-Level EPT */
    int use_true_cap   = (int)((vmx_basic >> 55) & 1ULL);
    uint64_t proc_cap0 = rdmsr64(use_true_cap ? 0x48EU : 0x482U);
    int has_hw_tpr = (((proc_cap0 >> 32) & (1ULL << 21)) != 0) &&
                     (((sec_cap   >> 32) & (1ULL << 0))  != 0) &&
                     (gApicAccessHpa != 0);

    if (init_ept_tables(guest_ram_bytes, has_hw_tpr) != 0) {
        con_print(L"[!] FATAL: Failed to initialize EPT page tables!\r\n");
        flush_boot_log_to_usb();
        for (;;) gBS->Stall(1000000);
    }
    gPc.OnEptRemap = on_pc_ept_remap;
    gPc.EptCtx     = NULL;

    /* 8. Ensure Host has a non-zero Busy 64-bit TSS in GDT (mandatory for VT-x HOST_TR_SELECTOR!) */
    __asm__ volatile ("cli");
    DESC_PTR64 orig_gdtr, host_idtr;
    asm_sgdt(&orig_gdtr);
    asm_sidt(&host_idtr);
    uint16_t host_tr = asm_str();
    DESC_PTR64 active_gdtr = orig_gdtr;

    if ((host_tr & ~7U) == 0) {
        uint16_t copy_len = (orig_gdtr.Limit + 1U > 480U) ? 480U : (orig_gdtr.Limit + 1U);
        copy_len = (uint16_t)((copy_len + 7U) & ~7U);
        u_memset(gHostGdtBuf, 0, sizeof(gHostGdtBuf));
        u_memcpy(gHostGdtBuf, (const void *)(uintptr_t)orig_gdtr.Base, copy_len);

        u_memset(gHostTss64, 0, sizeof(gHostTss64));
        *(uint16_t *)(gHostTss64 + 102) = 104U; /* IOMapBase */
        uint64_t tss_addr = (uint64_t)(uintptr_t)gHostTss64;
        uint8_t *td = gHostGdtBuf + copy_len;
        *(uint16_t *)(td + 0) = 103U; /* Limit 103 */
        *(uint16_t *)(td + 2) = (uint16_t)(tss_addr & 0xFFFFULL);
        td[4] = (uint8_t)((tss_addr >> 16) & 0xFFULL);
        td[5] = 0x89U; /* Present, DPL=0, 64-bit Available TSS */
        td[6] = 0x00U;
        td[7] = (uint8_t)((tss_addr >> 24) & 0xFFULL);
        *(uint32_t *)(td + 8)  = (uint32_t)(tss_addr >> 32);
        *(uint32_t *)(td + 12) = 0;

        active_gdtr.Base  = (uint64_t)(uintptr_t)gHostGdtBuf;
        active_gdtr.Limit = (uint16_t)(copy_len + 16U - 1U);
        asm_lgdt(&active_gdtr);
        host_tr = copy_len;
        asm_ltr(host_tr);
    }

    uint16_t host_cs, host_ss, host_ds, host_es, host_fs, host_gs;
    __asm__ volatile ("movw %%cs, %0" : "=r"(host_cs));
    __asm__ volatile ("movw %%ds, %0" : "=r"(host_ds));
    __asm__ volatile ("movw %%ss, %0" : "=r"(host_ss));
    if ((host_ss & ~7U) == 0 && (host_ds & ~7U) != 0) {
        host_ss = host_ds & ~7U;
        __asm__ volatile ("movw %0, %%ss" :: "r"(host_ss));
    }
    __asm__ volatile ("movw %%es, %0" : "=r"(host_es));
    __asm__ volatile ("movw %%fs, %0" : "=r"(host_fs));
    __asm__ volatile ("movw %%gs, %0" : "=r"(host_gs));

    /* 9. Enter VMX Root Operation (VMXON) & Configure VMCS
     *    Ensure Host CR0 clears EM(2)/TS(3) and sets MP(1), and Host CR4 sets OSFXSR(9)+VMXE(13)
     *    so FXSAVE64/FXRSTOR64 in vmx_run_guest can never trigger #NM/#UD. */
    uint64_t host_cr0 = ((read_cr0() & ~((1ULL << 2) | (1ULL << 3))) | (1ULL << 1) | rdmsr64(0x486)) & rdmsr64(0x487);
    uint64_t host_cr4 = ((read_cr4() | (1ULL << 9) | (1ULL << 13)) | rdmsr64(0x488)) & rdmsr64(0x489);
    write_cr0(host_cr0);
    write_cr4(host_cr4);

    EFI_PHYSICAL_ADDRESS vmxon_phys = 0, vmcs_phys = 0;
    uint32_t *vmxon_va = (uint32_t *)alloc_aligned_pages(1, &vmxon_phys);
    uint32_t *vmcs_va  = (uint32_t *)alloc_aligned_pages(1, &vmcs_phys);
    uint32_t rev_id    = (uint32_t)(vmx_basic & 0x7FFFFFFFULL);
    vmxon_va[0] = rev_id;
    vmcs_va[0]  = rev_id;

    int rc = vmx_on(&vmxon_phys);
    if (rc != 0) {
        __asm__ volatile ("sti");
        con_print(L"[!] FATAL: VMXON failed!\r\n");
        log_str("FATAL: VMXON rc="); log_hex((uint64_t)rc); log_str("\r\n");
        flush_boot_log_to_usb();
        for (;;) gBS->Stall(1000000);
    }
    (void)vmx_clear(&vmcs_phys);
    (void)vmx_ptrld(&vmcs_phys);

    int use_true = (int)((vmx_basic >> 55) & 1ULL);
    uint64_t pin_cap   = rdmsr64(use_true ? 0x48DU : 0x481U);
    uint64_t proc_cap  = rdmsr64(use_true ? 0x48EU : 0x482U);
    uint64_t exit_cap  = rdmsr64(use_true ? 0x48FU : 0x483U);
    uint64_t entry_cap = rdmsr64(use_true ? 0x490U : 0x484U);

    uint32_t want_pin = (1U << 0) | (1U << 3); /* EXT_INTR + NMI exiting */
    if ((pin_cap >> 32) & (1ULL << 6)) {
        want_pin |= (1U << 6); /* Activate VMX-Preemption Timer (~8 ms max non-exiting slice) */
        gHasPreemptTimer = 1;
        uint32_t shift = (uint32_t)(rdmsr64(0x485) & 0x1FULL);
        gPreemptReload = (uint32_t)((gTscPerUs * 8000ULL) >> shift);
        if (gPreemptReload < 2000U) gPreemptReload = 2000U;
    }

    uint32_t want_proc  = (1U << 3) | (1U << 7) | (1U << 24) | (1U << 31) | (has_hw_tpr ? (1U << 21) : 0U);
    uint32_t want_sec   = (1U << 1) | (1U << 7) | (has_hw_tpr ? (1U << 0) : 0U);
    uint32_t pin_ctls   = adjust_vmx_ctl(want_pin, pin_cap);
    uint32_t proc_ctls  = adjust_vmx_ctl(want_proc, proc_cap); /* TSC_OFFSET + HLT + [TPR_SHADOW] + UNCOND_IO + SEC */
    uint32_t sec_ctls   = adjust_vmx_ctl(want_sec, sec_cap);   /* [VIRT_APIC] + EPT + UNRESTRICTED_GUEST */
    uint32_t exit_ctls  = adjust_vmx_ctl((1U << 9) | (1U << 18) | (1U << 19) | (1U << 20) | (1U << 21), exit_cap);
    uint32_t entry_ctls = adjust_vmx_ctl((1U << 14) | (1U << 15), entry_cap);

    vmx_write(VMCS_PIN_BASED_CTLS,   pin_ctls);
    vmx_write(VMCS_PRI_PROC_CTLS,    proc_ctls);
    vmx_write(VMCS_SEC_PROC_CTLS,    sec_ctls);
    vmx_write(VMCS_VM_EXIT_CTLS,     exit_ctls);
    vmx_write(VMCS_VM_ENTRY_CTLS,    entry_ctls);
    vmx_write(VMCS_EXCEPTION_BITMAP, 0);
    vmx_write(VMCS_TSC_OFFSET,       0);
    vmx_write(VMCS_EPT_POINTER,      gEpt.Eptp);
    if (has_hw_tpr) {
        vmx_write(VMCS_VIRTUAL_APIC_ADDR, gLapicHpa);
        vmx_write(VMCS_APIC_ACCESS_ADDR,  gApicAccessHpa);
        vmx_write(VMCS_TPR_THRESHOLD,     0);
        log_str("Enabled Hardware VT-x TPR Shadow + Virtualize APIC Accesses!\r\n");
    }

    /* Host State Fields (RPL & TI cleared per SDM 26.2.2) */
    vmx_write(VMCS_HOST_CR0, read_cr0());
    vmx_write(VMCS_HOST_CR3, read_cr3());
    vmx_write(VMCS_HOST_CR4, read_cr4());
    vmx_write(VMCS_HOST_CS_SEL, host_cs & 0xFFF8U);
    vmx_write(VMCS_HOST_SS_SEL, host_ss & 0xFFF8U);
    vmx_write(VMCS_HOST_DS_SEL, host_ds & 0xFFF8U);
    vmx_write(VMCS_HOST_ES_SEL, host_es & 0xFFF8U);
    vmx_write(VMCS_HOST_FS_SEL, host_fs & 0xFFF8U);
    vmx_write(VMCS_HOST_GS_SEL, host_gs & 0xFFF8U);
    vmx_write(VMCS_HOST_TR_SEL, host_tr & 0xFFF8U);

    vmx_write(VMCS_HOST_FS_BASE,   rdmsr64(0xC0000100U));
    vmx_write(VMCS_HOST_GS_BASE,   rdmsr64(0xC0000101U));
    vmx_write(VMCS_HOST_TR_BASE,   read_host_seg_base((const uint8_t *)(uintptr_t)active_gdtr.Base, host_tr));
    vmx_write(VMCS_HOST_GDTR_BASE, active_gdtr.Base);
    vmx_write(VMCS_HOST_IDTR_BASE, host_idtr.Base);
    vmx_write(VMCS_HOST_SYSENTER_CS,  (uint32_t)rdmsr64(0x174U));
    vmx_write(VMCS_HOST_SYSENTER_ESP, rdmsr64(0x175U));
    vmx_write(VMCS_HOST_SYSENTER_EIP, rdmsr64(0x176U));
    vmx_write(VMCS_HOST_IA32_PAT,     rdmsr64(0x277U));
    vmx_write(VMCS_HOST_IA32_EFER,    rdmsr64(0xC0000080U));

    GUEST_GPRS gprs;
    reset_guest_vcpu_state(&gprs);
    on_pc_ept_remap(NULL);

    log_str("VMXON + VMCS setup complete! Launching SeaBIOS at FFFF:0000...\r\n");

    /* =====================================================================
     * Main VT-x Hypervisor Execution Loop
     * ===================================================================== */
    int launched = 0;
    int do_poweroff = 0;
    uint64_t total_exits   = 0;
    uint64_t last_frame_us = 0;
    uint64_t last_input_us = 0;
    uint64_t last_timer_us = 0;
    uint64_t guest_apic_base = 0xFEE00900ULL;
    uint32_t cur_tpr_thresh  = 0;

    for (;;) {
        uint64_t now_us = (rdtsc64() - gBootTsc) / gTscPerUs;

        /* 1 kHz pure-C virtual chipset timer tick + fast PS/2 cursor step pump (zero UEFI overhead) */
        if (now_us >= last_timer_us + 950ULL) {
            last_timer_us = now_us;
            pc_tick_timers(&gPc, now_us);
            pump_abs_mouse_fast();
        }
        /* 125 Hz UEFI IRQ pulse + USB keyboard/mouse FIFO drain (timestamp updated AFTER call so
         * slow USB hub polling never starves guest VM execution!) */
        if (now_us >= last_input_us + 8000ULL) {
            __asm__ volatile ("sti");
            int inp_rc = poll_uefi_input(con_ex);
            __asm__ volatile ("cli");
            if (inp_rc != 0) {
                if (inp_rc == 2) {
                    log_str("User pressed F11 power-off hotkey.\r\n");
                    do_poweroff = 1;
                } else {
                    log_str("User pressed Ctrl+F11 exit-to-UEFI hotkey.\r\n");
                }
                break;
            }
            now_us = (rdtsc64() - gBootTsc) / gTscPerUs;
            last_input_us = now_us;
        }
        if (now_us >= last_frame_us + 33333ULL) {
            char hud[160];
            if (gShowHud) fmt_hud_line(hud, total_exits);
            uint32_t *target = back_fb ? back_fb : gop_fb;
            pc_render_frame(&gPc, target, fb_w, fb_h, fb_pitch, is_rgbx, gShowHud ? hud : NULL);
            if (back_fb && prev_fb) {
                size_t n64 = ((size_t)fb_pitch * fb_h) >> 1;
                const uint64_t *b64 = (const uint64_t *)back_fb;
                uint64_t *p64 = (uint64_t *)prev_fb;
                volatile uint64_t *g64 = (volatile uint64_t *)gop_fb;
                for (size_t i = 0; i < n64; i++) {
                    uint64_t v = b64[i];
                    if (v != p64[i]) {
                        p64[i] = v;
                        g64[i] = v;
                    }
                }
            } else if (back_fb) {
                u_memcpy(gop_fb, back_fb, (size_t)fb_pitch * fb_h * 4ULL);
            }
            now_us = (rdtsc64() - gBootTsc) / gTscPerUs;
            last_frame_us = now_us;
        }

        if (gPc.ShutdownRequested) {
            log_str("Guest requested ACPI S5 power-off.\r\n");
            do_poweroff = 1;
            break;
        }
        if (gPc.ResetRequested) {
            log_str("Guest requested system reset; resetting virtual PC + vCPU.\r\n");
            pc_machine_init(&gPc, guest_ram, guest_ram_bytes, bios_rom, vgabios_rom, vga_planes, vbe_lfb);
            u_memset(gLapicPage, 0, 4096);
            u_memcpy(gLapicPage, gPc.LapicRegsStorage, sizeof(gPc.LapicRegsStorage));
            gPc.LapicRegs = gLapicPage;
            if (hdd_ok) pc_machine_attach_hdd(&gPc, gHddStore.FileBytes / 512ULL, uefi_disk_io, &gHddStore);
            if (cd_ok)  pc_machine_attach_cdrom(&gPc, gCdStore.FileBytes / 2048ULL, uefi_disk_io, &gCdStore);
            gPc.OnEptRemap = on_pc_ept_remap;
            gMappedVbeGpa  = 0xE0000000U;
            reset_guest_vcpu_state(&gprs);
            on_pc_ept_remap(NULL);
        }

        /* Re-inject any interrupted IDT delivery event first, else check pending PIC/APIC IRQ */
        uint32_t idt_vec = (uint32_t)vmx_read(VMCS_IDT_VEC_INFO);
        if (idt_vec & 0x80000000U) {
            vmx_write(VMCS_VM_ENTRY_INTR_INFO, idt_vec);
            if (idt_vec & (1U << 11)) {
                vmx_write(VMCS_VM_ENTRY_ERR_CODE, vmx_read(VMCS_IDT_VEC_ERR_CODE));
            }
        } else if (pc_has_pending_irq(&gPc)) {
            uint64_t rfl  = vmx_read(VMCS_GUEST_RFLAGS);
            uint32_t intr = (uint32_t)vmx_read(VMCS_GUEST_INTR_STATE);
            if ((rfl & 0x200ULL) && (intr & 3U) == 0) {
                int vec = pc_ack_pending_irq(&gPc);
                if (vec >= 0) {
                    vmx_write(VMCS_VM_ENTRY_INTR_INFO, 0x80000000U | (uint32_t)vec);
                    proc_ctls &= ~(1U << 2);
                    vmx_write(VMCS_PRI_PROC_CTLS, proc_ctls);
                }
            } else {
                /* Request Interrupt-Window VM-Exit as soon as Guest executes STI */
                if (!(proc_ctls & (1U << 2))) {
                    proc_ctls |= (1U << 2);
                    vmx_write(VMCS_PRI_PROC_CTLS, proc_ctls);
                }
            }
        } else if (proc_ctls & (1U << 2)) {
            proc_ctls &= ~(1U << 2);
            vmx_write(VMCS_PRI_PROC_CTLS, proc_ctls);
        }

        if (has_hw_tpr) {
            uint32_t want_thresh = pc_get_tpr_threshold(&gPc);
            if (want_thresh != cur_tpr_thresh) {
                cur_tpr_thresh = want_thresh;
                vmx_write(VMCS_TPR_THRESHOLD, cur_tpr_thresh);
            }
        }

        int run_rc = vmx_run_guest(&gprs, launched, gHostFxBuf, gGuestFxBuf);
        if (run_rc != 0) {
            uint64_t err = vmx_read(VMCS_VM_INSTR_ERROR);
            log_str("FATAL: VMLAUNCH/VMRESUME failed rc="); log_hex((uint64_t)run_rc);
            log_str(" VM_INSTR_ERR="); log_hex(err);
            log_str(" CS:RIP="); log_hex(vmx_read(VMCS_GUEST_CS_SEL));
            log_str(":"); log_hex(vmx_read(VMCS_GUEST_RIP));
            log_str(" CR0="); log_hex(vmx_read(VMCS_GUEST_CR0));
            log_str("\r\n");
            break;
        }
        launched = 1;
        total_exits++;
        /* Keep virtual chipset clock exact on every exit (CMOS UIP, ACPI PM_TMR, LAPIC CCR) */
        gPc.UptimeUs = (rdtsc64() - gBootTsc) / gTscPerUs;
        if (gPc.LapicRegs[0x380U / 4U] != 0) {
            gPc.LapicRegs[0x390U / 4U] = pc_mmio_read(&gPc, 0xFEE00390ULL, 4);
        }

        uint32_t reason    = (uint32_t)(vmx_read(VMCS_EXIT_REASON) & 0xFFFFU);
        uint32_t instr_len = (uint32_t)vmx_read(VMCS_EXIT_INSTR_LEN);
        uint64_t qual      = vmx_read(VMCS_EXIT_QUALIFICATION);

        switch (reason) {
            case 1:  /* EXTERNAL_INTERRUPT */
                asm_pulse_interrupts();
                break;

            case 52: /* VMX_PREEMPTION_TIMER_EXPIRED */
            case 7:  /* INTERRUPT_WINDOW */
                break;

            case 12: { /* HLT */
                vmx_write(VMCS_GUEST_RIP, vmx_read(VMCS_GUEST_RIP) + instr_len);
                vmx_write(VMCS_GUEST_ACTIVITY_STATE, 0);
                uint64_t hus = (rdtsc64() - gBootTsc) / gTscPerUs;
                pc_tick_timers(&gPc, hus);
                pump_abs_mouse_fast();
                if (!pc_has_pending_irq(&gPc)) {
                    /* Run Stall with host interrupts ENABLED so UEFI timer + AMI USB SMM/DXE callbacks pump normally! */
                    __asm__ volatile ("sti");
                    gBS->Stall(300);
                    __asm__ volatile ("cli");
                } else {
                    asm_pulse_interrupts();
                }
                break;
            }

            case 10: { /* CPUID - Sanitize for Legacy 32-Bit Windows XP */
                uint32_t leaf = (uint32_t)gprs.rax;
                uint32_t sub  = (uint32_t)gprs.rcx;
                uint32_t a, b, c, d;
                __asm__ volatile ("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(leaf), "c"(sub));
                if (leaf == 1U) {
                    /* Mask VMX, XSAVE, OSXSAVE, AVX, x2APIC, TSC-Deadline, Hypervisor */
                    c &= ~((1U<<5) | (1U<<21) | (1U<<24) | (1U<<26) | (1U<<27) | (1U<<28) | (1U<<31));
                    d &= ~(1U << 28); /* Clear HTT (1 core) */
                    b = (b & 0xFF00FFFFU) | (1U << 16);
                } else if (leaf == 4U) {
                    a &= 0x03FFFFFFU; /* 1 core per package */
                } else if (leaf == 7U) {
                    b = c = d = 0;
                } else if (leaf == 0x0BU || leaf == 0x0DU || (leaf >= 0x40000000U && leaf <= 0x4FFFFFFFU)) {
                    a = b = c = d = 0;
                } else if (leaf == 0x80000001U) {
                    d &= ~(1U << 29); /* Hide 64-bit LM so XP/32-bit OS sees pure 32-bit Pentium/Core */
                    c = 0;
                }
                gprs.rax = a; gprs.rbx = b; gprs.rcx = c; gprs.rdx = d;
                vmx_write(VMCS_GUEST_RIP, vmx_read(VMCS_GUEST_RIP) + instr_len);
                break;
            }

            case 13: /* INVD (unconditional VM-Exit in VT-x) */
            case 54: /* WBINVD */
                vmx_write(VMCS_GUEST_RIP, vmx_read(VMCS_GUEST_RIP) + instr_len);
                break;

            case 28: { /* CR_ACCESS */
                uint8_t cr_num  = (uint8_t)(qual & 0xFULL);
                uint8_t acc_typ = (uint8_t)((qual >> 4) & 3ULL);
                uint8_t reg_idx = (uint8_t)((qual >> 8) & 0xFULL);
                uint64_t rsp_v  = vmx_read(VMCS_GUEST_RSP);
                if (acc_typ == 0) { /* MOV to CR */
                    uint64_t val = (reg_idx < 8) ? *gpr_ptr(&gprs, &rsp_v, reg_idx) : 0;
                    if (cr_num == 0) {
                        uint64_t f0 = rdmsr64(0x486) & ~0x80000001ULL;
                        uint64_t f1 = rdmsr64(0x487);
                        vmx_write(VMCS_CR0_READ_SHADOW, val);
                        vmx_write(VMCS_GUEST_CR0, ((val & ~0x60000000ULL) | 0x20ULL | f0) & f1);
                    } else if (cr_num == 4) {
                        uint64_t f0 = rdmsr64(0x488);
                        uint64_t f1 = rdmsr64(0x489);
                        vmx_write(VMCS_CR4_READ_SHADOW, val);
                        vmx_write(VMCS_GUEST_CR4, (val | (1ULL << 13) | f0) & f1);
                    } else if (cr_num == 3) {
                        vmx_write(VMCS_GUEST_CR3, val);
                    }
                } else if (acc_typ == 1) { /* MOV from CR */
                    uint64_t val = (cr_num == 3) ? vmx_read(VMCS_GUEST_CR3) : 0;
                    if (reg_idx < 8) *gpr_ptr(&gprs, &rsp_v, reg_idx) = val;
                    if (reg_idx == 4) vmx_write(VMCS_GUEST_RSP, rsp_v);
                } else if (acc_typ == 3) { /* LMSW */
                    uint16_t msw = (uint16_t)((qual >> 16) & 0xFFFFULL);
                    uint64_t cur = vmx_read(VMCS_CR0_READ_SHADOW);
                    uint64_t nxt = (cur & ~0xFULL) | (msw & 0xFULL) | (cur & 1ULL);
                    uint64_t f0  = rdmsr64(0x486) & ~0x80000001ULL;
                    vmx_write(VMCS_CR0_READ_SHADOW, nxt);
                    vmx_write(VMCS_GUEST_CR0, ((nxt & ~0x60000000ULL) | 0x20ULL | f0) & rdmsr64(0x487));
                } else if (acc_typ == 2) { /* CLTS */
                    vmx_write(VMCS_CR0_READ_SHADOW, vmx_read(VMCS_CR0_READ_SHADOW) & ~(1ULL << 3));
                    vmx_write(VMCS_GUEST_CR0, vmx_read(VMCS_GUEST_CR0) & ~(1ULL << 3));
                }
                vmx_write(VMCS_GUEST_RIP, vmx_read(VMCS_GUEST_RIP) + instr_len);
                break;
            }

            case 30: /* IO_INSTRUCTION */
                handle_io_exit(&gprs, qual, instr_len);
                break;

            case 31: { /* RDMSR */
                uint32_t msr = (uint32_t)gprs.rcx;
                uint64_t v = 0;
                if (msr == 0x10U) v = rdtsc64() + vmx_read(VMCS_TSC_OFFSET);
                else if (msr == 0x1BU) v = guest_apic_base;
                else if (msr == 0xFEU) v = 0x00000508ULL; /* MTRRcap: 8 var + fixed + WC */
                else if (msr == 0x2FFU) v = 0x00000C06ULL; /* MTRRdefType: enabled, WB */
                else if (msr == 0x174U) v = vmx_read(VMCS_GUEST_SYSENTER_CS);
                else if (msr == 0x175U) v = vmx_read(VMCS_GUEST_SYSENTER_ESP);
                else if (msr == 0x176U) v = vmx_read(VMCS_GUEST_SYSENTER_EIP);
                else if (msr == 0x277U) v = vmx_read(VMCS_GUEST_IA32_PAT);
                else if (msr == 0xC0000080U) v = vmx_read(VMCS_GUEST_IA32_EFER);
                gprs.rax = (uint32_t)v;
                gprs.rdx = (uint32_t)(v >> 32);
                vmx_write(VMCS_GUEST_RIP, vmx_read(VMCS_GUEST_RIP) + instr_len);
                break;
            }

            case 32: { /* WRMSR */
                uint32_t msr = (uint32_t)gprs.rcx;
                uint64_t v = ((gprs.rdx & 0xFFFFFFFFULL) << 32) | (gprs.rax & 0xFFFFFFFFULL);
                if (msr == 0x1BU) guest_apic_base = v;
                else if (msr == 0x10U) vmx_write(VMCS_TSC_OFFSET, v - rdtsc64()); /* guest TSC write */
                else if (msr == 0x174U) vmx_write(VMCS_GUEST_SYSENTER_CS,  v & 0xFFFFULL);
                else if (msr == 0x175U) vmx_write(VMCS_GUEST_SYSENTER_ESP, v);
                else if (msr == 0x176U) vmx_write(VMCS_GUEST_SYSENTER_EIP, v);
                else if (msr == 0x277U) vmx_write(VMCS_GUEST_IA32_PAT,     v);
                else if (msr == 0xC0000080U) vmx_write(VMCS_GUEST_IA32_EFER, v & 0x901ULL);
                vmx_write(VMCS_GUEST_RIP, vmx_read(VMCS_GUEST_RIP) + instr_len);
                break;
            }

            case 43: /* TPR_BELOW_THRESHOLD (trap-like: RIP already advanced, VTPR updated in gLapicPage!) */
                break;

            case 44: /* APIC_ACCESS (fault-like: non-TPR MMIO access to 0xFEE00000..0xFEE00FFF) */
                handle_ept_mmio_exit(&gprs, 0xFEE00000ULL | (qual & 0xFFFULL));
                break;

            case 48: /* EPT_VIOLATION (MMIO) */
                handle_ept_mmio_exit(&gprs, vmx_read(VMCS_GUEST_PHYSICAL_ADDR));
                break;

            case 2: /* TRIPLE_FAULT */
                log_str("GUEST TRIPLE FAULT at CS:RIP=");
                log_hex(vmx_read(VMCS_GUEST_CS_SEL)); log_str(":");
                log_hex(vmx_read(VMCS_GUEST_RIP));
                log_str(" CR0="); log_hex(vmx_read(VMCS_GUEST_CR0));
                log_str(" CR3="); log_hex(vmx_read(VMCS_GUEST_CR3));
                log_str("\r\n");
                goto exit_vm_loop;

            default:
                /* Inject #UD on VMX/XSETBV instructions, otherwise skip & log */
                if ((reason >= 18 && reason <= 27) || reason == 55) {
                    vmx_write(VMCS_VM_ENTRY_INTR_INFO, 0x80000306U); /* #UD */
                } else {
                    log_str("Unhandled exit reason="); log_hex(reason); log_str("\r\n");
                    vmx_write(VMCS_GUEST_RIP, vmx_read(VMCS_GUEST_RIP) + (instr_len ? instr_len : 1));
                }
                break;
        }
    }

exit_vm_loop:
    (void)vmx_clear(&vmcs_phys);
    (void)vmx_off();
    if (active_gdtr.Base != orig_gdtr.Base) asm_lgdt(&orig_gdtr);
    __asm__ volatile ("sti");

    for (uint32_t i = 0; i < gRawUsbHookCount; i++) {
        if (!gRawUsbHooks[i].SyncMode) {
            (void)gRawUsbHooks[i].UsbIo->UsbAsyncInterruptTransfer(
                gRawUsbHooks[i].UsbIo, gRawUsbHooks[i].Endpoint, 0, 0, 0, NULL, NULL);
        }
    }

    log_str("Exit Stats: SimpEvts="); log_hex(gSimpPtrEvts);
    log_str(" AbsEvts="); log_hex(gAbsPtrEvts);
    log_str(" MaxBatch="); log_hex(gMaxAbsBatch);
    log_str(" AsyncCb="); log_hex(gRawUsbCbCalls);
    log_str(" AsyncPkts="); log_hex(gRawUsbPkts);
    log_str(" SyncPkts="); log_hex(gRawUsbSyncPkts);
    log_str(" Ps2Reporting="); log_hex(gPc.Ps2.MouseReporting); log_str("\r\n");
    flush_boot_log_to_usb();

    if (do_poweroff && gST->RuntimeServices && gST->RuntimeServices->ResetSystem) {
        con_print(L"\r\n[+] Shutting down Compute Stick (log saved to \\vtx_boot.log)...\r\n");
        gBS->Stall(250000);
        gST->RuntimeServices->ResetSystem(2 /* EfiResetShutdown */, EFI_SUCCESS, 0, NULL);
    }

    con_print(L"\r\n[+] Exited XpVtx Hypervisor cleanly. Log saved to \\vtx_boot.log.\r\n");
    gBS->Stall(2000000);
    return EFI_SUCCESS;
}
