#include "assemble.h"

#include <windows.h>
#include <time.h>
#include <memory.h>

#include <stdio.h>


DWORD FileAlignment = 0x200;
DWORD SectionAlignment = 0x1000;

#define DEFAULT_CODE_SIZE 512
typedef struct _dyn_buffer{
    char* data;
    size_t size;
    size_t cap;
} dyn_buffer;

#define NEW_DYN {NULL, 0, 0}

#define DYN_MALLOC_IF_EMPTY(dyn) \
if(dyn->data == NULL){\
    dyn->cap = DEFAULT_CODE_SIZE;\
    dyn->data = malloc(dyn->cap);\
    /*todo handle malloc failure*/\
}

dyn_buffer code_section = NEW_DYN;

dyn_buffer* code_section_ptr = &code_section;




void* dyn_get(dyn_buffer* buf, size_t idx){
    return &buf->data[idx];
}

size_t dyn_size(dyn_buffer* buf){
    return buf->size;
}


void dyn_delete(dyn_buffer* buf){
    if(buf->data){
        free(buf->data);
    }
    buf->cap = 0;
    buf->size = 0;
    buf->data = NULL;
}

int dyn_fill_to_location(dyn_buffer* buf, int ch, size_t location){
    DYN_MALLOC_IF_EMPTY(buf)

    if(location <= buf->size){
        printf("Cannot fill to %zu - %d bytes over.\n", location, location - buf->size);
        return location - buf->size;
    }
    while(buf->cap < location){
        buf->cap *= 2;
        buf->data = realloc(buf->data, buf->cap);
    }
    int count = location - buf->size;
    memset(&buf->data[buf->size], ch, count);

    printf("Filled to %zu - %d bytes.\n",location, location - buf->size);

    buf->size = location;
    
    return count;
}

void dyn_write_amount(dyn_buffer* buf, int ch, size_t count){
    DYN_MALLOC_IF_EMPTY(buf)

    while(buf->cap < buf->size + count){
        buf->cap *= 2;
        buf->data = realloc(buf->data, buf->cap);
    }
    memset(&buf->data[buf->size], ch, count);

    
    buf->size = buf->size + count;

    printf("Written to %zu - %d bytes.\n",buf->size, count);

    
    return;
}

size_t dyn_alloc_space(dyn_buffer* buf, size_t size){
    DYN_MALLOC_IF_EMPTY(buf)

    size_t ptr = buf->size;

    dyn_write_amount(buf,0,size);

    return ptr;
}

void dyn_write_byte(dyn_buffer* buf, char byte){
    DYN_MALLOC_IF_EMPTY(buf)

    if(buf->size >= buf->cap){
        buf->cap *= 2;
        buf->data = realloc(buf->data, buf->size);
        //todo handle realloc failure
    }
    buf->data[buf->size++] = byte;
}

void dyn_write(dyn_buffer* buf, void* array, size_t sizeInBytes){
    DYN_MALLOC_IF_EMPTY(buf)

    while(buf->cap < buf->size + sizeInBytes){
        buf->cap *= 2;
        buf->data = realloc(buf->data, buf->cap);
    }
    memcpy(&buf->data[buf->size], array, sizeInBytes);
    buf->size += sizeInBytes;
    printf("Written %zu bytes.\n", sizeInBytes);
}

size_t round_up_to(size_t value, size_t target){
    size_t c = (value / target);
    if(value % target){ // zero if fits exactly
        c += 1;
    }

    return c * target;
}

void write_import_name(dyn_buffer* outbuf, char* name, WORD hint){
    size_t len = strlen(name) + 1;
    IMAGE_IMPORT_BY_NAME* putchar_import = dyn_get(outbuf,dyn_alloc_space(outbuf, sizeof(IMAGE_IMPORT_BY_NAME) + len));
    memcpy(putchar_import->Name, name, len);
    putchar_import->Hint = hint;
}

typedef struct{
    char* name;
    WORD hint;
} dll_func_name;

typedef struct{
    char* name;
    dll_func_name* functions;
    size_t functions_size;
} dll_import_table_entry;

typedef struct{
    dll_import_table_entry* entries;
    size_t entries_size;
} dll_import_table;

size_t write_dll_import_table(dyn_buffer* outbuf, dll_import_table* table, DWORD VirtualAddressBase){
    size_t idata_ptr =  dyn_alloc_space(outbuf, sizeof(IMAGE_IMPORT_DESCRIPTOR) * (table->entries_size + 1));


    for(size_t i = 0; i < table->entries_size; i++){

        char* libname = table->entries[i].name;
        size_t libname_ptr = dyn_size(outbuf);
        dyn_write(outbuf, libname, strlen(libname));
        
        size_t ilt_size = table->entries[i].functions_size;
        size_t ilt_ptr = dyn_alloc_space(outbuf, sizeof(uint64_t) * (ilt_size + 1));

        size_t import_table = dyn_size(outbuf);
        for (size_t j = 0; j < ilt_size; j++)
        {
            
            dll_func_name* name = &table->entries[i].functions[j];
            
            write_import_name(outbuf, name->name, name->hint);


            uint64_t* ilt = dyn_get(outbuf,ilt_ptr);
            ilt[j] = VirtualAddressBase + (import_table - idata_ptr) & 0x7FFFFFFF;
        }

        //copy ilt to iat
        size_t iat_ptr = dyn_alloc_space(outbuf, sizeof(uint64_t) * ilt_size);
        memcpy(dyn_get(outbuf,iat_ptr), dyn_get(outbuf,ilt_ptr), sizeof(uint64_t) * ilt_size);


        IMAGE_IMPORT_DESCRIPTOR* idata_desc = dyn_get(outbuf,idata_ptr);
        idata_desc = &idata_desc[i];

        idata_desc->OriginalFirstThunk = VirtualAddressBase + (ilt_ptr - idata_ptr);
        idata_desc->FirstThunk = VirtualAddressBase + (iat_ptr - idata_ptr);
        idata_desc->TimeDateStamp = 0; // not bound
        idata_desc->ForwarderChain = 0;
        idata_desc->Name = VirtualAddressBase + (libname_ptr - idata_ptr);
        
    }
    
    return idata_ptr;
    
}

DWORD write_code_section(dyn_buffer* outbuf, size_t code_section_header_ptr, size_t nt_headers_ptr, DWORD VirtualAddressBase){
    size_t code_ptr = round_up_to(dyn_size(outbuf), FileAlignment);
    size_t aligned_code_size =  round_up_to(dyn_size(SEC_CODE), FileAlignment);

    dyn_fill_to_location(outbuf, 0, code_ptr);

    dyn_write(outbuf,code_section.data, code_section.size);
    dyn_write_amount(outbuf, 0, aligned_code_size - dyn_size(SEC_CODE)); //pad to alignment

    IMAGE_SECTION_HEADER* code_section_header = dyn_get(outbuf, code_section_header_ptr);
    code_section_header->Name[0] = '.';
    code_section_header->Name[1] = 't';
    code_section_header->Name[2] = 'e';
    code_section_header->Name[3] = 'x';
    code_section_header->Name[4] = 't';

    code_section_header->Misc.VirtualSize = dyn_size(SEC_CODE);
    code_section_header->VirtualAddress = VirtualAddressBase;
    code_section_header->SizeOfRawData = aligned_code_size;
    code_section_header->PointerToRawData = code_ptr;
    
    code_section_header->Characteristics = IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_CNT_CODE;

    IMAGE_NT_HEADERS64* nt_headers = dyn_get(outbuf, nt_headers_ptr); //re-get incase of realloc
    nt_headers->OptionalHeader.SizeOfCode = dyn_size(SEC_CODE); //.text section

    return VirtualAddressBase + round_up_to(code_section_header->Misc.VirtualSize, SectionAlignment);
}

DWORD write_bss_section(dyn_buffer* outbuf, size_t bss_section_header_ptr, size_t nt_headers_ptr, DWORD VirtualAddressBase, size_t sizeInBytes){
    IMAGE_SECTION_HEADER* bss_section_header = dyn_get(outbuf, bss_section_header_ptr);
    bss_section_header->Name[0] = '.';
    bss_section_header->Name[1] = 'b';
    bss_section_header->Name[2] = 's';
    bss_section_header->Name[3] = 's';

    
    bss_section_header->Misc.VirtualSize = sizeInBytes; //TODOTODO
    bss_section_header->VirtualAddress = VirtualAddressBase;
    bss_section_header->SizeOfRawData = 0; //TODOTODO
    bss_section_header->PointerToRawData = 0; //TODOTODO
    
    bss_section_header->Characteristics = IMAGE_SCN_CNT_UNINITIALIZED_DATA | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE;

    IMAGE_NT_HEADERS64* nt_headers = dyn_get(outbuf, nt_headers_ptr); //re-get incase of realloc
    nt_headers->OptionalHeader.SizeOfUninitializedData = sizeInBytes; //TODOTODO //.bss section

    return VirtualAddressBase + round_up_to(bss_section_header->Misc.VirtualSize, SectionAlignment);
}


DWORD write_idata_section(dyn_buffer* outbuf, size_t idata_section_header_ptr, size_t nt_headers_ptr, DWORD VirtualAddressBase, dll_import_table* dll_table){

    size_t idata_ptr = write_dll_import_table(outbuf,dll_table, VirtualAddressBase);

    IMAGE_SECTION_HEADER* idata_section_header = dyn_get(outbuf, idata_section_header_ptr);
    idata_section_header->Name[0] = '.';
    idata_section_header->Name[1] = 'i';
    idata_section_header->Name[2] = 'd';
    idata_section_header->Name[3] = 'a';
    idata_section_header->Name[4] = 't';
    idata_section_header->Name[5] = 'a';

    idata_section_header->Misc.VirtualSize = dyn_size(outbuf) - idata_ptr; //TODOTODO
    idata_section_header->VirtualAddress = VirtualAddressBase; //TODOTODO

    IMAGE_NT_HEADERS64* nt_headers = dyn_get(outbuf, nt_headers_ptr); //re-get incase of realloc
    nt_headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress = idata_section_header->VirtualAddress; //TODOTODO
    nt_headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].Size = idata_section_header->Misc.VirtualSize;
    
    idata_section_header->SizeOfRawData = round_up_to(idata_section_header->Misc.VirtualSize, FileAlignment);
    idata_section_header->PointerToRawData = idata_ptr;
    
    idata_section_header->Characteristics = IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE | IMAGE_SCN_CNT_INITIALIZED_DATA;

    
    //pad to alignment
    dyn_fill_to_location(&outbuf, 0, round_up_to(idata_section_header->PointerToRawData + idata_section_header->SizeOfRawData, FileAlignment));
    
    return VirtualAddressBase + round_up_to(idata_section_header->Misc.VirtualSize, SectionAlignment);
}

void write_headers(dyn_buffer* outbuf, char* dos_stub, size_t dos_stub_size, size_t* dos_header_ptr, size_t* nt_headers_ptr){
    *dos_header_ptr = dyn_alloc_space(&outbuf, sizeof(IMAGE_DOS_HEADER));
    dyn_write(&outbuf,&dos_stub, dos_stub_size);
    *nt_headers_ptr = dyn_alloc_space(&outbuf, sizeof(IMAGE_NT_HEADERS64));

    
    IMAGE_DOS_HEADER* dos_header = dyn_get(&outbuf, dos_header_ptr);
    dos_header->e_magic = IMAGE_DOS_SIGNATURE;
    dos_header->e_lfanew = sizeof(IMAGE_DOS_HEADER) + sizeof(dos_stub);

    IMAGE_NT_HEADERS64* nt_headers  = dyn_get(&outbuf, nt_headers_ptr);
    nt_headers->Signature = IMAGE_NT_SIGNATURE;

    nt_headers->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt_headers->FileHeader.NumberOfSections = 3; //TODOTODO
    nt_headers->FileHeader.SizeOfOptionalHeader = sizeof(nt_headers->OptionalHeader);
    nt_headers->FileHeader.PointerToSymbolTable = 0; //TODOTODO
    nt_headers->FileHeader.NumberOfSymbols = 0; //TODOTODO
    nt_headers->FileHeader.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_LARGE_ADDRESS_AWARE;
    nt_headers->FileHeader.TimeDateStamp = (DWORD)time(NULL);

    nt_headers->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt_headers->OptionalHeader.MajorLinkerVersion = 1;
    nt_headers->OptionalHeader.MinorLinkerVersion = 0;
    nt_headers->OptionalHeader.SizeOfCode = 0; //.text section
    nt_headers->OptionalHeader.SizeOfInitializedData = 0; //TODOTODO  //.data section
    nt_headers->OptionalHeader.SizeOfUninitializedData = 0; //.bss section
    nt_headers->OptionalHeader.BaseOfCode = 0;
    nt_headers->OptionalHeader.AddressOfEntryPoint = nt_headers->OptionalHeader.BaseOfCode;//sizeof(IMAGE_DOS_HEADER) + sizeof(dos_stub) + sizeof(IMAGE_NT_HEADERS64); //TODOTODO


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
    nt_headers->OptionalHeader.SizeOfImage = 0; // set later


    nt_headers->OptionalHeader.SizeOfHeaders = round_up_to(sizeof(IMAGE_DOS_HEADER) + dos_stub_size + sizeof(IMAGE_NT_HEADERS64) + (sizeof(IMAGE_SECTION_HEADER) * nt_headers->FileHeader.NumberOfSections), FileAlignment);
    nt_headers->OptionalHeader.CheckSum = 0; //TODOTODO
    nt_headers->OptionalHeader.Subsystem = IMAGE_SUBSYSTEM_WINDOWS_CUI;
    nt_headers->OptionalHeader.DllCharacteristics = IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE | IMAGE_DLLCHARACTERISTICS_NX_COMPAT | IMAGE_DLLCHARACTERISTICS_TERMINAL_SERVER_AWARE;
    nt_headers->OptionalHeader.SizeOfStackReserve = 0x100000;
    nt_headers->OptionalHeader.SizeOfStackCommit = 0x1000;
    nt_headers->OptionalHeader.SizeOfHeapReserve = 0x100000;
    nt_headers->OptionalHeader.SizeOfHeapCommit = 0x1000;
    nt_headers->OptionalHeader.LoaderFlags = 0;
    nt_headers->OptionalHeader.NumberOfRvaAndSizes = 10;

    //nt_headers->OptionalHeader.DataDirectory; //TODOTODO
}

void write_all(const char* filename){

    dyn_write(SEC_CODE, "HELLO", sizeof("HELLO"));

    dyn_buffer outbuf = NEW_DYN;

    size_t BSS_size = 30000;

    char dos_stub[] = {
    0x0E, 0x1F, 0xBA, 0x0E, 0x00, 0xB4, 0x09, 0xCD, 0x21, 0xB8, 0x01, 0x4C, 0xCD, 0x21, 0x54, 0x68,
    0x69, 0x73, 0x20, 0x70, 0x72, 0x6F, 0x67, 0x72, 0x61, 0x6D, 0x20, 0x63, 0x61, 0x6E, 0x6E, 0x6F, 
    0x74, 0x20, 0x62, 0x65, 0x20, 0x72, 0x75, 0x6E, 0x20, 0x69, 0x6E, 0x20, 0x44, 0x4F, 0x53, 0x20, 
    0x6D, 0x6F, 0x64, 0x65, 0x2E, 0x0D, 0x0D, 0x0A, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };

    //pre-allocate headers in image
    size_t dos_header_ptr = dyn_alloc_space(&outbuf, sizeof(IMAGE_DOS_HEADER));
    dyn_write(&outbuf,&dos_stub, sizeof(dos_stub));
    size_t nt_headers_ptr = dyn_alloc_space(&outbuf, sizeof(IMAGE_NT_HEADERS64));
    size_t code_section_header_ptr = dyn_alloc_space(&outbuf, sizeof(IMAGE_SECTION_HEADER));
    size_t idata_section_header_ptr = dyn_alloc_space(&outbuf, sizeof(IMAGE_SECTION_HEADER));
    size_t bss_section_header_ptr = dyn_alloc_space(&outbuf, sizeof(IMAGE_SECTION_HEADER));


   
    DWORD VirtualAddressBase = 0x1000;

    IMAGE_DOS_HEADER* dos_header = dyn_get(&outbuf, dos_header_ptr);
    dos_header->e_magic = IMAGE_DOS_SIGNATURE;
    dos_header->e_lfanew = sizeof(IMAGE_DOS_HEADER) + sizeof(dos_stub);

    IMAGE_NT_HEADERS64* nt_headers  = dyn_get(&outbuf, nt_headers_ptr);
    nt_headers->Signature = IMAGE_NT_SIGNATURE;

    nt_headers->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt_headers->FileHeader.NumberOfSections = 3; //TODOTODO
    nt_headers->FileHeader.SizeOfOptionalHeader = sizeof(nt_headers->OptionalHeader);
    nt_headers->FileHeader.PointerToSymbolTable = 0; //TODOTODO
    nt_headers->FileHeader.NumberOfSymbols = 0; //TODOTODO
    nt_headers->FileHeader.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_LARGE_ADDRESS_AWARE;
    nt_headers->FileHeader.TimeDateStamp = (DWORD)time(NULL);

    nt_headers->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt_headers->OptionalHeader.MajorLinkerVersion = 1;
    nt_headers->OptionalHeader.MinorLinkerVersion = 0;
    nt_headers->OptionalHeader.SizeOfCode = dyn_size(SEC_CODE); //.text section
    nt_headers->OptionalHeader.SizeOfInitializedData = 0; //TODOTODO  //.data section
    nt_headers->OptionalHeader.SizeOfUninitializedData = BSS_size; //TODOTODO //.bss section
    nt_headers->OptionalHeader.BaseOfCode = 0; //TODOTODO
    nt_headers->OptionalHeader.AddressOfEntryPoint = nt_headers->OptionalHeader.BaseOfCode;//sizeof(IMAGE_DOS_HEADER) + sizeof(dos_stub) + sizeof(IMAGE_NT_HEADERS64); //TODOTODO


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
    nt_headers->OptionalHeader.SizeOfImage = 0; // set later


    nt_headers->OptionalHeader.SizeOfHeaders = round_up_to(sizeof(IMAGE_DOS_HEADER) + sizeof(dos_stub) + sizeof(IMAGE_NT_HEADERS64) + (sizeof(IMAGE_SECTION_HEADER) * nt_headers->FileHeader.NumberOfSections), nt_headers->OptionalHeader.FileAlignment);
    nt_headers->OptionalHeader.CheckSum = 0; //TODOTODO
    nt_headers->OptionalHeader.Subsystem = IMAGE_SUBSYSTEM_WINDOWS_CUI;
    nt_headers->OptionalHeader.DllCharacteristics = IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE | IMAGE_DLLCHARACTERISTICS_NX_COMPAT | IMAGE_DLLCHARACTERISTICS_TERMINAL_SERVER_AWARE;
    nt_headers->OptionalHeader.SizeOfStackReserve = 0x100000;
    nt_headers->OptionalHeader.SizeOfStackCommit = 0x1000;
    nt_headers->OptionalHeader.SizeOfHeapReserve = 0x100000;
    nt_headers->OptionalHeader.SizeOfHeapCommit = 0x1000;
    nt_headers->OptionalHeader.LoaderFlags = 0;
    nt_headers->OptionalHeader.NumberOfRvaAndSizes = 10; //TODOTODO

    nt_headers->OptionalHeader.DataDirectory; //TODOTODO


    //CODE section
    size_t code_ptr = round_up_to(dyn_size(&outbuf), nt_headers->OptionalHeader.FileAlignment);
    size_t aligned_code_size =  round_up_to(dyn_size(SEC_CODE), FileAlignment);

    dyn_fill_to_location(&outbuf, 0, code_ptr);

    dyn_write(&outbuf,code_section.data, code_section.size);
    dyn_write_amount(&outbuf, 0, aligned_code_size - dyn_size(SEC_CODE)); //pad to alignment

    IMAGE_SECTION_HEADER* code_section_header = dyn_get(&outbuf, code_section_header_ptr);
    code_section_header->Name[0] = '.';
    code_section_header->Name[1] = 't';
    code_section_header->Name[2] = 'e';
    code_section_header->Name[3] = 'x';
    code_section_header->Name[4] = 't';

    code_section_header->Misc.VirtualSize = dyn_size(SEC_CODE);
    code_section_header->VirtualAddress = VirtualAddressBase;
    code_section_header->SizeOfRawData = aligned_code_size;
    code_section_header->PointerToRawData = code_ptr;
    
    code_section_header->Characteristics = IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_CNT_CODE;

    VirtualAddressBase += round_up_to(code_section_header->Misc.VirtualSize, SectionAlignment);

    //IDATA section

        
    //align file
    dyn_fill_to_location(&outbuf, 0, round_up_to(dyn_size(&outbuf), FileAlignment));

    //manually import putchar



    dll_import_table_entry dll_entries[1] = {0};
    dll_func_name dll_funcnames[1] = {0};
    dll_import_table dll_table = {0};
    dll_table.entries_size = 1;
    dll_table.entries = dll_entries;
    dll_table.entries[0].functions_size = 1;
    dll_table.entries[0].functions = dll_funcnames;

    dll_table.entries[0].name = "api-ms-win-crt-stdio-l1-1-0.dll";
    dll_table.entries[0].functions[0].name = "putchar";
    dll_table.entries[0].functions[0].hint = 0xB1;

    size_t idata_ptr = write_dll_import_table(&outbuf,&dll_table, VirtualAddressBase);

    IMAGE_SECTION_HEADER* idata_section_header = dyn_get(&outbuf, idata_section_header_ptr);
    idata_section_header->Name[0] = '.';
    idata_section_header->Name[1] = 'i';
    idata_section_header->Name[2] = 'd';
    idata_section_header->Name[3] = 'a';
    idata_section_header->Name[4] = 't';
    idata_section_header->Name[5] = 'a';

    idata_section_header->Misc.VirtualSize = dyn_size(&outbuf) - idata_ptr; //TODOTODO
    idata_section_header->VirtualAddress = VirtualAddressBase; //TODOTODO

    nt_headers  = dyn_get(&outbuf, nt_headers_ptr); //re-get incase of realloc
    nt_headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress = idata_section_header->VirtualAddress; //TODOTODO
    nt_headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].Size = idata_section_header->Misc.VirtualSize;
    
    idata_section_header->SizeOfRawData = round_up_to(idata_section_header->Misc.VirtualSize, FileAlignment);
    idata_section_header->PointerToRawData = idata_ptr;
    
    idata_section_header->Characteristics = IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE | IMAGE_SCN_CNT_INITIALIZED_DATA;

    VirtualAddressBase += round_up_to(idata_section_header->Misc.VirtualSize, SectionAlignment);

    dyn_fill_to_location(&outbuf, 0, round_up_to(idata_section_header->PointerToRawData + idata_section_header->SizeOfRawData, FileAlignment));
    

    //BSS section


    
    //write content


    //todo: pad to alignment boundary

    nt_headers  = dyn_get(&outbuf, nt_headers_ptr); //re-get incase of realloc
    nt_headers->OptionalHeader.SizeOfImage = VirtualAddressBase;
    round_up_to(
        dyn_size(&outbuf), nt_headers->OptionalHeader.SectionAlignment
    ); //TODOTODO


    HANDLE file = CreateFileA(filename, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);

    if(file == INVALID_HANDLE_VALUE){
        return;
    }
    DWORD bytes_written = 0;
    //write headers
    WriteFile(file,dyn_get(&outbuf,0),dyn_size(&outbuf), &bytes_written, NULL);

    CloseHandle(file);

    dyn_delete(&outbuf);
}


int main(){

    write_all("test.exe");
    return 0;
}