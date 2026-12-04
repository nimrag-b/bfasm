#pragma once
#include <stdint.h>


typedef struct{
    char* name;
    size_t loc;
    int offset;
} import_table;

extern import_table* gimport_table;

void add_import_table_entry(char* name, size_t loc, int offset);

typedef struct _dyn_buffer dyn_buffer;

extern struct _dyn_buffer* code_section_ptr;

#define SEC_CODE code_section_ptr

void* dyn_get(dyn_buffer* buf, size_t idx);
size_t dyn_size(dyn_buffer* buf);
size_t dyn_fill_to_location(dyn_buffer* buf, int ch, size_t location);
void dyn_write_byte(dyn_buffer* buf, char byte);
void dyn_write(dyn_buffer* buf, void* array, size_t sizeInBytes);

void call_dll_func(char* funcname);