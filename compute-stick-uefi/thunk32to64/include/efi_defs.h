#ifndef EFI_DEFS_H
#define EFI_DEFS_H

#include <stdint.h>
#include <stddef.h>

/* =========================================================================
 * Common Fixed-Width UEFI Types & Constants (Identical on IA32 & X64)
 * ========================================================================= */
typedef uint8_t  BOOLEAN;
typedef uint16_t CHAR16;
typedef uint64_t EFI_PHYSICAL_ADDRESS;
typedef uint64_t EFI_VIRTUAL_ADDRESS;
typedef uint64_t EFI_LBA;

#define TRUE  ((BOOLEAN)1)
#define FALSE ((BOOLEAN)0)

/* Memory allocation types */
#define AllocateAnyPages          0
#define AllocateMaxAddress        1
#define AllocateAddress           2

/* Memory types */
#define EfiReservedMemoryType     0
#define EfiLoaderCode             1
#define EfiLoaderData             2
#define EfiBootServicesCode       3
#define EfiBootServicesData       4
#define EfiRuntimeServicesCode    5
#define EfiRuntimeServicesData    6
#define EfiConventionalMemory     7
#define EfiUnusableMemory         8
#define EfiACPIReclaimMemory      9
#define EfiACPIMemoryNVS          10
#define EfiMemoryMappedIO         11
#define EfiMemoryMappedIOPortSpace 12
#define EfiPalCode                13

#define EFI_MEMORY_UC             0x0000000000000001ULL
#define EFI_MEMORY_WC             0x0000000000000002ULL
#define EFI_MEMORY_WT             0x0000000000000004ULL
#define EFI_MEMORY_WB             0x0000000000000008ULL
#define EFI_MEMORY_WP             0x0000000000001000ULL
#define EFI_MEMORY_RP             0x0000000000002000ULL
#define EFI_MEMORY_XP             0x0000000000004000ULL
#define EFI_MEMORY_RUNTIME        0x8000000000000000ULL

/* LocateHandle search types */
#define AllHandles                0
#define ByRegisterNotify          1
#define ByProtocol                2

/* OpenProtocol attributes */
#define EFI_OPEN_PROTOCOL_BY_HANDLE_PROTOCOL  0x00000001U
#define EFI_OPEN_PROTOCOL_GET_PROTOCOL        0x00000002U
#define EFI_OPEN_PROTOCOL_TEST_PROTOCOL       0x00000004U
#define EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER 0x00000008U
#define EFI_OPEN_PROTOCOL_BY_DRIVER           0x00000010U
#define EFI_OPEN_PROTOCOL_EXCLUSIVE           0x00000020U

/* Event types */
#define EVT_TIMER                         0x80000000U
#define EVT_RUNTIME                       0x40000000U
#define EVT_NOTIFY_WAIT                   0x00000100U
#define EVT_NOTIFY_SIGNAL                 0x00000200U
#define EVT_SIGNAL_EXIT_BOOT_SERVICES     0x00000201U
#define EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE 0x60000202U

/* TPL levels */
#define TPL_APPLICATION 4
#define TPL_CALLBACK    8
#define TPL_NOTIFY      16
#define TPL_HIGH_LEVEL  31

/* Reset types */
#define EfiResetCold            0
#define EfiResetWarm            1
#define EfiResetShutdown        2
#define EfiResetPlatformSpecific 3

/* File modes & attributes */
#define EFI_FILE_MODE_READ      0x0000000000000001ULL
#define EFI_FILE_MODE_WRITE     0x0000000000000002ULL
#define EFI_FILE_MODE_CREATE    0x8000000000000000ULL

/* Variable attributes */
#define EFI_VARIABLE_NON_VOLATILE                          0x00000001U
#define EFI_VARIABLE_BOOTSERVICE_ACCESS                    0x00000002U
#define EFI_VARIABLE_RUNTIME_ACCESS                        0x00000004U
#define EFI_VARIABLE_HARDWARE_ERROR_RECORD                 0x00000008U
#define EFI_VARIABLE_AUTHENTICATED_WRITE_ACCESS            0x00000010U
#define EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS 0x00000020U
#define EFI_VARIABLE_APPEND_WRITE                          0x00000040U

/* Error codes (low 31 bits) */
#define EFI_SUCCESS_CODE               0U
#define EFI_LOAD_ERROR_CODE            1U
#define EFI_INVALID_PARAMETER_CODE     2U
#define EFI_UNSUPPORTED_CODE           3U
#define EFI_BAD_BUFFER_SIZE_CODE       4U
#define EFI_BUFFER_TOO_SMALL_CODE      5U
#define EFI_NOT_READY_CODE             6U
#define EFI_DEVICE_ERROR_CODE          7U
#define EFI_WRITE_PROTECTED_CODE       8U
#define EFI_OUT_OF_RESOURCES_CODE      9U
#define EFI_VOLUME_CORRUPTED_CODE      10U
#define EFI_VOLUME_FULL_CODE           11U
#define EFI_NO_MEDIA_CODE              12U
#define EFI_MEDIA_CHANGED_CODE         13U
#define EFI_NOT_FOUND_CODE             14U
#define EFI_ACCESS_DENIED_CODE         15U
#define EFI_TIMEOUT_CODE               18U
#define EFI_NOT_STARTED_CODE           19U
#define EFI_ALREADY_STARTED_CODE       20U
#define EFI_ABORTED_CODE               21U
#define EFI_SECURITY_VIOLATION_CODE    26U

#define EFI_ERR32(c) (0x80000000U | (uint32_t)(c))
#define EFI_ERR64(c) (0x8000000000000000ULL | (uint64_t)(c))

static inline uint64_t status_32_to_64(uint32_t s) {
    if (s == 0) return 0ULL;
    if (s & 0x80000000U) return 0x8000000000000000ULL | (uint64_t)(s & 0x7FFFFFFFU);
    return (uint64_t)s;
}

static inline uint32_t status_64_to_32(uint64_t s) {
    if (s == 0) return 0U;
    if (s >> 63) return 0x80000000U | (uint32_t)(s & 0x7FFFFFFFULL);
    return (uint32_t)s;
}

typedef struct {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t  Data4[8];
} EFI_GUID;

typedef struct {
    uint64_t Signature;
    uint32_t Revision;
    uint32_t HeaderSize;
    uint32_t CRC32;
    uint32_t Reserved;
} EFI_TABLE_HEADER;

typedef struct {
    uint16_t Year;
    uint8_t  Month;
    uint8_t  Day;
    uint8_t  Hour;
    uint8_t  Minute;
    uint8_t  Second;
    uint8_t  Pad1;
    uint32_t Nanosecond;
    int16_t  TimeZone;
    uint8_t  Daylight;
    uint8_t  Pad2;
} EFI_TIME;

typedef struct {
    uint32_t Resolution;
    uint32_t Accuracy;
    BOOLEAN  SetsToZero;
} EFI_TIME_CAPABILITIES;

typedef struct {
    uint16_t ScanCode;
    CHAR16   UnicodeChar;
} EFI_INPUT_KEY;

typedef struct {
    uint32_t KeyShiftState;
    uint8_t  KeyToggleState;
} EFI_KEY_STATE;

typedef struct {
    EFI_INPUT_KEY Key;
    EFI_KEY_STATE KeyState;
} EFI_KEY_DATA;

typedef struct {
    uint8_t Type;
    uint8_t SubType;
    uint8_t Length[2];
} EFI_DEVICE_PATH_PROTOCOL;

typedef struct {
    uint32_t             Type;
    uint32_t             Pad;
    EFI_PHYSICAL_ADDRESS PhysicalStart;
    EFI_VIRTUAL_ADDRESS  VirtualStart;
    uint64_t             NumberOfPages;
    uint64_t             Attribute;
} EFI_MEMORY_DESCRIPTOR;

_Static_assert(sizeof(EFI_MEMORY_DESCRIPTOR) == 40, "EFI_MEMORY_DESCRIPTOR must be 40 bytes");
_Static_assert(offsetof(EFI_MEMORY_DESCRIPTOR, PhysicalStart) == 8, "PhysicalStart offset must be 8");

typedef struct {
    int32_t MaxMode;
    int32_t Mode;
    int32_t Attribute;
    int32_t CursorColumn;
    int32_t CursorRow;
    BOOLEAN CursorVisible;
} SIMPLE_TEXT_OUTPUT_MODE;

typedef struct {
    uint32_t RedMask;
    uint32_t GreenMask;
    uint32_t BlueMask;
    uint32_t ReservedMask;
} EFI_PIXEL_BITMASK;

typedef struct {
    uint32_t          Version;
    uint32_t          HorizontalResolution;
    uint32_t          VerticalResolution;
    uint32_t          PixelFormat;
    EFI_PIXEL_BITMASK PixelInformation;
    uint32_t          PixelsPerScanLine;
} EFI_GRAPHICS_OUTPUT_MODE_INFORMATION;

typedef struct {
    uint8_t Blue;
    uint8_t Green;
    uint8_t Red;
    uint8_t Reserved;
} EFI_GRAPHICS_OUTPUT_BLT_PIXEL;

typedef struct {
    uint32_t MediaId;
    BOOLEAN  RemovableMedia;
    BOOLEAN  MediaPresent;
    BOOLEAN  LogicalPartition;
    BOOLEAN  ReadOnly;
    BOOLEAN  WriteCaching;
    uint32_t BlockSize;
    uint32_t IoAlign;
    EFI_LBA  LastBlock;
    EFI_LBA  LowestAlignedLba;
    uint32_t LogicalBlocksPerPhysicalBlock;
    uint32_t OptimalTransferLengthGranularity;
} EFI_BLOCK_IO_MEDIA;

_Static_assert(offsetof(EFI_BLOCK_IO_MEDIA, LastBlock) == 24, "LastBlock offset must be 24");

/* =========================================================================
 * Explicit 32-Bit (IA32) UEFI Table & Protocol Layouts (uint32_t pointers)
 * ========================================================================= */
typedef struct {
    EFI_GUID VendorGuid;
    uint32_t VendorTable;
} EFI_CONFIGURATION_TABLE_32;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    uint32_t GetTime;
    uint32_t SetTime;
    uint32_t GetWakeupTime;
    uint32_t SetWakeupTime;
    uint32_t SetVirtualAddressMap;
    uint32_t ConvertPointer;
    uint32_t GetVariable;
    uint32_t GetNextVariableName;
    uint32_t SetVariable;
    uint32_t GetNextHighMonotonicCount;
    uint32_t ResetSystem;
    uint32_t UpdateCapsule;
    uint32_t QueryCapsuleCapabilities;
    uint32_t QueryVariableInfo;
} EFI_RUNTIME_SERVICES_32;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    /* Task Priority */
    uint32_t RaiseTPL;
    uint32_t RestoreTPL;
    /* Memory */
    uint32_t AllocatePages;
    uint32_t FreePages;
    uint32_t GetMemoryMap;
    uint32_t AllocatePool;
    uint32_t FreePool;
    /* Event & Timer */
    uint32_t CreateEvent;
    uint32_t SetTimer;
    uint32_t WaitForEvent;
    uint32_t SignalEvent;
    uint32_t CloseEvent;
    uint32_t CheckEvent;
    /* Protocol Handler */
    uint32_t InstallProtocolInterface;
    uint32_t ReinstallProtocolInterface;
    uint32_t UninstallProtocolInterface;
    uint32_t HandleProtocol;
    uint32_t Reserved;
    uint32_t RegisterProtocolNotify;
    uint32_t LocateHandle;
    uint32_t LocateDevicePath;
    uint32_t InstallConfigurationTable;
    /* Image */
    uint32_t LoadImage;
    uint32_t StartImage;
    uint32_t Exit;
    uint32_t UnloadImage;
    uint32_t ExitBootServices;
    /* Misc */
    uint32_t GetNextMonotonicCount;
    uint32_t Stall;
    uint32_t SetWatchdogTimer;
    /* DriverSupport */
    uint32_t ConnectController;
    uint32_t DisconnectController;
    /* Open and Close Protocol */
    uint32_t OpenProtocol;
    uint32_t CloseProtocol;
    uint32_t OpenProtocolInformation;
    /* Library */
    uint32_t ProtocolsPerHandle;
    uint32_t LocateHandleBuffer;
    uint32_t LocateProtocol;
    uint32_t InstallMultipleProtocolInterfaces;
    uint32_t UninstallMultipleProtocolInterfaces;
    /* 32-bit CRC */
    uint32_t CalculateCrc32;
    /* Misc */
    uint32_t CopyMem;
    uint32_t SetMem;
    uint32_t CreateEventEx;
} EFI_BOOT_SERVICES_32;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    uint32_t FirmwareVendor;
    uint32_t FirmwareRevision;
    uint32_t ConsoleInHandle;
    uint32_t ConIn;
    uint32_t ConsoleOutHandle;
    uint32_t ConOut;
    uint32_t StandardErrorHandle;
    uint32_t StdErr;
    uint32_t RuntimeServices;
    uint32_t BootServices;
    uint32_t NumberOfTableEntries;
    uint32_t ConfigurationTable;
} EFI_SYSTEM_TABLE_32;

typedef struct {
    uint32_t Revision;
    uint32_t ParentHandle;
    uint32_t SystemTable;
    uint32_t DeviceHandle;
    uint32_t FilePath;
    uint32_t Reserved;
    uint32_t LoadOptionsSize;
    uint32_t LoadOptions;
    uint32_t ImageBase;
    uint64_t ImageSize;
    uint32_t ImageCodeType;
    uint32_t ImageDataType;
    uint32_t Unload;
} EFI_LOADED_IMAGE_PROTOCOL_32;

typedef struct {
    uint32_t Reset;
    uint32_t ReadKeyStroke;
    uint32_t WaitForKey;
} EFI_SIMPLE_TEXT_INPUT_PROTOCOL_32;

typedef struct {
    uint32_t Reset;
    uint32_t ReadKeyStrokeEx;
    uint32_t WaitForKeyEx;
    uint32_t SetState;
    uint32_t RegisterKeyNotify;
    uint32_t UnregisterKeyNotify;
} EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_32;

typedef struct {
    uint32_t Reset;
    uint32_t OutputString;
    uint32_t TestString;
    uint32_t QueryMode;
    uint32_t SetMode;
    uint32_t SetAttribute;
    uint32_t ClearScreen;
    uint32_t SetCursorPosition;
    uint32_t EnableCursor;
    uint32_t Mode;
} EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32;

typedef struct {
    uint64_t Revision;
    uint32_t Media;
    uint32_t Reset;
    uint32_t ReadBlocks;
    uint32_t WriteBlocks;
    uint32_t FlushBlocks;
} EFI_BLOCK_IO_PROTOCOL_32;

typedef struct {
    uint64_t Revision;
    uint32_t ReadDisk;
    uint32_t WriteDisk;
} EFI_DISK_IO_PROTOCOL_32;

typedef struct {
    uint64_t Revision;
    uint32_t OpenVolume;
} EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_32;

typedef struct {
    uint64_t Revision;
    uint32_t Open;
    uint32_t Close;
    uint32_t Delete;
    uint32_t Read;
    uint32_t Write;
    uint32_t GetPosition;
    uint32_t SetPosition;
    uint32_t GetInfo;
    uint32_t SetInfo;
    uint32_t Flush;
} EFI_FILE_PROTOCOL_32;

typedef struct {
    uint32_t             MaxMode;
    uint32_t             Mode;
    uint32_t             Info;
    uint32_t             SizeOfInfo;
    EFI_PHYSICAL_ADDRESS FrameBufferBase;
    uint32_t             FrameBufferSize;
} EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE_32;

_Static_assert(offsetof(EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE_32, FrameBufferBase) == 16, "GOP32 FrameBufferBase offset");

typedef struct {
    uint32_t QueryMode;
    uint32_t SetMode;
    uint32_t Blt;
    uint32_t Mode;
} EFI_GRAPHICS_OUTPUT_PROTOCOL_32;

/* =========================================================================
 * Shared Runtime64 State Block (Lives in EfiRuntimeServicesData < 4 GiB)
 * ========================================================================= */
#define RT64_VAR_STORE_MAX_BYTES (128U * 1024U)
#define RT64_MAX_VIRT_CALLBACKS  8

/* Packed variable record in VarStore:
 *   uint8_t  Valid;          (1 = active, 0 = deleted)
 *   uint8_t  Pad[3];
 *   uint32_t Attributes;
 *   uint32_t NameBytes;      (including NUL CHAR16)
 *   uint32_t DataBytes;
 *   EFI_GUID VendorGuid;
 *   uint8_t  Payload[NameBytes + DataBytes]; (4-byte aligned advance)
 */
typedef struct {
    uint8_t  Valid;
    uint8_t  Pad[3];
    uint32_t Attributes;
    uint32_t NameBytes;
    uint32_t DataBytes;
    EFI_GUID VendorGuid;
} RT64_VAR_RECORD_HDR;

typedef struct {
    uint64_t Signature;           /* 'RT64DATA' */
    uint64_t SelfPhysAddr;
    uint64_t RtCodePhysBase;
    uint64_t RtCodeSize;
    uint64_t SystemTable64Addr;   /* Physical before SetVirtualAddressMap, converted if runtime */
    uint64_t RuntimeServices64Addr;
    uint32_t VirtualModeActive;
    uint32_t HighMonotonicCount;
    uint16_t AcpiPm1aCntPort;
    uint16_t AcpiPm1bCntPort;
    uint16_t AcpiSlpTypS5a;
    uint16_t AcpiSlpTypS5b;
    uint32_t VarStoreUsed;
    uint32_t VarStoreCapacity;
    /* Registered EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE 64-bit callbacks */
    uint32_t VirtCbCount;
    uint32_t Reserved0;
    uint64_t VirtCbFn[RT64_MAX_VIRT_CALLBACKS];
    uint64_t VirtCbCtx[RT64_MAX_VIRT_CALLBACKS];
    uint64_t VirtCbEvent[RT64_MAX_VIRT_CALLBACKS];
    /* Embedded EFI_RUNTIME_SERVICES_64 table (136 bytes) */
    uint8_t  RuntimeServicesTable[144];
    /* Embedded NVRAM variable store */
    uint8_t  VarStore[RT64_VAR_STORE_MAX_BYTES];
} RT64_SHARED_DATA;

/* =========================================================================
 * Shared 32<->64 Boot Context (Allocated < 4 GiB by entry32.c)
 * ========================================================================= */
#pragma pack(push, 1)
typedef struct {
    uint16_t Limit;
    uint64_t Base;
} DESCRIPTOR_PTR64;

typedef struct {
    uint16_t Limit;
    uint32_t Base;
} DESCRIPTOR_PTR32;

typedef struct {
    uint64_t Signature;            /* 0x00: 'THNK3264' */
    uint32_t ImageHandle32;        /* 0x08: 32-bit BOOTIA32.EFI handle */
    uint32_t SystemTable32;        /* 0x0C: 32-bit EFI_SYSTEM_TABLE* */
    uint32_t Pml4Phys;             /* 0x10: Thunk 64-bit identity PML4 (< 4 GiB) */
    uint32_t GdtPhys;              /* 0x14: Mixed GDT base (< 4 GiB) */
    uint16_t GdtLimit;             /* 0x18: Mixed GDT limit */
    uint16_t Cs32Selector;         /* 0x1A: 0x08 */
    uint16_t Ds32Selector;         /* 0x1C: 0x10 */
    uint16_t Cs64Selector;         /* 0x1E: 0x18 */
    uint16_t Ds64Selector;         /* 0x20: 0x20 */
    uint16_t Pad0;                 /* 0x22 */

    /* Saved 32-bit UEFI Firmware CPU State (captured in entry32) */
    uint32_t Fw32Cr0;              /* 0x24 */
    uint32_t Fw32Cr3;              /* 0x28 */
    uint32_t Fw32Cr4;              /* 0x2C */
    uint32_t Fw32Esp;              /* 0x30: Dedicated 32-bit call stack top */
    uint32_t Fw32Eflags;           /* 0x34 */
    uint16_t Fw32Cs;               /* 0x38 */
    uint16_t Fw32Ds;               /* 0x3A */
    uint16_t Fw32Es;               /* 0x3C */
    uint16_t Fw32Ss;               /* 0x3E */
    uint16_t Fw32Fs;               /* 0x40 */
    uint16_t Fw32Gs;               /* 0x42 */
    DESCRIPTOR_PTR32 Fw32Gdtr;     /* 0x44 (6 bytes) */
    DESCRIPTOR_PTR32 Fw32Idtr;     /* 0x4A (6 bytes) */

    /* Runtime64 relocated module info */
    uint64_t Rt64CodeBase;         /* 0x50 */
    uint64_t Rt64CodeSize;         /* 0x58 */
    uint64_t Rt64EntryAddr;        /* 0x60: void rt64_init(RT64_SHARED_DATA*) */
    uint64_t Rt64DataAddr;         /* 0x68: RT64_SHARED_DATA* */

    /* Core64 relocated module info */
    uint64_t Core64Base;           /* 0x70 */
    uint64_t Core64Size;           /* 0x78 */
    uint64_t Core64Entry;          /* 0x80 */
    uint64_t Core64StackTop;       /* 0x88 */

    /* 64->32 Call Bridge Mailbox */
    uint32_t Call32TargetFn;       /* 0x90 */
    uint32_t Call32ArgCount;       /* 0x94 */
    uint32_t Call32Args[16];       /* 0x98..0xD7 */
    uint32_t Call32RetVal;         /* 0xD8 */
    uint32_t Call32NoSti;          /* 0xDC: 1 during ExitBootServices */
    uint32_t DebugPortE9Present;   /* 0xE0: 1 if inb(0xE9)==0xE9 */
    uint32_t ExitBootServicesDone; /* 0xE4 */
    uint32_t NxSupported;          /* 0xE8: 1 if CPUID.80000001:EDX[20] */
    uint32_t Fw32Efer;             /* 0xEC: Saved 32-bit IA32_EFER (preserves NXE!) */

    /* Caller 64-bit CPU State Saved Across thunk_call32_asm */
    uint64_t Caller64Rsp;          /* 0xF0 */
    uint64_t Caller64Rflags;       /* 0xF8 */
    uint64_t Caller64Cr0;          /* 0x100 */
    uint64_t Caller64Cr3;          /* 0x108 */
    uint64_t Caller64Cr4;          /* 0x110 */
    uint64_t Caller64Efer;         /* 0x118 */
    uint64_t Caller64FsBase;       /* 0x120 */
    uint64_t Caller64GsBase;       /* 0x128 */
    DESCRIPTOR_PTR64 Caller64Gdtr; /* 0x130 (10 bytes) */
    DESCRIPTOR_PTR64 Caller64Idtr; /* 0x13A (10 bytes) */
    uint16_t Caller64Cs;           /* 0x144 */
    uint16_t Caller64Ds;           /* 0x146 */
    uint16_t Caller64Es;           /* 0x148 */
    uint16_t Caller64Ss;           /* 0x14A */
    DESCRIPTOR_PTR32 ThunkGdtr32;  /* 0x14C (6 bytes: GdtLimit + GdtPhys) */
    DESCRIPTOR_PTR64 ThunkGdtr64;  /* 0x152 (10 bytes: GdtLimit + (uint64_t)GdtPhys) */
} THUNK_CONTEXT;
#pragma pack(pop)

_Static_assert(offsetof(THUNK_CONTEXT, Fw32Cr0) == 0x24, "Fw32Cr0 offset");
_Static_assert(offsetof(THUNK_CONTEXT, Fw32Gdtr) == 0x44, "Fw32Gdtr offset");
_Static_assert(offsetof(THUNK_CONTEXT, Rt64CodeBase) == 0x50, "Rt64CodeBase offset");
_Static_assert(offsetof(THUNK_CONTEXT, Call32TargetFn) == 0x90, "Call32TargetFn offset");
_Static_assert(offsetof(THUNK_CONTEXT, Call32RetVal) == 0xD8, "Call32RetVal offset");
_Static_assert(offsetof(THUNK_CONTEXT, Caller64Rsp) == 0xF0, "Caller64Rsp offset");
_Static_assert(offsetof(THUNK_CONTEXT, Caller64Gdtr) == 0x130, "Caller64Gdtr offset");
_Static_assert(offsetof(THUNK_CONTEXT, Caller64Cs) == 0x144, "Caller64Cs offset");
_Static_assert(offsetof(THUNK_CONTEXT, ThunkGdtr32) == 0x14C, "ThunkGdtr32 offset");
_Static_assert(offsetof(THUNK_CONTEXT, ThunkGdtr64) == 0x152, "ThunkGdtr64 offset");

/* Common CRC32 helper */
static inline uint32_t efi_crc32(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320U & (uint32_t)(-(int32_t)(crc & 1U)));
        }
    }
    return ~crc;
}

#endif /* EFI_DEFS_H */
