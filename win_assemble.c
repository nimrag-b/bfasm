#include <assert.h>
#include <memory.h>
#include <stdio.h>
#include <time.h>
#include <windows.h>

#include "assemble.h"

DWORD FileAlignment = 0x200;
DWORD SectionAlignment = 0x1000;

#define DEFAULT_CODE_SIZE 512
typedef struct _dyn_buffer {
    char* data;
    size_t size;
    size_t cap;
} dyn_buffer;

#define NEW_DYN {NULL, 0, 0}

#define DYN_MALLOC_IF_EMPTY(dyn)       \
    if (dyn->data == NULL) {           \
        dyn->cap = DEFAULT_CODE_SIZE;  \
        dyn->data = malloc(dyn->cap);  \
        /*todo handle malloc failure*/ \
    }

dyn_buffer code_section = NEW_DYN;

dyn_buffer* code_section_ptr = &code_section;

import_table* gimport_table = NULL;
size_t gimport_table_size = 0;
size_t gimport_table_cap = 0;

enum ERR_MODULE {
    ERR_MODULE_NONE = 0,
    ERR_MODULE_LINKER
};

void err_exit(enum ERR_MODULE module, char* error_fmt, ...) {
    HANDLE hConsole;

    hConsole = GetStdHandle(STD_OUTPUT_HANDLE);

    CONSOLE_SCREEN_BUFFER_INFO consoleBuffer;
    GetConsoleScreenBufferInfo(hConsole, &consoleBuffer);

    SetConsoleTextAttribute(hConsole,
                            FOREGROUND_RED | (consoleBuffer.wAttributes & 0xFF00));

    char* modulestr = NULL;

    switch (module) {
        case ERR_MODULE_LINKER:
            modulestr = "linker:";
            break;
        default:
            modulestr = "";
            break;
    }

    va_list args;
    va_start(args, error_fmt);
    printf("err:%s", modulestr);
    vprintf(error_fmt, args);
    va_end(args);

    // cleanup text colours
    SetConsoleTextAttribute(hConsole, consoleBuffer.wAttributes);

    exit(EXIT_FAILURE);
}

void add_import_table_entry(char* name, size_t loc, int offset) {
    if (gimport_table == NULL) {
        gimport_table_cap = 8;
        gimport_table = malloc(sizeof(import_table) * gimport_table_cap);
        gimport_table_size = 0;
    }

    if (gimport_table_size >= gimport_table_cap) {
        gimport_table_cap *= 2;
        gimport_table =
            realloc(gimport_table, sizeof(import_table) * gimport_table_cap);
    }

    import_table* import = &gimport_table[gimport_table_size++];
    import->loc = loc;
    import->offset = offset;
    import->name = _strdup(name);
}

void* dyn_get(dyn_buffer* buf, size_t idx) { return &buf->data[idx]; }

size_t dyn_size(dyn_buffer* buf) { return buf->size; }

void dyn_delete(dyn_buffer* buf) {
    if (buf->data) {
        free(buf->data);
    }
    buf->cap = 0;
    buf->size = 0;
    buf->data = NULL;
}

size_t dyn_fill_to_location(dyn_buffer* buf, int ch, size_t location) {
    DYN_MALLOC_IF_EMPTY(buf)

    if (location == buf->size) {
        return 0;
    }

    if (location <= buf->size) {
        err_exit(ERR_MODULE_LINKER, "Cannot fill to %zu - %zu bytes over.\n",
                 location, location - buf->size);
    }
    while (buf->cap < location) {
        buf->cap *= 2;
        buf->data = realloc(buf->data, buf->cap);
    }
    size_t count = location - buf->size;
    memset(&buf->data[buf->size], ch, count);

    // printf("Filled to %zu - %zu bytes.\n",location, location - buf->size);

    buf->size = location;

    return count;
}

void dyn_write_amount(dyn_buffer* buf, int ch, size_t count) {
    DYN_MALLOC_IF_EMPTY(buf)

    while (buf->cap < buf->size + count) {
        buf->cap *= 2;
        buf->data = realloc(buf->data, buf->cap);
    }
    memset(&buf->data[buf->size], ch, count);

    buf->size = buf->size + count;

    // printf("Written to %zu - %zu bytes.\n",buf->size, count);

    return;
}

size_t dyn_alloc_space(dyn_buffer* buf, size_t size) {
    DYN_MALLOC_IF_EMPTY(buf)

    size_t ptr = buf->size;

    dyn_write_amount(buf, 0, size);

    return ptr;
}

void dyn_write_byte(dyn_buffer* buf, int byte) {
    DYN_MALLOC_IF_EMPTY(buf)

    if (buf->size >= buf->cap) {
        buf->cap *= 2;
        buf->data = realloc(buf->data, buf->size);
        // todo handle realloc failure
    }
    buf->data[buf->size++] = byte;
}

void dyn_write(dyn_buffer* buf, void* array, size_t sizeInBytes) {
    DYN_MALLOC_IF_EMPTY(buf)

    while (buf->cap < buf->size + sizeInBytes) {
        buf->cap *= 2;
        buf->data = realloc(buf->data, buf->cap);
    }
    memcpy(&buf->data[buf->size], array, sizeInBytes);
    buf->size += sizeInBytes;
    // printf("Written %zu bytes.\n", sizeInBytes);
}

size_t round_up_to(size_t value, size_t target) {
    size_t c = (value / target);
    if (value % target) {  // zero if fits exactly
        c += 1;
    }

    return c * target;
}

void write_import_name(dyn_buffer* outbuf, char* name, WORD hint) {
    size_t len = strlen(name) + 1;
    IMAGE_IMPORT_BY_NAME* putchar_import = dyn_get(
        outbuf, dyn_alloc_space(outbuf, sizeof(IMAGE_IMPORT_BY_NAME) + len));
    memcpy(putchar_import->Name, name, len);
    putchar_import->Hint = hint;
}

typedef struct {
    char* name;
    WORD hint;
} dll_func_name;

typedef struct {
    char* name;
    dll_func_name* functions;
    size_t functions_size;
    size_t functions_cap;
} dll_import_table_entry;

typedef struct {
    dll_import_table_entry* entries;
    size_t entries_size;
} dll_import_table;

size_t make_rva(dyn_buffer* outbuf, size_t section_header_ptr,
                size_t file_offset) {
    IMAGE_SECTION_HEADER* section_header = dyn_get(outbuf, section_header_ptr);
    return file_offset - section_header->PointerToRawData +
           section_header->VirtualAddress;
}

size_t rva_to_real(dyn_buffer* outbuf, size_t section_header_ptr, size_t rva) {
    IMAGE_SECTION_HEADER* section_header = dyn_get(outbuf, section_header_ptr);
    return rva - section_header->VirtualAddress +
           section_header->PointerToRawData;
}

void dll_import_table_init(dll_import_table* table) {
    table->entries = malloc(1);
    table->entries_size = 0;
}

void dll_import_entry_add(dll_import_table_entry* entry, char* func,
                          WORD hint) {
    if (entry->functions_size >= entry->functions_cap) {
        entry->functions_cap *= 2;
        entry->functions =
            realloc(entry->functions, sizeof(dll_func_name) * entry->functions_cap);
    }

    dll_func_name* funcname = &entry->functions[entry->functions_size++];
    funcname->name = _strdup(func);
    funcname->hint = hint;
}

dll_import_table_entry* dll_import_table_get_or_add_dll(dll_import_table* table,
                                                        char* dll) {
    dll_import_table_entry* entry = NULL;
    for (size_t i = 0; i < table->entries_size; i++) {
        if (strcmp(table->entries[i].name, dll) == 0) {
            entry = &table->entries[i];
        }
    }
    if (entry == NULL) {
        table->entries_size++;
        table->entries = realloc(
            table->entries, sizeof(dll_import_table_entry) * table->entries_size);
        entry = &table->entries[table->entries_size - 1];

        entry->functions_cap = 2;
        entry->functions_size = 0;
        entry->functions = malloc(sizeof(dll_func_name) * entry->functions_cap);
        entry->name = _strdup(dll);
    }

    return entry;
}

void dll_import_table_add(dll_import_table* table, char* dll, char* func,
                          WORD hint) {
    dll_import_table_entry* entry = dll_import_table_get_or_add_dll(table, dll);

    dll_import_entry_add(entry, func, hint);
}

void dll_import_table_delete(dll_import_table* table) {
    for (size_t i = 0; i < table->entries_size; i++) {
        for (size_t j = 0; j < table->entries[i].functions_size; j++) {
            free(table->entries[i].functions[j].name);
        }

        free(table->entries[i].name);
    }

    free(table->entries);
}

size_t write_dll_import_table(dyn_buffer* outbuf, dll_import_table* table,
                              DWORD VirtualAddressBase) {
    size_t idata_ptr = dyn_alloc_space(
        outbuf, sizeof(IMAGE_IMPORT_DESCRIPTOR) * (table->entries_size + 1));

    for (size_t i = 0; i < table->entries_size; i++) {
        char* libname = table->entries[i].name;
        size_t libname_ptr = dyn_size(outbuf);
        dyn_write(outbuf, libname, strlen(libname) + 1);

        size_t ilt_size = table->entries[i].functions_size;
        DWORD ilt_ptr =
            (DWORD)dyn_alloc_space(outbuf, sizeof(uint64_t) * (ilt_size + 1));
        DWORD iat_ptr =
            (DWORD)dyn_alloc_space(outbuf, sizeof(uint64_t) * (ilt_size + 1));

        for (size_t j = 0; j < ilt_size; j++) {
            size_t import_table = dyn_size(outbuf);
            dll_func_name* name = &table->entries[i].functions[j];

            write_import_name(outbuf, name->name, name->hint);

            uint64_t* ilt = dyn_get(outbuf, ilt_ptr);
            ilt[j] = (VirtualAddressBase + (import_table - idata_ptr)) & 0x7FFFFFFF;
        }

        // copy ilt to iat

        memcpy(dyn_get(outbuf, iat_ptr), dyn_get(outbuf, ilt_ptr),
               sizeof(uint64_t) * ilt_size);

        /*
        uint64_t* iat = dyn_get(outbuf,iat_ptr);
        for (size_t k = 0; k < gimport_table_size; k++)
        {
            for (size_t j = 0; j < ilt_size; j++)
            {
                dll_func_name* name = &table->entries[i].functions[j];
                if(strcmp(gimport_table[k].name, name->name) == 0){
                    uint32_t* s = dyn_get(SEC_CODE, gimport_table[k].loc);
                    *s = iat[k];
                }
            }

        }
        */

        IMAGE_IMPORT_DESCRIPTOR* idata_desc = dyn_get(outbuf, idata_ptr);
        idata_desc = &idata_desc[i];

        idata_desc->OriginalFirstThunk =
            VirtualAddressBase + (DWORD)(ilt_ptr - idata_ptr);
        idata_desc->FirstThunk = VirtualAddressBase + (DWORD)(iat_ptr - idata_ptr);
        idata_desc->TimeDateStamp = 0;  // not bound
        idata_desc->ForwarderChain = 0;
        idata_desc->Name = VirtualAddressBase + (DWORD)(libname_ptr - idata_ptr);
    }

    return idata_ptr;
}

void resolve_imports(dyn_buffer* outbuf, size_t code_section_header_ptr,
                     size_t idata_section_header_ptr) {
    IMAGE_SECTION_HEADER* code_section_header =
        dyn_get(outbuf, code_section_header_ptr);
    IMAGE_SECTION_HEADER* idata_section_header =
        dyn_get(outbuf, idata_section_header_ptr);

    IMAGE_IMPORT_DESCRIPTOR* descriptor =
        dyn_get(outbuf, idata_section_header->PointerToRawData);

    // size_t VirtualAddressBase = idata_section_header->VirtualAddress;

    while (descriptor->Name != 0) {
        // VirtualAddressBase + (libname_ptr - idata_ptr);
        // char* name = dyn_get(outbuf, rva_to_real(outbuf,idata_section_header_ptr,
        // descriptor->Name));
        char* name = dyn_get(outbuf, rva_to_real(outbuf, idata_section_header_ptr,
                                                 descriptor->Name));

        uint64_t* iat = dyn_get(
            outbuf,
            rva_to_real(outbuf, idata_section_header_ptr, descriptor->FirstThunk));

        puts(name);
        size_t i = 0;
        while (iat[i]) {
            IMAGE_IMPORT_BY_NAME* func = dyn_get(
                outbuf, rva_to_real(outbuf, idata_section_header_ptr, iat[i]));
            puts(func->Name);

            for (size_t k = 0; k < gimport_table_size; k++) {
                if (gimport_table[k].name == NULL) continue;
                if (strcmp(gimport_table[k].name, func->Name) == 0) {
                    int64_t text_rva =
                        (int64_t)make_rva(outbuf, code_section_header_ptr,
                                          gimport_table[k].loc + gimport_table[k].offset +
                                              code_section_header->PointerToRawData);

                    // printf("rva: %zu %d\n",gimport_table[k].loc +
                    // gimport_table[k].offset + code_section_header->PointerToRawData,
                    // text_rva);

                    int64_t func_rva =
                        (int64_t)(descriptor->FirstThunk + i * sizeof(uint64_t));

                    int64_t offset = (int64_t)(func_rva - text_rva);

                    if (offset > INT32_MAX || offset < INT32_MIN) {
                        err_exit(ERR_MODULE_LINKER, "offset out of bounds (%d)", offset);
                    }

                    int32_t* target =
                        dyn_get(outbuf, gimport_table[k].loc +
                                            code_section_header->PointerToRawData);
                    target[0] = (int32_t)offset;

                    free(gimport_table[k].name);
                    gimport_table[k].name = NULL;
                    gimport_table[k].loc = 0;
                }
            }

            i++;
        }

        descriptor++;
    }
}

DWORD write_code_section(dyn_buffer* outbuf, size_t code_section_header_ptr,
                         size_t nt_headers_ptr, DWORD VirtualAddressBase) {
    size_t code_ptr = round_up_to(dyn_size(outbuf), FileAlignment);
    size_t aligned_code_size = round_up_to(dyn_size(SEC_CODE), FileAlignment);

    dyn_fill_to_location(outbuf, 0, code_ptr);

    dyn_write(outbuf, code_section.data, code_section.size);
    dyn_write_amount(outbuf, 0,
                     aligned_code_size - dyn_size(SEC_CODE));  // pad to alignment

    IMAGE_SECTION_HEADER* code_section_header =
        dyn_get(outbuf, code_section_header_ptr);
    code_section_header->Name[0] = '.';
    code_section_header->Name[1] = 't';
    code_section_header->Name[2] = 'e';
    code_section_header->Name[3] = 'x';
    code_section_header->Name[4] = 't';

    code_section_header->Misc.VirtualSize = (DWORD)dyn_size(SEC_CODE);
    code_section_header->VirtualAddress = VirtualAddressBase;
    code_section_header->SizeOfRawData = (DWORD)aligned_code_size;
    code_section_header->PointerToRawData = (DWORD)code_ptr;

    code_section_header->Characteristics =
        IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_CNT_CODE;

    IMAGE_NT_HEADERS64* nt_headers =
        dyn_get(outbuf, nt_headers_ptr);  // re-get incase of realloc
    nt_headers->FileHeader.NumberOfSections += 1;
    nt_headers->OptionalHeader.SizeOfCode =
        (DWORD)dyn_size(SEC_CODE);  //.text section
    nt_headers->OptionalHeader.BaseOfCode = code_section_header->VirtualAddress;
    nt_headers->OptionalHeader.AddressOfEntryPoint =
        code_section_header->VirtualAddress;

    return VirtualAddressBase +
           (DWORD)round_up_to(code_section_header->Misc.VirtualSize,
                              SectionAlignment);
}

DWORD write_bss_section(dyn_buffer* outbuf, size_t bss_section_header_ptr,
                        size_t nt_headers_ptr, DWORD VirtualAddressBase,
                        DWORD sizeInBytes) {
    IMAGE_SECTION_HEADER* bss_section_header =
        dyn_get(outbuf, bss_section_header_ptr);
    bss_section_header->Name[0] = '.';
    bss_section_header->Name[1] = 'b';
    bss_section_header->Name[2] = 's';
    bss_section_header->Name[3] = 's';

    bss_section_header->Misc.VirtualSize = sizeInBytes;  // TODOTODO
    bss_section_header->VirtualAddress = VirtualAddressBase;
    bss_section_header->SizeOfRawData = 0;     // TODOTODO
    bss_section_header->PointerToRawData = 0;  // TODOTODO

    bss_section_header->Characteristics = IMAGE_SCN_CNT_UNINITIALIZED_DATA |
                                          IMAGE_SCN_MEM_READ |
                                          IMAGE_SCN_MEM_WRITE;

    IMAGE_NT_HEADERS64* nt_headers =
        dyn_get(outbuf, nt_headers_ptr);  // re-get incase of realloc
    nt_headers->FileHeader.NumberOfSections += 1;
    nt_headers->OptionalHeader.SizeOfUninitializedData =
        sizeInBytes;  // TODOTODO //.bss section

    return VirtualAddressBase +
           (DWORD)round_up_to(bss_section_header->Misc.VirtualSize,
                              SectionAlignment);
}

DWORD write_idata_section(dyn_buffer* outbuf, size_t idata_section_header_ptr,
                          size_t nt_headers_ptr, DWORD VirtualAddressBase,
                          dll_import_table* dll_table) {
    size_t idata_ptr =
        write_dll_import_table(outbuf, dll_table, VirtualAddressBase);

    IMAGE_SECTION_HEADER* idata_section_header =
        dyn_get(outbuf, idata_section_header_ptr);
    idata_section_header->Name[0] = '.';
    idata_section_header->Name[1] = 'i';
    idata_section_header->Name[2] = 'd';
    idata_section_header->Name[3] = 'a';
    idata_section_header->Name[4] = 't';
    idata_section_header->Name[5] = 'a';

    idata_section_header->Misc.VirtualSize =
        (DWORD)(dyn_size(outbuf) - idata_ptr);
    idata_section_header->VirtualAddress = VirtualAddressBase;

    IMAGE_NT_HEADERS64* nt_headers =
        dyn_get(outbuf, nt_headers_ptr);  // re-get incase of realloc
    nt_headers->FileHeader.NumberOfSections += 1;
    nt_headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT]
        .VirtualAddress = idata_section_header->VirtualAddress;
    nt_headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].Size =
        idata_section_header->Misc.VirtualSize;

    idata_section_header->SizeOfRawData =
        (DWORD)round_up_to(idata_section_header->Misc.VirtualSize, FileAlignment);
    idata_section_header->PointerToRawData = (DWORD)idata_ptr;

    idata_section_header->Characteristics =
        IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE | IMAGE_SCN_CNT_INITIALIZED_DATA;

    // pad to alignment
    dyn_fill_to_location(outbuf, 0,
                         round_up_to(idata_section_header->PointerToRawData +
                                         idata_section_header->SizeOfRawData,
                                     FileAlignment));

    return (DWORD)(VirtualAddressBase +
                   round_up_to(idata_section_header->Misc.VirtualSize,
                               SectionAlignment));
}

void write_headers(dyn_buffer* outbuf, char* dos_stub, size_t dos_stub_size,
                   size_t* dos_header_ptr, size_t* nt_headers_ptr) {
    *dos_header_ptr = dyn_alloc_space(outbuf, sizeof(IMAGE_DOS_HEADER));
    dyn_write(outbuf, dos_stub, dos_stub_size);
    *nt_headers_ptr = dyn_alloc_space(outbuf, sizeof(IMAGE_NT_HEADERS64));

    IMAGE_DOS_HEADER* dos_header = dyn_get(outbuf, *dos_header_ptr);
    dos_header->e_magic = IMAGE_DOS_SIGNATURE;
    dos_header->e_lfanew = (DWORD)(sizeof(IMAGE_DOS_HEADER) + dos_stub_size);

    IMAGE_NT_HEADERS64* nt_headers = dyn_get(outbuf, *nt_headers_ptr);
    nt_headers->Signature = IMAGE_NT_SIGNATURE;

    nt_headers->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt_headers->FileHeader.NumberOfSections = 0;  // TODOTODO
    nt_headers->FileHeader.SizeOfOptionalHeader =
        (WORD)sizeof(nt_headers->OptionalHeader);
    nt_headers->FileHeader.PointerToSymbolTable = 0;  // TODOTODO
    nt_headers->FileHeader.NumberOfSymbols = 0;       // TODOTODO
    nt_headers->FileHeader.Characteristics =
        IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_LARGE_ADDRESS_AWARE;
    nt_headers->FileHeader.TimeDateStamp = (DWORD)time(NULL);

    nt_headers->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt_headers->OptionalHeader.MajorLinkerVersion = 1;
    nt_headers->OptionalHeader.MinorLinkerVersion = 0;
    nt_headers->OptionalHeader.SizeOfCode = 0;  //.text section
    nt_headers->OptionalHeader.SizeOfInitializedData =
        0;                                                   // TODOTODO  //.data section
    nt_headers->OptionalHeader.SizeOfUninitializedData = 0;  //.bss section
    nt_headers->OptionalHeader.BaseOfCode = 0;
    nt_headers->OptionalHeader.AddressOfEntryPoint =
        0;  // sizeof(IMAGE_DOS_HEADER) + sizeof(dos_stub) +
            // sizeof(IMAGE_NT_HEADERS64); //TODOTODO

    nt_headers->OptionalHeader.ImageBase = 0x140000000;
    nt_headers->OptionalHeader.SectionAlignment = SectionAlignment;
    nt_headers->OptionalHeader.FileAlignment = FileAlignment;
    nt_headers->OptionalHeader.MajorOperatingSystemVersion = 6;
    nt_headers->OptionalHeader.MinorOperatingSystemVersion = 0;
    nt_headers->OptionalHeader.MajorImageVersion = 0;
    nt_headers->OptionalHeader.MinorImageVersion = 0;
    nt_headers->OptionalHeader.MajorSubsystemVersion = 6;
    nt_headers->OptionalHeader.MinorSubsystemVersion = 0;
    nt_headers->OptionalHeader.Win32VersionValue = 0;
    nt_headers->OptionalHeader.SizeOfImage = 0;  // set later

    nt_headers->OptionalHeader.SizeOfHeaders = (DWORD)round_up_to(
        sizeof(IMAGE_DOS_HEADER) + dos_stub_size + sizeof(IMAGE_NT_HEADERS64) +
            (sizeof(IMAGE_SECTION_HEADER) *
             nt_headers->FileHeader.NumberOfSections),
        FileAlignment);
    nt_headers->OptionalHeader.CheckSum = 0;  // TODOTODO
    nt_headers->OptionalHeader.Subsystem = IMAGE_SUBSYSTEM_WINDOWS_CUI;
    nt_headers->OptionalHeader.DllCharacteristics =
        IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE |
        IMAGE_DLLCHARACTERISTICS_NX_COMPAT |
        IMAGE_DLLCHARACTERISTICS_TERMINAL_SERVER_AWARE;
    nt_headers->OptionalHeader.SizeOfStackReserve = 0x100000;
    nt_headers->OptionalHeader.SizeOfStackCommit = 0x1000;
    nt_headers->OptionalHeader.SizeOfHeapReserve = 0x100000;
    nt_headers->OptionalHeader.SizeOfHeapCommit = 0x1000;
    nt_headers->OptionalHeader.LoaderFlags = 0;
    nt_headers->OptionalHeader.NumberOfRvaAndSizes = 10;

    // nt_headers->OptionalHeader.DataDirectory; //TODOTODO
}

HMODULE load_lib_raw(char* dll) {
    HMODULE lib = LoadLibraryEx(dll, NULL, DONT_RESOLVE_DLL_REFERENCES);
    return lib;
}

void unload_lib(HMODULE lib) { FreeLibrary(lib); }

int get_lib_func_name(HMODULE lib, char* name, WORD* hint) {
    assert(((PIMAGE_DOS_HEADER)lib)->e_magic == IMAGE_DOS_SIGNATURE);
    PIMAGE_NT_HEADERS header =
        (PIMAGE_NT_HEADERS)((BYTE*)lib + ((PIMAGE_DOS_HEADER)lib)->e_lfanew);
    assert(header->Signature == IMAGE_NT_SIGNATURE);
    assert(header->OptionalHeader.NumberOfRvaAndSizes > 0);
    PIMAGE_EXPORT_DIRECTORY exports =
        (PIMAGE_EXPORT_DIRECTORY)((BYTE*)lib +
                                  header->OptionalHeader
                                      .DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT]
                                      .VirtualAddress);
    assert(exports->AddressOfNames != 0);
    int* names = (int*)((char*)lib + exports->AddressOfNames);

    // printf("Exported %d names:\n", exports->NumberOfNames);
    for (WORD i = 0; i < (WORD)exports->NumberOfNames; i++) {
        if (strcmp((char*)lib + names[i], name) == 0) {
            *hint = i + 1;  // 1 based index
            return 1;
        }
        // printf("Export: (%X) %s\n", i, (BYTE *)lib + names[i]);
    }
    return 0;
}

import_table* thunks = NULL;
size_t thunks_size = 0;
size_t thunks_cap = 0;

void call_dll_func(char* funcname) {
    dyn_write_byte(SEC_CODE, 0xE8);
    // add_import_table_entry("putchar",dyn_size(SEC_CODE));
    if (thunks == NULL) {
        thunks_cap = 8;
        thunks_size = 0;
        thunks = malloc(sizeof(import_table) * thunks_cap);
    }

    if (thunks_size >= thunks_cap) {
        thunks_cap *= 2;
        thunks = realloc(thunks, sizeof(import_table) * thunks_cap);
    }

    import_table* table = &thunks[thunks_size++];
    table->name = _strdup(funcname);
    table->loc = dyn_size(SEC_CODE);
    table->offset = -4;

    dyn_write_amount(SEC_CODE, 0xFF, 4);
}

size_t make_thunk(char* funcname) {
    size_t callsite = dyn_size(SEC_CODE);

    dyn_write_byte(SEC_CODE, 0xFF);  // JMP
    dyn_write_byte(SEC_CODE, 0x25);  // disp32
    add_import_table_entry(funcname, dyn_size(SEC_CODE), 4);
    dyn_write_amount(SEC_CODE, 0xFF, 4);

    for (size_t i = 0; i < thunks_size; i++) {
        if (strcmp(thunks[i].name, funcname) == 0) {
            int64_t reldisp = callsite - thunks[i].loc + thunks[i].offset;
            if (reldisp > INT32_MAX || reldisp < INT32_MIN) {
                err_exit(ERR_MODULE_LINKER, "offset out of bounds (%d)", reldisp);
            }
            int32_t* a = dyn_get(SEC_CODE, thunks[i].loc);
            a[0] = (int32_t)reldisp;
            // int32_t code_rva = (int32_t)make_rva(outbuf, code_section_ptr,
            // dyn_size(SEC_CODE) + sizeof(int32_t)); int32_t idata_rva =
            // (int32_t)iat_rva; int32_t reldisp = idata_rva - code_rva;
        }
    }

    return callsite;

    // int32_t code_rva = (int32_t)make_rva(outbuf, code_section_ptr,
    // dyn_size(SEC_CODE) + sizeof(int32_t)); int32_t idata_rva =
    // (int32_t)iat_rva; int32_t reldisp = idata_rva - code_rva;
    // dyn_write(SEC_CODE,&reldisp, sizeof(reldisp)); //disp address
}

void make_all_thunks() {
    import_table* thunk_tmp = malloc(sizeof(import_table) * thunks_size);
    memcpy(thunk_tmp, thunks, sizeof(import_table) * thunks_size);

    for (size_t i = 0; i < thunks_size; i++) {
        if (thunk_tmp[i].name == NULL) continue;

        make_thunk(thunk_tmp[i].name);
        for (size_t j = i + 1; j < thunks_size; j++) {
            if (thunk_tmp[j].name == NULL) continue;
            if (strcmp(thunk_tmp[i].name, thunk_tmp[j].name) == 0) {
                thunk_tmp[j].name = NULL;
            }
        }
        thunk_tmp[i].name = NULL;
    }

    free(thunk_tmp);
}

void write_all(const char* filename) {
    char arr0[] = {0x55, 0x48, 0x89, 0xE5, 0x48, 0x83, 0xEC,
                   0x30, 0xB9, 0x68, 0x00, 0x00, 0x00};

    dyn_write(SEC_CODE, arr0, sizeof(arr0));

    call_dll_func("putchar");

    // dyn_write_byte(SEC_CODE, 0xE8);
    // add_import_table_entry("putchar",dyn_size(SEC_CODE));
    // dyn_write_byte(SEC_CODE, 11);
    // dyn_write_byte(SEC_CODE, 0);
    // dyn_write_byte(SEC_CODE, 0);
    // dyn_write_byte(SEC_CODE, 0);
    char arr1[] = {0xB8, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89,
                   0xC1, 0x48, 0x83, 0xC4, 0x30, 0x5D};

    dyn_write(SEC_CODE, arr1, sizeof(arr1));
    // call_dll_func("exit");
    dyn_write_byte(SEC_CODE, 0xC3);

    make_all_thunks();
    // make_thunk("putchar");

    // dyn_write(SEC_CODE, "HELLO", sizeof("HELLO"));

    dyn_buffer outbuf = NEW_DYN;

    char dos_stub[] = {0x0E, 0x1F, 0xBA, 0x0E, 0x00, 0xB4, 0x09, 0xCD, 0x21, 0xB8,
                       0x01, 0x4C, 0xCD, 0x21, 0x54, 0x68, 0x69, 0x73, 0x20, 0x70,
                       0x72, 0x6F, 0x67, 0x72, 0x61, 0x6D, 0x20, 0x63, 0x61, 0x6E,
                       0x6E, 0x6F, 0x74, 0x20, 0x62, 0x65, 0x20, 0x72, 0x75, 0x6E,
                       0x20, 0x69, 0x6E, 0x20, 0x44, 0x4F, 0x53, 0x20, 0x6D, 0x6F,
                       0x64, 0x65, 0x2E, 0x0D, 0x0D, 0x0A, 0x24, 0x00, 0x00, 0x00,
                       0x00, 0x00, 0x00, 0x00};

    // pre-allocate headers in image
    size_t dos_header_ptr;
    size_t nt_headers_ptr;

    write_headers(&outbuf, dos_stub, sizeof(dos_stub), &dos_header_ptr,
                  &nt_headers_ptr);

    size_t code_section_header_ptr =
        dyn_alloc_space(&outbuf, sizeof(IMAGE_SECTION_HEADER));
    size_t idata_section_header_ptr =
        dyn_alloc_space(&outbuf, sizeof(IMAGE_SECTION_HEADER));
    size_t bss_section_header_ptr =
        dyn_alloc_space(&outbuf, sizeof(IMAGE_SECTION_HEADER));

    DWORD VirtualAddressBase = 0x1000;

    // CODE section
    VirtualAddressBase = write_code_section(&outbuf, code_section_header_ptr,
                                            nt_headers_ptr, VirtualAddressBase);

    // IDATA section
    dll_import_table dll_table = {0};
    dll_import_table_init(&dll_table);

    HMODULE stdio_lib = load_lib_raw("api-ms-win-crt-stdio-l1-1-0.dll");
    WORD putchar_hint = 0;
    if (!get_lib_func_name(stdio_lib, "putchar", &putchar_hint)) {
        printf("Error: putchar not found\n");
        return;
    }
    unload_lib(stdio_lib);

    dll_import_table_add(&dll_table, "api-ms-win-crt-stdio-l1-1-0.dll", "putchar",
                         putchar_hint);
    dll_import_table_add(&dll_table, "api-ms-win-crt-stdio-l1-1-0.dll", "getchar",
                         0);
    // dll_import_table_add(&dll_table, "api-ms-win-crt-runtime-l1-1-0.dll",
    // "exit",0);

    VirtualAddressBase =
        write_idata_section(&outbuf, idata_section_header_ptr, nt_headers_ptr,
                            VirtualAddressBase, &dll_table);

    dll_import_table_delete(&dll_table);

    // BSS section
    DWORD BSS_size = 30000;
    VirtualAddressBase =
        write_bss_section(&outbuf, bss_section_header_ptr, nt_headers_ptr,
                          VirtualAddressBase, BSS_size);

    IMAGE_NT_HEADERS64* nt_headers =
        dyn_get(&outbuf, nt_headers_ptr);  // re-get incase of realloc
    nt_headers->OptionalHeader.SizeOfImage = VirtualAddressBase;
    round_up_to(dyn_size(&outbuf),
                nt_headers->OptionalHeader.SectionAlignment);  // TODOTODO

    resolve_imports(&outbuf, code_section_header_ptr, idata_section_header_ptr);

    HANDLE file = CreateFileA(filename, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);

    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD bytes_written = 0;
    // write headers
    WriteFile(file, dyn_get(&outbuf, 0), (DWORD)dyn_size(&outbuf), &bytes_written,
              NULL);

    CloseHandle(file);

    dyn_delete(&outbuf);
}

int main() {
    write_all("test.exe");
    return 0;
}