#pragma once
#include <stdint.h>

typedef struct _dyn_buffer dyn_buffer;

extern struct _dyn_buffer* code_section_ptr;

#define SEC_CODE code_section_ptr

void* dyn_get(dyn_buffer* buf, size_t idx);
size_t dyn_size(dyn_buffer* buf);
int dyn_fill_to_location(dyn_buffer* buf, int ch, size_t location);
void dyn_write_byte(dyn_buffer* buf, char byte);
void dyn_write(dyn_buffer* buf, void* array, size_t sizeInBytes);