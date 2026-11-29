/* pe.h - Portable Executable (PE32+) on-disk structures.
 * Own definitions, independent from any Windows SDK header.
 * Layout follows the Microsoft PE/COFF specification. */
#ifndef WB_PE_H
#define WB_PE_H

#include <stdint.h>

#define PE_DOS_MAGIC        0x5A4D      /* "MZ" */
#define PE_NT_SIGNATURE     0x00004550  /* "PE\0\0" */
#define PE_OPT_MAGIC_PE32P  0x020B
#define PE_MACHINE_AMD64    0x8664

#define PE_FILE_RELOCS_STRIPPED 0x0001
#define PE_FILE_DLL             0x2000

#define PE_DIR_EXPORT    0
#define PE_DIR_IMPORT    1
#define PE_DIR_EXCEPTION 3
#define PE_DIR_BASERELOC 5
#define PE_DIR_TLS       9
#define PE_DIR_IAT       12
#define PE_NUM_DIRS      16

#define PE_SCN_CNT_UNINIT_DATA 0x00000080
#define PE_SCN_MEM_EXECUTE     0x20000000
#define PE_SCN_MEM_READ        0x40000000
#define PE_SCN_MEM_WRITE       0x80000000

#define PE_REL_BASED_ABSOLUTE 0
#define PE_REL_BASED_HIGHLOW  3
#define PE_REL_BASED_DIR64    10

#define PE_ORDINAL_FLAG64 0x8000000000000000ULL

#pragma pack(push, 1)

typedef struct {
    uint16_t e_magic;
    uint8_t  _pad[0x3A];
    int32_t  e_lfanew;          /* offset of NT headers */
} pe_dos_header;

typedef struct {
    uint16_t Machine;
    uint16_t NumberOfSections;
    uint32_t TimeDateStamp;
    uint32_t PointerToSymbolTable;
    uint32_t NumberOfSymbols;
    uint16_t SizeOfOptionalHeader;
    uint16_t Characteristics;
} pe_file_header;

typedef struct {
    uint32_t VirtualAddress;
    uint32_t Size;
} pe_data_dir;

typedef struct {
    uint16_t Magic;
    uint8_t  MajorLinkerVersion;
    uint8_t  MinorLinkerVersion;
    uint32_t SizeOfCode;
    uint32_t SizeOfInitializedData;
    uint32_t SizeOfUninitializedData;
    uint32_t AddressOfEntryPoint;
    uint32_t BaseOfCode;
    uint64_t ImageBase;
    uint32_t SectionAlignment;
    uint32_t FileAlignment;
    uint16_t MajorOperatingSystemVersion;
    uint16_t MinorOperatingSystemVersion;
    uint16_t MajorImageVersion;
    uint16_t MinorImageVersion;
    uint16_t MajorSubsystemVersion;
    uint16_t MinorSubsystemVersion;
    uint32_t Win32VersionValue;
    uint32_t SizeOfImage;
    uint32_t SizeOfHeaders;
    uint32_t CheckSum;
    uint16_t Subsystem;
    uint16_t DllCharacteristics;
    uint64_t SizeOfStackReserve;
    uint64_t SizeOfStackCommit;
    uint64_t SizeOfHeapReserve;
    uint64_t SizeOfHeapCommit;
    uint32_t LoaderFlags;
    uint32_t NumberOfRvaAndSizes;
    pe_data_dir DataDirectory[PE_NUM_DIRS];
} pe_optional_header64;

typedef struct {
    uint32_t Signature;
    pe_file_header FileHeader;
    pe_optional_header64 OptionalHeader;
} pe_nt_headers64;

typedef struct {
    char     Name[8];
    uint32_t VirtualSize;
    uint32_t VirtualAddress;
    uint32_t SizeOfRawData;
    uint32_t PointerToRawData;
    uint32_t PointerToRelocations;
    uint32_t PointerToLinenumbers;
    uint16_t NumberOfRelocations;
    uint16_t NumberOfLinenumbers;
    uint32_t Characteristics;
} pe_section_header;

typedef struct {
    uint32_t OriginalFirstThunk;  /* RVA of Import Lookup Table */
    uint32_t TimeDateStamp;
    uint32_t ForwarderChain;
    uint32_t Name;                /* RVA of DLL name */
    uint32_t FirstThunk;          /* RVA of Import Address Table */
} pe_import_descriptor;

typedef struct {
    uint32_t Characteristics;
    uint32_t TimeDateStamp;
    uint16_t MajorVersion;
    uint16_t MinorVersion;
    uint32_t Name;                /* RVA of DLL name */
    uint32_t Base;                /* first ordinal */
    uint32_t NumberOfFunctions;
    uint32_t NumberOfNames;
    uint32_t AddressOfFunctions;  /* RVA of uint32 RVAs, indexed by ordinal - Base */
    uint32_t AddressOfNames;      /* RVA of uint32 name RVAs, sorted */
    uint32_t AddressOfNameOrdinals; /* RVA of uint16 indexes into AddressOfFunctions */
} pe_export_directory;

typedef struct {
    uint64_t StartAddressOfRawData;   /* VAs (relocated) */
    uint64_t EndAddressOfRawData;
    uint64_t AddressOfIndex;          /* where the loader writes the TLS index */
    uint64_t AddressOfCallBacks;      /* NULL-terminated array of callbacks */
    uint32_t SizeOfZeroFill;
    uint32_t Characteristics;
} pe_tls_directory64;

typedef struct {
    uint32_t VirtualAddress;      /* page RVA */
    uint32_t SizeOfBlock;         /* including this header */
    /* followed by uint16_t entries: type << 12 | offset */
} pe_base_reloc;

#pragma pack(pop)

_Static_assert(sizeof(pe_dos_header) == 0x40, "DOS header size");
_Static_assert(sizeof(pe_optional_header64) == 240, "PE32+ optional header size");
_Static_assert(sizeof(pe_section_header) == 40, "section header size");

#endif
