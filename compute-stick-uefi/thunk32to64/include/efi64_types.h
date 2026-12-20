#ifndef EFI64_TYPES_H
#define EFI64_TYPES_H

#include "efi_defs.h"

/* Native 64-bit X64 UEFI Types (compiled with -target x86_64-unknown-windows => ms_abi) */
typedef uint64_t EFI_STATUS;
typedef uint64_t UINTN;
typedef uint64_t EFI_TPL;
typedef void    *EFI_HANDLE;
typedef void    *EFI_EVENT;

#define EFI_SUCCESS               0ULL
#define EFI_LOAD_ERROR            EFI_ERR64(EFI_LOAD_ERROR_CODE)
#define EFI_INVALID_PARAMETER     EFI_ERR64(EFI_INVALID_PARAMETER_CODE)
#define EFI_UNSUPPORTED           EFI_ERR64(EFI_UNSUPPORTED_CODE)
#define EFI_BAD_BUFFER_SIZE       EFI_ERR64(EFI_BAD_BUFFER_SIZE_CODE)
#define EFI_BUFFER_TOO_SMALL      EFI_ERR64(EFI_BUFFER_TOO_SMALL_CODE)
#define EFI_NOT_READY             EFI_ERR64(EFI_NOT_READY_CODE)
#define EFI_DEVICE_ERROR          EFI_ERR64(EFI_DEVICE_ERROR_CODE)
#define EFI_WRITE_PROTECTED       EFI_ERR64(EFI_WRITE_PROTECTED_CODE)
#define EFI_OUT_OF_RESOURCES      EFI_ERR64(EFI_OUT_OF_RESOURCES_CODE)
#define EFI_NOT_FOUND             EFI_ERR64(EFI_NOT_FOUND_CODE)
#define EFI_ACCESS_DENIED         EFI_ERR64(EFI_ACCESS_DENIED_CODE)
#define EFI_TIMEOUT               EFI_ERR64(EFI_TIMEOUT_CODE)
#define EFI_ALREADY_STARTED       EFI_ERR64(EFI_ALREADY_STARTED_CODE)
#define EFI_ABORTED               EFI_ERR64(EFI_ABORTED_CODE)
#define EFI_SECURITY_VIOLATION    EFI_ERR64(EFI_SECURITY_VIOLATION_CODE)

#define EFI_ERROR(s)              (((int64_t)(s)) < 0)

typedef void (*EFI_EVENT_NOTIFY_64)(EFI_EVENT Event, void *Context);

typedef struct {
    EFI_GUID VendorGuid;
    void    *VendorTable;
} EFI_CONFIGURATION_TABLE_64;

typedef struct {
    uint32_t       CapsuleArrayNumber;
    uint32_t       Pad;
    void          *CapsulePtr[1];
} EFI_CAPSULE_HEADER_64;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    EFI_STATUS (*GetTime)(EFI_TIME *Time, EFI_TIME_CAPABILITIES *Capabilities);
    EFI_STATUS (*SetTime)(EFI_TIME *Time);
    EFI_STATUS (*GetWakeupTime)(BOOLEAN *Enabled, BOOLEAN *Pending, EFI_TIME *Time);
    EFI_STATUS (*SetWakeupTime)(BOOLEAN Enable, EFI_TIME *Time);
    EFI_STATUS (*SetVirtualAddressMap)(UINTN MemoryMapSize, UINTN DescriptorSize, uint32_t DescriptorVersion, EFI_MEMORY_DESCRIPTOR *VirtualMap);
    EFI_STATUS (*ConvertPointer)(UINTN DebugDisposition, void **Address);
    EFI_STATUS (*GetVariable)(CHAR16 *VariableName, EFI_GUID *VendorGuid, uint32_t *Attributes, UINTN *DataSize, void *Data);
    EFI_STATUS (*GetNextVariableName)(UINTN *VariableNameSize, CHAR16 *VariableName, EFI_GUID *VendorGuid);
    EFI_STATUS (*SetVariable)(CHAR16 *VariableName, EFI_GUID *VendorGuid, uint32_t Attributes, UINTN DataSize, void *Data);
    EFI_STATUS (*GetNextHighMonotonicCount)(uint32_t *HighCount);
    void       (*ResetSystem)(int ResetType, EFI_STATUS ResetStatus, UINTN DataSize, void *ResetData);
    EFI_STATUS (*UpdateCapsule)(void **CapsuleHeaderArray, UINTN CapsuleCount, EFI_PHYSICAL_ADDRESS ScatterGatherList);
    EFI_STATUS (*QueryCapsuleCapabilities)(void **CapsuleHeaderArray, UINTN CapsuleCount, uint64_t *MaximumCapsuleSize, int *ResetType);
    EFI_STATUS (*QueryVariableInfo)(uint32_t Attributes, uint64_t *MaximumVariableStorageSize, uint64_t *RemainingVariableStorageSize, uint64_t *MaximumVariableSize);
} EFI_RUNTIME_SERVICES_64;

_Static_assert(sizeof(EFI_RUNTIME_SERVICES_64) <= 144, "EFI_RUNTIME_SERVICES_64 fits in RT64_SHARED_DATA");

typedef struct _EFI_SIMPLE_TEXT_INPUT_PROTOCOL_64 {
    EFI_STATUS (*Reset)(struct _EFI_SIMPLE_TEXT_INPUT_PROTOCOL_64 *This, BOOLEAN ExtendedVerification);
    EFI_STATUS (*ReadKeyStroke)(struct _EFI_SIMPLE_TEXT_INPUT_PROTOCOL_64 *This, EFI_INPUT_KEY *Key);
    EFI_EVENT  WaitForKey;
} EFI_SIMPLE_TEXT_INPUT_PROTOCOL_64;

typedef struct _EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_64 {
    EFI_STATUS (*Reset)(struct _EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_64 *This, BOOLEAN ExtendedVerification);
    EFI_STATUS (*ReadKeyStrokeEx)(struct _EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_64 *This, EFI_KEY_DATA *KeyData);
    EFI_EVENT  WaitForKeyEx;
    EFI_STATUS (*SetState)(struct _EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_64 *This, uint8_t *KeyToggleState);
    EFI_STATUS (*RegisterKeyNotify)(struct _EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_64 *This, EFI_KEY_DATA *KeyData, void *KeyNotificationFunction, void **NotifyHandle);
    EFI_STATUS (*UnregisterKeyNotify)(struct _EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_64 *This, void *NotificationHandle);
} EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_64;

typedef struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 {
    EFI_STATUS (*Reset)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, BOOLEAN ExtendedVerification);
    EFI_STATUS (*OutputString)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, CHAR16 *String);
    EFI_STATUS (*TestString)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, CHAR16 *String);
    EFI_STATUS (*QueryMode)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, UINTN ModeNumber, UINTN *Columns, UINTN *Rows);
    EFI_STATUS (*SetMode)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, UINTN ModeNumber);
    EFI_STATUS (*SetAttribute)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, UINTN Attribute);
    EFI_STATUS (*ClearScreen)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This);
    EFI_STATUS (*SetCursorPosition)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, UINTN Column, UINTN Row);
    EFI_STATUS (*EnableCursor)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *This, BOOLEAN Visible);
    SIMPLE_TEXT_OUTPUT_MODE *Mode;
} EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64;

typedef struct {
    EFI_HANDLE AgentHandle;
    EFI_HANDLE ControllerHandle;
    uint32_t   Attributes;
    uint32_t   OpenCount;
} EFI_OPEN_PROTOCOL_INFORMATION_ENTRY_64;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    /* Task Priority */
    EFI_TPL    (*RaiseTPL)(EFI_TPL NewTpl);
    void       (*RestoreTPL)(EFI_TPL OldTpl);
    /* Memory */
    EFI_STATUS (*AllocatePages)(int Type, int MemoryType, UINTN Pages, EFI_PHYSICAL_ADDRESS *Memory);
    EFI_STATUS (*FreePages)(EFI_PHYSICAL_ADDRESS Memory, UINTN Pages);
    EFI_STATUS (*GetMemoryMap)(UINTN *MemoryMapSize, EFI_MEMORY_DESCRIPTOR *MemoryMap, UINTN *MapKey, UINTN *DescriptorSize, uint32_t *DescriptorVersion);
    EFI_STATUS (*AllocatePool)(int PoolType, UINTN Size, void **Buffer);
    EFI_STATUS (*FreePool)(void *Buffer);
    /* Event & Timer */
    EFI_STATUS (*CreateEvent)(uint32_t Type, EFI_TPL NotifyTpl, EFI_EVENT_NOTIFY_64 NotifyFunction, void *NotifyContext, EFI_EVENT *Event);
    EFI_STATUS (*SetTimer)(EFI_EVENT Event, int Type, uint64_t TriggerTime);
    EFI_STATUS (*WaitForEvent)(UINTN NumberOfEvents, EFI_EVENT *Event, UINTN *Index);
    EFI_STATUS (*SignalEvent)(EFI_EVENT Event);
    EFI_STATUS (*CloseEvent)(EFI_EVENT Event);
    EFI_STATUS (*CheckEvent)(EFI_EVENT Event);
    /* Protocol Handler */
    EFI_STATUS (*InstallProtocolInterface)(EFI_HANDLE *Handle, EFI_GUID *Protocol, int InterfaceType, void *Interface);
    EFI_STATUS (*ReinstallProtocolInterface)(EFI_HANDLE Handle, EFI_GUID *Protocol, void *OldInterface, void *NewInterface);
    EFI_STATUS (*UninstallProtocolInterface)(EFI_HANDLE Handle, EFI_GUID *Protocol, void *Interface);
    EFI_STATUS (*HandleProtocol)(EFI_HANDLE Handle, EFI_GUID *Protocol, void **Interface);
    void      *Reserved;
    EFI_STATUS (*RegisterProtocolNotify)(EFI_GUID *Protocol, EFI_EVENT Event, void **Registration);
    EFI_STATUS (*LocateHandle)(int SearchType, EFI_GUID *Protocol, void *SearchKey, UINTN *BufferSize, EFI_HANDLE *Buffer);
    EFI_STATUS (*LocateDevicePath)(EFI_GUID *Protocol, EFI_DEVICE_PATH_PROTOCOL **DevicePath, EFI_HANDLE *Device);
    EFI_STATUS (*InstallConfigurationTable)(EFI_GUID *Guid, void *Table);
    /* Image */
    EFI_STATUS (*LoadImage)(BOOLEAN BootPolicy, EFI_HANDLE ParentImageHandle, EFI_DEVICE_PATH_PROTOCOL *DevicePath, void *SourceBuffer, UINTN SourceSize, EFI_HANDLE *ImageHandle);
    EFI_STATUS (*StartImage)(EFI_HANDLE ImageHandle, UINTN *ExitDataSize, CHAR16 **ExitData);
    EFI_STATUS (*Exit)(EFI_HANDLE ImageHandle, EFI_STATUS ExitStatus, UINTN ExitDataSize, CHAR16 *ExitData);
    EFI_STATUS (*UnloadImage)(EFI_HANDLE ImageHandle);
    EFI_STATUS (*ExitBootServices)(EFI_HANDLE ImageHandle, UINTN MapKey);
    /* Misc */
    EFI_STATUS (*GetNextMonotonicCount)(uint64_t *Count);
    EFI_STATUS (*Stall)(UINTN Microseconds);
    EFI_STATUS (*SetWatchdogTimer)(UINTN Timeout, uint64_t WatchdogCode, UINTN DataSize, CHAR16 *WatchdogData);
    /* DriverSupport */
    EFI_STATUS (*ConnectController)(EFI_HANDLE ControllerHandle, EFI_HANDLE *DriverImageHandle, EFI_DEVICE_PATH_PROTOCOL *RemainingDevicePath, BOOLEAN Recursive);
    EFI_STATUS (*DisconnectController)(EFI_HANDLE ControllerHandle, EFI_HANDLE DriverImageHandle, EFI_HANDLE ChildHandle);
    /* Open and Close Protocol */
    EFI_STATUS (*OpenProtocol)(EFI_HANDLE Handle, EFI_GUID *Protocol, void **Interface, EFI_HANDLE AgentHandle, EFI_HANDLE ControllerHandle, uint32_t Attributes);
    EFI_STATUS (*CloseProtocol)(EFI_HANDLE Handle, EFI_GUID *Protocol, EFI_HANDLE AgentHandle, EFI_HANDLE ControllerHandle);
    EFI_STATUS (*OpenProtocolInformation)(EFI_HANDLE Handle, EFI_GUID *Protocol, EFI_OPEN_PROTOCOL_INFORMATION_ENTRY_64 **EntryBuffer, UINTN *EntryCount);
    /* Library */
    EFI_STATUS (*ProtocolsPerHandle)(EFI_HANDLE Handle, EFI_GUID ***ProtocolBuffer, UINTN *ProtocolBufferCount);
    EFI_STATUS (*LocateHandleBuffer)(int SearchType, EFI_GUID *Protocol, void *SearchKey, UINTN *NoHandles, EFI_HANDLE **Buffer);
    EFI_STATUS (*LocateProtocol)(EFI_GUID *Protocol, void *Registration, void **Interface);
    EFI_STATUS (*InstallMultipleProtocolInterfaces)(EFI_HANDLE *Handle, ...);
    EFI_STATUS (*UninstallMultipleProtocolInterfaces)(EFI_HANDLE Handle, ...);
    /* 32-bit CRC */
    EFI_STATUS (*CalculateCrc32)(void *Data, UINTN DataSize, uint32_t *Crc32);
    /* Misc */
    void       (*CopyMem)(void *Destination, void *Source, UINTN Length);
    void       (*SetMem)(void *Buffer, UINTN Size, uint8_t Value);
    EFI_STATUS (*CreateEventEx)(uint32_t Type, EFI_TPL NotifyTpl, EFI_EVENT_NOTIFY_64 NotifyFunction, const void *NotifyContext, const EFI_GUID *EventGroup, EFI_EVENT *Event);
} EFI_BOOT_SERVICES_64;

typedef struct {
    EFI_TABLE_HEADER                    Hdr;
    CHAR16                             *FirmwareVendor;
    uint32_t                            FirmwareRevision;
    uint32_t                            Pad;
    EFI_HANDLE                          ConsoleInHandle;
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL_64  *ConIn;
    EFI_HANDLE                          ConsoleOutHandle;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *ConOut;
    EFI_HANDLE                          StandardErrorHandle;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_64 *StdErr;
    EFI_RUNTIME_SERVICES_64            *RuntimeServices;
    EFI_BOOT_SERVICES_64               *BootServices;
    UINTN                               NumberOfTableEntries;
    EFI_CONFIGURATION_TABLE_64         *ConfigurationTable;
} EFI_SYSTEM_TABLE_64;

typedef struct {
    uint32_t                  Revision;
    uint32_t                  Pad0;
    EFI_HANDLE                ParentHandle;
    EFI_SYSTEM_TABLE_64      *SystemTable;
    EFI_HANDLE                DeviceHandle;
    EFI_DEVICE_PATH_PROTOCOL *FilePath;
    void                     *Reserved;
    uint32_t                  LoadOptionsSize;
    uint32_t                  Pad1;
    void                     *LoadOptions;
    void                     *ImageBase;
    uint64_t                  ImageSize;
    int                       ImageCodeType;
    int                       ImageDataType;
    EFI_STATUS              (*Unload)(EFI_HANDLE ImageHandle);
} EFI_LOADED_IMAGE_PROTOCOL_64;

typedef struct _EFI_BLOCK_IO_PROTOCOL_64 {
    uint64_t           Revision;
    EFI_BLOCK_IO_MEDIA *Media;
    EFI_STATUS (*Reset)(struct _EFI_BLOCK_IO_PROTOCOL_64 *This, BOOLEAN ExtendedVerification);
    EFI_STATUS (*ReadBlocks)(struct _EFI_BLOCK_IO_PROTOCOL_64 *This, uint32_t MediaId, EFI_LBA Lba, UINTN BufferSize, void *Buffer);
    EFI_STATUS (*WriteBlocks)(struct _EFI_BLOCK_IO_PROTOCOL_64 *This, uint32_t MediaId, EFI_LBA Lba, UINTN BufferSize, void *Buffer);
    EFI_STATUS (*FlushBlocks)(struct _EFI_BLOCK_IO_PROTOCOL_64 *This);
} EFI_BLOCK_IO_PROTOCOL_64;

typedef struct _EFI_DISK_IO_PROTOCOL_64 {
    uint64_t Revision;
    EFI_STATUS (*ReadDisk)(struct _EFI_DISK_IO_PROTOCOL_64 *This, uint32_t MediaId, uint64_t Offset, UINTN BufferSize, void *Buffer);
    EFI_STATUS (*WriteDisk)(struct _EFI_DISK_IO_PROTOCOL_64 *This, uint32_t MediaId, uint64_t Offset, UINTN BufferSize, void *Buffer);
} EFI_DISK_IO_PROTOCOL_64;

typedef struct _EFI_FILE_PROTOCOL_64 {
    uint64_t Revision;
    EFI_STATUS (*Open)(struct _EFI_FILE_PROTOCOL_64 *This, struct _EFI_FILE_PROTOCOL_64 **NewHandle, CHAR16 *FileName, uint64_t OpenMode, uint64_t Attributes);
    EFI_STATUS (*Close)(struct _EFI_FILE_PROTOCOL_64 *This);
    EFI_STATUS (*Delete)(struct _EFI_FILE_PROTOCOL_64 *This);
    EFI_STATUS (*Read)(struct _EFI_FILE_PROTOCOL_64 *This, UINTN *BufferSize, void *Buffer);
    EFI_STATUS (*Write)(struct _EFI_FILE_PROTOCOL_64 *This, UINTN *BufferSize, void *Buffer);
    EFI_STATUS (*GetPosition)(struct _EFI_FILE_PROTOCOL_64 *This, uint64_t *Position);
    EFI_STATUS (*SetPosition)(struct _EFI_FILE_PROTOCOL_64 *This, uint64_t Position);
    EFI_STATUS (*GetInfo)(struct _EFI_FILE_PROTOCOL_64 *This, EFI_GUID *InformationType, UINTN *BufferSize, void *Buffer);
    EFI_STATUS (*SetInfo)(struct _EFI_FILE_PROTOCOL_64 *This, EFI_GUID *InformationType, UINTN BufferSize, void *Buffer);
    EFI_STATUS (*Flush)(struct _EFI_FILE_PROTOCOL_64 *This);
} EFI_FILE_PROTOCOL_64;

typedef struct _EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_64 {
    uint64_t Revision;
    EFI_STATUS (*OpenVolume)(struct _EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_64 *This, EFI_FILE_PROTOCOL_64 **Root);
} EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_64;

typedef struct {
    uint32_t                              MaxMode;
    uint32_t                              Mode;
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *Info;
    UINTN                                 SizeOfInfo;
    EFI_PHYSICAL_ADDRESS                  FrameBufferBase;
    UINTN                                 FrameBufferSize;
} EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE_64;

typedef struct _EFI_GRAPHICS_OUTPUT_PROTOCOL_64 {
    EFI_STATUS (*QueryMode)(struct _EFI_GRAPHICS_OUTPUT_PROTOCOL_64 *This, uint32_t ModeNumber, UINTN *SizeOfInfo, EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **Info);
    EFI_STATUS (*SetMode)(struct _EFI_GRAPHICS_OUTPUT_PROTOCOL_64 *This, uint32_t ModeNumber);
    EFI_STATUS (*Blt)(struct _EFI_GRAPHICS_OUTPUT_PROTOCOL_64 *This, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *BltBuffer, int BltOperation, UINTN SourceX, UINTN SourceY, UINTN DestinationX, UINTN DestinationY, UINTN Width, UINTN Height, UINTN Delta);
    EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE_64 *Mode;
} EFI_GRAPHICS_OUTPUT_PROTOCOL_64;

#endif /* EFI64_TYPES_H */
