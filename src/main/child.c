#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/common.h"

typedef struct {
    const char* label;          // "child1" or "child2"
    HANDLE parent;              // the parent process
    HANDLE mapping;             // file mapping object
    const SharedMemory* shared; // read-only view of the shared memory
    HANDLE ready;               // event: the parent has put data into the memory
    HANDLE empty;               // event: the child has taken the data
} Channel;

static int is_vowel(char c) {
    switch (c) {
        case 'a': case 'e': case 'i': case 'o': case 'u':
        case 'A': case 'E': case 'I': case 'O': case 'U':
            return 1;
        default:
            return 0;
    }
}

static void process_line(HANDLE out, const char* line, size_t len) {
    char* result = (char *) malloc(len + 1);
    if (!result) {
        fail_mem("child");
    }

    size_t k = 0;
    for (size_t i = 0; i < len; i++)
        if (!is_vowel(line[i])) {
            result[k++] = line[i];
        }

    result[k++] = '\n';

    write_all(out, result, k, "WriteFile: unsuccessful write to file operation", "child");
    free(result);
    result = NULL;
}

static void open_channel(Channel* channel, DWORD parent_pid) {
    char name[128];

    channel->parent = OpenProcess(SYNCHRONIZE, FALSE, parent_pid);
    if (channel->parent == NULL) {
        fail("OpenProcess (parent)", channel->label);
    }

    make_object_name(name, sizeof(name), parent_pid, channel->label, "memory");
    channel->mapping = OpenFileMappingA(FILE_MAP_READ, FALSE, name);
    if (channel->mapping == NULL) {
        fail("OpenFileMapping", channel->label);
    }

    channel->shared = (const SharedMemory *) MapViewOfFile(channel->mapping,
        FILE_MAP_READ, 0, 0, sizeof(SharedMemory));
    if (channel->shared == NULL) {
        fail("MapViewOfFile", channel->label);
    }

    make_object_name(name, sizeof(name), parent_pid, channel->label, "ready");
    channel->ready = OpenEventA(SYNCHRONIZE, FALSE, name);
    if (channel->ready == NULL) {
        fail("OpenEvent (ready)", channel->label);
    }

    make_object_name(name, sizeof(name), parent_pid, channel->label, "empty");
    channel->empty = OpenEventA(EVENT_MODIFY_STATE, FALSE, name);
    if (channel->empty == NULL) {
        fail("OpenEvent (empty)", channel->label);
    }
}

static BOOL receive_chunk(const Channel* channel, char* chunk, DWORD* size) {
    HANDLE objects[2] = { channel->ready, channel->parent };
    DWORD result = WaitForMultipleObjects(2, objects, FALSE, INFINITE);

    if (result == WAIT_OBJECT_0 + 1) {
        fprintf(stderr, "[%s] ERROR: the parent terminated unexpectedly\n",
                channel->label);
        fflush(stderr);
        ExitProcess(1);
    }
    if (result != WAIT_OBJECT_0) {
        fail("WaitForMultipleObjects", channel->label);
    }

    if (channel->shared->finished) {
        return FALSE;
    }

    *size = channel->shared->length;
    if (*size > SHARED_DATA_SIZE) {
        fprintf(stderr, "[%s] ERROR: wrong length of data in the memory\n",
                channel->label);
        fflush(stderr);
        ExitProcess(1);
    }

    memcpy(chunk, channel->shared->data, *size);
    if (!SetEvent(channel->empty)) {
        fail("SetEvent (empty)", channel->label);
    }

    return TRUE;
}

static void close_channel(Channel* channel) {
    UnmapViewOfFile(channel->shared);
    CloseHandle(channel->mapping);
    CloseHandle(channel->ready);
    CloseHandle(channel->empty);
    CloseHandle(channel->parent);
}

int main(int argc, char **argv) {
    Channel channel;
    char chunk[SHARED_DATA_SIZE];
    DWORD got = 0;
    char* end = NULL;

    if (argc < 3) {
        fprintf(stderr, "[child] ERROR: usage: child.exe <label> <PID of the parent>\n");
        fflush(stderr);
        return 1;
    }

    const char* level_name = argv[1];
    DWORD parent_pid = (DWORD) strtoul(argv[2], &end, 10);

    if (*end != '\0' || parent_pid == 0) {
        fprintf(stderr, "[%s] ERROR: wrong PID of the parent: %s\n", level_name, argv[2]);
        fflush(stderr);
        return 1;
    }

    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);

    if (out == INVALID_HANDLE_VALUE || out == NULL) {
        fail("GetStdHandle (standard output)", level_name);
    }

    setvbuf(stderr, NULL, _IOFBF, 4096);

    fprintf(stderr, "[%s] running, PID=%lu\n", level_name,(unsigned long) GetCurrentProcessId());
    fflush(stderr);

    channel.label = level_name;
    open_channel(&channel, parent_pid);

    size_t cap = 256;
    char* accumulator = (char *) malloc(cap);

    if (!accumulator) {
        fail_mem(level_name);
        return 1;
    }

    size_t len = 0;
    while (receive_chunk(&channel, chunk, &got)) {
        for (DWORD i = 0; i < got; i++) {
            char c = chunk[i];

            if (c == '\r') {
                continue;
            }
            if (c == '\n') {
                process_line(out, accumulator, len);
                len = 0;
                continue;
            }

            if (len + 1 >= cap) {
                cap *= 2;
                char* bigger = (char *) realloc(accumulator, cap);

                if (!bigger) {
                    free(accumulator);
                    fail_mem(level_name);
                }

                accumulator = bigger;
            }

            accumulator[len++] = c;
        }
    }

    if (len > 0) {
        process_line(out, accumulator, len);
    }

    free(accumulator);
    accumulator = NULL;
    close_channel(&channel);

    fprintf(stderr, "[%s] finished, PID=%lu\n", level_name, (unsigned long) GetCurrentProcessId());
    fflush(stderr);

    return 0;
}
