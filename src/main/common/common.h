#pragma once

#include <windows.h>

#define SHARED_DATA_SIZE 4096

typedef struct {
    DWORD finished;              // 1 - true, 0 - false
    DWORD length;                // number of bytes in data
    char data[SHARED_DATA_SIZE]; // a chunk of text, lines end with '\n'
} SharedMemory;

void fail(const char *error, const char* level_name);

void fail_mem(const char* process_name);

void write_all(HANDLE place_to_write, const void* data, size_t size, const char* error_message, const char* level_name);

// Builds the name of a kernel object shared by the parent and one child
void make_object_name(char* name, size_t size, DWORD parent_pid, const char* child_label, const char* object);
