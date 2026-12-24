/*
 * stormin.h - minimal Storport declarations for building emmc7.sys without the WDK.
 * Layouts follow the Windows 7 Storport ABI (storport.h / srb.h, WDK 7600),
 * for x64 and for x86 (x86: build with -mrtd, Storport's calls are stdcall).
 * Only what emmc7 needs is declared.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef STORMIN_H
#define STORMIN_H


typedef unsigned char       UCHAR, *PUCHAR, BOOLEAN, *PBOOLEAN;
typedef char                CHAR, CCHAR, *PCHAR;
typedef const char         *PCCHAR;
typedef unsigned short      USHORT, *PUSHORT;
typedef unsigned long       ULONG, *PULONG;      /* 32-bit on Windows */
typedef long                LONG;
#if defined(_WIN64)
typedef unsigned long long  ULONGLONG, ULONG_PTR;
#else
typedef unsigned long long  ULONGLONG;
typedef unsigned long       ULONG_PTR;
#endif
typedef long long           LONGLONG;
typedef void                VOID, *PVOID;

#define TRUE  1
#define FALSE 0
#define NULL  ((void *)0)
#define UNREFERENCED_PARAMETER(p) ((void)(p))

typedef union _LARGE_INTEGER {
    struct { ULONG LowPart; LONG HighPart; };
    LONGLONG QuadPart;
} LARGE_INTEGER, PHYSICAL_ADDRESS, STOR_PHYSICAL_ADDRESS, SCSI_PHYSICAL_ADDRESS;

typedef enum _INTERFACE_TYPE { Internal = 0, Isa, Eisa, MicroChannel, TurboChannel, PCIBus } INTERFACE_TYPE;
typedef enum _BUS_DATA_TYPE  { Cmos = 0, EisaConfiguration, Pos, CbusConfiguration, PCIConfiguration } BUS_DATA_TYPE;
typedef enum _KINTERRUPT_MODE { LevelSensitive, Latched } KINTERRUPT_MODE;
typedef enum _DMA_WIDTH { Width8Bits, Width16Bits, Width32Bits, MaximumDmaWidth } DMA_WIDTH;
typedef enum _DMA_SPEED { Compatible, TypeA, TypeB, TypeC, TypeF, MaximumDmaSpeed } DMA_SPEED;
typedef enum _STOR_SYNCHRONIZATION_MODEL { StorSynchronizeHalfDuplex, StorSynchronizeFullDuplex } STOR_SYNCHRONIZATION_MODEL;

typedef struct _ACCESS_RANGE {
    SCSI_PHYSICAL_ADDRESS RangeStart;
    ULONG   RangeLength;
    BOOLEAN RangeInMemory;
} ACCESS_RANGE, *PACCESS_RANGE;

typedef struct _PORT_CONFIGURATION_INFORMATION {
    ULONG Length;
    ULONG SystemIoBusNumber;
    INTERFACE_TYPE AdapterInterfaceType;
    ULONG BusInterruptLevel;
    ULONG BusInterruptVector;
    KINTERRUPT_MODE InterruptMode;
    ULONG MaximumTransferLength;
    ULONG NumberOfPhysicalBreaks;
    ULONG DmaChannel;
    ULONG DmaPort;
    DMA_WIDTH DmaWidth;
    DMA_SPEED DmaSpeed;
    ULONG AlignmentMask;
    ULONG NumberOfAccessRanges;
    ACCESS_RANGE (*AccessRanges)[];
    PVOID MiniportDumpData;
    UCHAR NumberOfBuses;
    CCHAR InitiatorBusId[8];
    BOOLEAN ScatterGather;
    BOOLEAN Master;
    BOOLEAN CachesData;
    BOOLEAN AdapterScansDown;
    BOOLEAN AtdiskPrimaryClaimed;
    BOOLEAN AtdiskSecondaryClaimed;
    BOOLEAN Dma32BitAddresses;
    BOOLEAN DemandMode;
    UCHAR   MapBuffers;
    BOOLEAN NeedPhysicalAddresses;
    BOOLEAN TaggedQueuing;
    BOOLEAN AutoRequestSense;
    BOOLEAN MultipleRequestPerLu;
    BOOLEAN ReceiveEvent;
    BOOLEAN RealModeInitialized;
    BOOLEAN BufferAccessScsiPortControlled;
    UCHAR   MaximumNumberOfTargets;
    UCHAR   ReservedUchars[2];
    ULONG SlotNumber;
    ULONG BusInterruptLevel2;
    ULONG BusInterruptVector2;
    KINTERRUPT_MODE InterruptMode2;
    ULONG DmaChannel2;
    ULONG DmaPort2;
    DMA_WIDTH DmaWidth2;
    DMA_SPEED DmaSpeed2;
    ULONG DeviceExtensionSize;
    ULONG SpecificLuExtensionSize;
    ULONG SrbExtensionSize;
    UCHAR   Dma64BitAddresses;
    BOOLEAN ResetTargetSupported;
    UCHAR   MaximumNumberOfLogicalUnits;
    BOOLEAN WmiDataProvider;
    STOR_SYNCHRONIZATION_MODEL SynchronizationModel;
    /* later fields not used */
} PORT_CONFIGURATION_INFORMATION, *PPORT_CONFIGURATION_INFORMATION;

typedef struct _SCSI_REQUEST_BLOCK {
    USHORT Length;
    UCHAR  Function;
    UCHAR  SrbStatus;
    UCHAR  ScsiStatus;
    UCHAR  PathId;
    UCHAR  TargetId;
    UCHAR  Lun;
    UCHAR  QueueTag;
    UCHAR  QueueAction;
    UCHAR  CdbLength;
    UCHAR  SenseInfoBufferLength;
    ULONG  SrbFlags;
    ULONG  DataTransferLength;
    ULONG  TimeOutValue;
    PVOID  DataBuffer;
    PVOID  SenseInfoBuffer;
    struct _SCSI_REQUEST_BLOCK *NextSrb;
    PVOID  OriginalRequest;
    PVOID  SrbExtension;
    ULONG  InternalStatus;
#if defined(_WIN64)
    ULONG  Reserved;          /* _WIN64 only */
#endif
    UCHAR  Cdb[16];
} SCSI_REQUEST_BLOCK, *PSCSI_REQUEST_BLOCK;

typedef struct _STOR_SCATTER_GATHER_ELEMENT {
    STOR_PHYSICAL_ADDRESS PhysicalAddress;
    ULONG     Length;
    ULONG_PTR Reserved;
} STOR_SCATTER_GATHER_ELEMENT;

typedef struct _STOR_SCATTER_GATHER_LIST {
    ULONG     NumberOfElements;
    ULONG_PTR Reserved;
    STOR_SCATTER_GATHER_ELEMENT List[1];
} STOR_SCATTER_GATHER_LIST, *PSTOR_SCATTER_GATHER_LIST;

typedef enum _SCSI_ADAPTER_CONTROL_TYPE {
    ScsiQuerySupportedControlTypes = 0, ScsiStopAdapter, ScsiRestartAdapter,
    ScsiSetBootConfig, ScsiSetRunningConfig, ScsiAdapterControlMax
} SCSI_ADAPTER_CONTROL_TYPE;

typedef enum _SCSI_ADAPTER_CONTROL_STATUS {
    ScsiAdapterControlSuccess = 0, ScsiAdapterControlUnsuccessful
} SCSI_ADAPTER_CONTROL_STATUS;

typedef struct _SCSI_SUPPORTED_CONTROL_TYPE_LIST {
    ULONG   MaxControlType;
    BOOLEAN SupportedTypeList[1];
} SCSI_SUPPORTED_CONTROL_TYPE_LIST, *PSCSI_SUPPORTED_CONTROL_TYPE_LIST;

typedef BOOLEAN (*PHW_INITIALIZE)(PVOID);
typedef BOOLEAN (*PHW_STARTIO)(PVOID, PSCSI_REQUEST_BLOCK);
typedef BOOLEAN (*PHW_INTERRUPT)(PVOID);
typedef ULONG   (*PHW_FIND_ADAPTER)(PVOID, PVOID, PVOID, PCHAR, PPORT_CONFIGURATION_INFORMATION, PBOOLEAN);
typedef BOOLEAN (*PHW_RESET_BUS)(PVOID, ULONG);
typedef SCSI_ADAPTER_CONTROL_STATUS (*PHW_ADAPTER_CONTROL)(PVOID, SCSI_ADAPTER_CONTROL_TYPE, PVOID);
typedef BOOLEAN (*PHW_BUILDIO)(PVOID, PSCSI_REQUEST_BLOCK);

typedef struct _HW_INITIALIZATION_DATA {
    ULONG HwInitializationDataSize;
    INTERFACE_TYPE AdapterInterfaceType;
    PHW_INITIALIZE   HwInitialize;
    PHW_STARTIO      HwStartIo;
    PHW_INTERRUPT    HwInterrupt;
    PHW_FIND_ADAPTER HwFindAdapter;
    PHW_RESET_BUS    HwResetBus;
    PVOID            HwDmaStarted;
    PVOID            HwAdapterState;
    ULONG DeviceExtensionSize;
    ULONG SpecificLuExtensionSize;
    ULONG SrbExtensionSize;
    ULONG NumberOfAccessRanges;
    PVOID Reserved;
    UCHAR   MapBuffers;
    BOOLEAN NeedPhysicalAddresses;
    BOOLEAN TaggedQueuing;
    BOOLEAN AutoRequestSense;
    BOOLEAN MultipleRequestPerLu;
    BOOLEAN ReceiveEvent;
    USHORT  VendorIdLength;
    PVOID   VendorId;
    USHORT  ReservedUshort;
    USHORT  DeviceIdLength;
    PVOID   DeviceId;
    PHW_ADAPTER_CONTROL HwAdapterControl;
    PHW_BUILDIO         HwBuildIo;
} HW_INITIALIZATION_DATA, *PHW_INITIALIZATION_DATA;

/* Compile-time layout checks against the known Win7 ABI */
#define STORMIN_ASSERT(name, cond) typedef char stormin_assert_##name[(cond) ? 1 : -1]
#if defined(_WIN64)
STORMIN_ASSERT(srb_size,   sizeof(SCSI_REQUEST_BLOCK) == 0x58);
STORMIN_ASSERT(srb_cdb,    __builtin_offsetof(SCSI_REQUEST_BLOCK, Cdb) == 0x48);
STORMIN_ASSERT(hwinit,     sizeof(HW_INITIALIZATION_DATA) == 0x88);
STORMIN_ASSERT(ar_size,    sizeof(ACCESS_RANGE) == 0x10);
STORMIN_ASSERT(pci_ranges, __builtin_offsetof(PORT_CONFIGURATION_INFORMATION, AccessRanges) == 0x38);
STORMIN_ASSERT(pci_slot,   __builtin_offsetof(PORT_CONFIGURATION_INFORMATION, SlotNumber) == 0x64);
STORMIN_ASSERT(sg_list,    __builtin_offsetof(STOR_SCATTER_GATHER_LIST, List) == 0x10);
#else
STORMIN_ASSERT(srb_size,   sizeof(SCSI_REQUEST_BLOCK) == 0x40);
STORMIN_ASSERT(srb_cdb,    __builtin_offsetof(SCSI_REQUEST_BLOCK, Cdb) == 0x30);
STORMIN_ASSERT(hwinit,     sizeof(HW_INITIALIZATION_DATA) == 0x54);
STORMIN_ASSERT(ar_size,    sizeof(ACCESS_RANGE) == 0x10);
STORMIN_ASSERT(pci_ranges, __builtin_offsetof(PORT_CONFIGURATION_INFORMATION, AccessRanges) == 0x38);
STORMIN_ASSERT(pci_slot,   __builtin_offsetof(PORT_CONFIGURATION_INFORMATION, SlotNumber) == 0x5C);
STORMIN_ASSERT(sg_list,    __builtin_offsetof(STOR_SCATTER_GATHER_LIST, List) == 0x08);
STORMIN_ASSERT(sg_elem,    sizeof(STOR_SCATTER_GATHER_ELEMENT) == 0x10);
#endif

/* SRB functions / status */
#define SRB_FUNCTION_EXECUTE_SCSI        0x00
#define SRB_FUNCTION_SHUTDOWN            0x07
#define SRB_FUNCTION_FLUSH               0x08
#define SRB_FUNCTION_RESET_BUS           0x12
#define SRB_FUNCTION_RESET_DEVICE        0x13
#define SRB_FUNCTION_RESET_LOGICAL_UNIT  0x20
#define SRB_FUNCTION_POWER               0x24
#define SRB_FUNCTION_PNP                 0x25

#define SRB_STATUS_PENDING               0x00
#define SRB_STATUS_SUCCESS               0x01
#define SRB_STATUS_ERROR                 0x04
#define SRB_STATUS_BUSY                  0x05
#define SRB_STATUS_INVALID_REQUEST       0x06
#define SRB_STATUS_NO_DEVICE             0x08
#define SRB_STATUS_BUS_RESET             0x0E
#define SRB_STATUS_AUTOSENSE_VALID       0x80

#define SP_RETURN_NOT_FOUND  0
#define SP_RETURN_FOUND      1
#define SP_RETURN_ERROR      2
#define SP_UNTAGGED          ((UCHAR)~0)

#define STOR_MAP_NON_READ_WRITE_BUFFERS  2
#define RequestComplete                  0

/* storport.sys exports */
#define STORAPI __declspec(dllimport)
STORAPI ULONG  StorPortInitialize(PVOID, PVOID, PHW_INITIALIZATION_DATA, PVOID);
STORAPI PVOID  StorPortGetDeviceBase(PVOID, INTERFACE_TYPE, ULONG, STOR_PHYSICAL_ADDRESS, ULONG, BOOLEAN);
STORAPI PVOID  StorPortGetUncachedExtension(PVOID, PPORT_CONFIGURATION_INFORMATION, ULONG);
STORAPI STOR_PHYSICAL_ADDRESS StorPortGetPhysicalAddress(PVOID, PSCSI_REQUEST_BLOCK, PVOID, PULONG);
STORAPI PSTOR_SCATTER_GATHER_LIST StorPortGetScatterGatherList(PVOID, PSCSI_REQUEST_BLOCK);
STORAPI ULONG  StorPortGetBusData(PVOID, ULONG, ULONG, ULONG, PVOID, ULONG);
STORAPI ULONG  StorPortSetBusDataByOffset(PVOID, ULONG, ULONG, ULONG, PVOID, ULONG, ULONG);
STORAPI VOID   StorPortStallExecution(ULONG);
STORAPI VOID   StorPortNotification(ULONG, PVOID, ...);
STORAPI VOID   StorPortCompleteRequest(PVOID, UCHAR, UCHAR, UCHAR, UCHAR);
STORAPI VOID   StorPortDebugPrint(ULONG, PCCHAR, ...);
STORAPI BOOLEAN StorPortBusy(PVOID, ULONG);

#endif
