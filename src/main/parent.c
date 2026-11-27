#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common/common.h"

#define CHILD_EXE "child.exe"
#define CHILD1_CHANCE 80 // chance (in percent) that a line is sent to child1

typedef struct {
    const char* label;    // "child1" or "child2"
    HANDLE mapping;       // file mapping object: the memory shared with the child
    SharedMemory* shared; // view of the mapping in the address space of the parent
    HANDLE ready;         // event: the parent has put data into the memory
    HANDLE empty;         // event: the child has taken the data, the memory is free
    HANDLE process;
    DWORD pid;
} Child;

static char* read_line_from_stdin(void) {
    size_t cap = 64;
    size_t len = 0;

    char* buf = (char *) malloc(cap);
    int c;

    if (!buf) {
        fail_mem("parent");
        buf = NULL;
        return NULL;
    }

    while ((c = fgetc(stdin)) != EOF) {
        if (c == '\r') {
            continue;
        }
        if (c == '\n') {
            buf[len] = '\0';
            return buf;
        }

        if (len + 1 >= cap) {
            char* bigger;
            cap *= 2;
            bigger = (char *) realloc(buf, cap);

            if (!bigger) {
                free(buf);
                fail_mem("parent");
                return NULL;
            }

            buf = bigger;
        }

        buf[len++] = (char) c;
    }

    if (len == 0) {
        free(buf);
        buf = NULL;
        return NULL;
    }

    buf[len] = '\0';
    return buf;
}

static void set_inherit_descriptor(HANDLE handle, BOOL is_enable) {
    if (!SetHandleInformation(handle, HANDLE_FLAG_INHERIT,is_enable ? HANDLE_FLAG_INHERIT : 0)) {
        fail("SetHandleInformation", "parent");
    }
}

static void check_created(HANDLE object, const char* error) {
    if (object == NULL || GetLastError() == ERROR_ALREADY_EXISTS) {
        fail(error, "parent");
    }
}

static void create_shared_objects(Child* child) {
    char name[128];
    DWORD pid = GetCurrentProcessId();

    make_object_name(name, sizeof(name), pid, child->label, "memory");
    child->mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL,
        PAGE_READWRITE, 0, sizeof(SharedMemory), name);
    check_created(child->mapping, "CreateFileMapping");

    child->shared = (SharedMemory *) MapViewOfFile(child->mapping,
        FILE_MAP_WRITE, 0, 0, sizeof(SharedMemory));
    if (child->shared == NULL) {
        fail("MapViewOfFile", "parent");
    }

    make_object_name(name, sizeof(name), pid, child->label, "ready");
    child->ready = CreateEventA(NULL, FALSE, FALSE, name);
    check_created(child->ready, "CreateEvent (ready)");

    make_object_name(name, sizeof(name), pid, child->label, "empty");
    child->empty = CreateEventA(NULL, FALSE, TRUE, name);
    check_created(child->empty, "CreateEvent (empty)");
}

static void launch_child(Child* child, HANDLE output) {
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    char cmdline[512];

    set_inherit_descriptor(output, TRUE);

    /**
     * ZeroMemory makes every field be NULL except defined ones.
     * So, Windows applies default settings for them.
     */
    ZeroMemory(&si, sizeof(si));

    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = NULL; // the child gets its data from the shared memory
    si.hStdOutput = output;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);

    ZeroMemory(&pi, sizeof(pi));

    snprintf(cmdline, sizeof(cmdline), "\"%s\" %s %lu", CHILD_EXE, child->label,
             (unsigned long) GetCurrentProcessId());

    if (!CreateProcessA(NULL, cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        fail("CreateProcess (launch " CHILD_EXE ")", "parent");
    }

    set_inherit_descriptor(output, FALSE);

    CloseHandle(pi.hThread);
    child->process = pi.hProcess;
    child->pid = pi.dwProcessId;
}

static void wait_for_empty(Child* child) {
    HANDLE objects[2] = { child->process, child->empty };
    DWORD result = WaitForMultipleObjects(2, objects, FALSE, INFINITE);
    DWORD code = 0;

    if (result == WAIT_OBJECT_0 + 1) {
        return;
    }
    if (result != WAIT_OBJECT_0) {
        fail("WaitForMultipleObjects", "parent");
    }

    GetExitCodeProcess(child->process, &code);
    fprintf(stderr, "[parent] ERROR: %s (PID=%lu) terminated unexpectedly "
            "with code %lu\n", child->label, (unsigned long) child->pid,
            (unsigned long) code);
    fflush(stderr);
    ExitProcess(1);
}

static void send_to_child(Child* child, const char* data, size_t size) {
    while (size > 0) {
        DWORD chunk = size < SHARED_DATA_SIZE ? (DWORD) size : SHARED_DATA_SIZE;

        wait_for_empty(child);

        memcpy(child->shared->data, data, chunk);
        child->shared->length = chunk;

        if (!SetEvent(child->ready)) {
            fail("SetEvent (ready)", "parent");
        }

        data += chunk;
        size -= chunk;
    }
}

static void finish_child(Child* child) {
    wait_for_empty(child);

    child->shared->finished = 1;
    child->shared->length = 0;

    if (!SetEvent(child->ready)) {
        fail("SetEvent (ready)", "parent");
    }
}

static void close_child(Child* child) {
    if (!UnmapViewOfFile(child->shared)) {
        fail("UnmapViewOfFile", "parent");
    }

    CloseHandle(child->mapping);
    CloseHandle(child->ready);
    CloseHandle(child->empty);
    CloseHandle(child->process);
}

int main(void) {
    Child child1 = { .label = "child1" };
    Child child2 = { .label = "child2" };
    HANDLE file1, file2;

    DWORD code1 = 0, code2 = 0;
    char* name1, *name2, *line;
    unsigned long sent1 = 0, sent2 = 0;

    setvbuf(stderr, NULL, _IOFBF, 4096); // Buffer for cout

    fprintf(stderr, "[parent] is running, PID=%lu\n", (unsigned long) GetCurrentProcessId());

    fprintf(stderr, "Enter a name of file for child1: ");
    fflush(stderr); // sends everything to the screen

    name1 = read_line_from_stdin();
    if (!name1 || name1[0] == '\0') {
        fprintf(stderr, "[parent] ERROR: filename for child1 is not defined\n");
        fflush(stderr);
        return 1;
    }

    fprintf(stderr, "Enter a name of file for child2: ");
    fflush(stderr);

    name2 = read_line_from_stdin();
    if (!name2 || name2[0] == '\0') {
        fprintf(stderr, "[parent] ERROR: filename for child2 is not defined\n");
        fflush(stderr);
        return 1;
    }

    file1 = CreateFileA(name1, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file1 == INVALID_HANDLE_VALUE) {
        fail("CreateFile (file for child1)", "parent");
        return 1;
    }

    file2 = CreateFileA(name2, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file2 == INVALID_HANDLE_VALUE) {
        fail("CreateFile (file for child2)", "parent");
        return 1;
    }

    create_shared_objects(&child1);
    create_shared_objects(&child2);

    launch_child(&child1, file1);
    launch_child(&child2, file2);

    fprintf(stderr, "[parent] child1 PID=%lu -> %s\n", (unsigned long) child1.pid, name1);
    fprintf(stderr, "[parent] child2 PID=%lu -> %s\n", (unsigned long) child2.pid, name2);
    fflush(stderr);

    CloseHandle(file1);
    CloseHandle(file2);

    srand((unsigned)time(NULL) ^ GetCurrentProcessId());

    fprintf(stderr, "[parent] Enter lines; The end - Ctrl+Z and Enter\n");
    fflush(stderr);

    while ((line = read_line_from_stdin()) != NULL) {
        int to_first = (rand() % 100) < CHILD1_CHANCE;
        Child* target = to_first ? &child1 : &child2;
        size_t len = strlen(line);

        line[len] = '\n';
        send_to_child(target, line, len + 1);

        if (to_first) {
            sent1++;
        } else {
            sent2++;
        }

        fprintf(stderr, "[parent] line (%u symbols) -> %s\n", (unsigned)len, target->label);
        fflush(stderr);

        free(line);
    }

    finish_child(&child1);
    finish_child(&child2);

    if (WaitForSingleObject(child1.process, INFINITE) == WAIT_FAILED) {
        fail("WaitForSingleObject (child1)", "parent");
    }
    if (WaitForSingleObject(child2.process, INFINITE) == WAIT_FAILED) {
        fail("WaitForSingleObject (child2)", "parent");
    }

    if (!GetExitCodeProcess(child1.process, &code1)) {
        fail("GetExitCodeProcess (child1)", "parent");
    }
    if (!GetExitCodeProcess(child2.process, &code2)) {
        fail("GetExitCodeProcess (child2)", "parent");
    }

    fprintf(stderr, "[parent] sent: child1 = %lu, child2 = %lu (Overall %lu)\n", sent1, sent2, sent1 + sent2);
    fprintf(stderr, "[parent] child1 (PID=%lu) finished with code %lu\n", (unsigned long) child1.pid, (unsigned long) code1);
    fprintf(stderr, "[parent] child2 (PID=%lu) finished with code %lu\n", (unsigned long) child2.pid, (unsigned long) code2);
    fflush(stderr);

    close_child(&child1);
    close_child(&child2);
    free(name1);
    free(name2);
    name1 = NULL;
    name2 = NULL;

    return (code1 == 0 && code2 == 0) ? 0 : 1;
}
