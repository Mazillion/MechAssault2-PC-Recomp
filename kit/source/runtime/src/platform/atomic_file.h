/* atomic_file.h - write a host file so that a crash, a power cut or a full disk never leaves it half written.
 *
 * The pattern: write a temporary file in the same folder, flush it, then rename it over the file with
 * MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH). A reader sees the old file or the whole new one.
 * The flush matters: without it, a power cut just after the rename can leave the new name pointing at data that never
 * reached the disk (a zero-filled file). On any failure the temporary file is deleted and the old file is kept.
 *
 * Header-only (static functions), Win32, wide paths. The guest's saves go through the Xbox file layer instead
 * (kernel_file.c, "Atomic saves"). Tests: tests/game/atomic_file_test.c.
 *
 * A test may define ATOMIC_FILE_FAULT(stage) before including this file to fail a stage:
 *   1 = the write of the data, 2 = the flush, 3 = the rename. */
#ifndef ATOMIC_FILE_H
#define ATOMIC_FILE_H

#include <windows.h>
#include <wchar.h>
#include <stddef.h>

#ifndef ATOMIC_FILE_FAULT
#define ATOMIC_FILE_FAULT(stage) 0
#endif

/* The temporary name used for `path`: <path>.<pid>.tmp. 0 when it does not fit. */
static int atomic_file_temp_name(const wchar_t *path, wchar_t *temp, size_t capacity)
{
    return _snwprintf_s(temp, capacity, _TRUNCATE, L"%s.%lu.tmp", path, GetCurrentProcessId()) > 0;
}

/* Flushes `temp` to the disk and renames it over `path` (retrying briefly while a scanner holds either file).
 * Deletes `temp` when it fails. 1 = `path` is now the new file; 0 = `path` is unchanged (GetLastError says why). */
static int atomic_file_commit(const wchar_t *temp, const wchar_t *path)
{
    DWORD error = 0;
    int ok = 0;
    HANDLE f = CreateFileW(temp, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) { error = GetLastError(); DeleteFileW(temp); SetLastError(error); return 0; }
    ok = !ATOMIC_FILE_FAULT(2) && FlushFileBuffers(f);
    if (!ok) error = ATOMIC_FILE_FAULT(2) ? ERROR_DISK_FULL : GetLastError();
    CloseHandle(f);
    for (int attempt = 0; ok && attempt < 10; attempt++) {
        if (!ATOMIC_FILE_FAULT(3) && MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return 1;
        error = ATOMIC_FILE_FAULT(3) ? ERROR_ACCESS_DENIED : GetLastError();
        if (ATOMIC_FILE_FAULT(3) ||
            (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION)) break;
        Sleep(20);
    }
    DeleteFileW(temp);
    SetLastError(error);
    return 0;
}

/* Replaces `path` with `size` bytes of `data`. 1 = written; 0 = `path` is unchanged (GetLastError says why). */
static int atomic_file_write(const wchar_t *path, const void *data, size_t size)
{
    wchar_t temp[MAX_PATH + 32];
    const unsigned char *p = (const unsigned char *)data;
    DWORD error = 0;
    int ok = 1;
    HANDLE f;
    if (!atomic_file_temp_name(path, temp, sizeof temp / sizeof temp[0])) { SetLastError(ERROR_FILENAME_EXCED_RANGE); return 0; }
    f = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    while (ok && size) {
        DWORD piece = size > (1u << 24) ? (1u << 24) : (DWORD)size, put = 0;
        if (ATOMIC_FILE_FAULT(1)) { ok = 0; error = ERROR_DISK_FULL; break; }
        ok = WriteFile(f, p, piece, &put, NULL) && put == piece;
        if (!ok) error = GetLastError() ? GetLastError() : ERROR_WRITE_FAULT;
        p += piece; size -= piece;
    }
    CloseHandle(f);
    if (!ok) { DeleteFileW(temp); SetLastError(error); return 0; }
    return atomic_file_commit(temp, path);
}

/* Narrow paths in the A calls' code page (the code page the game's other narrow file calls use on this branch;
 * a UTF-8 build of host_path.h would use host_wide_of instead). 0 when it does not convert or fit. */
static int atomic_file_widen(const char *path, wchar_t *out, int capacity)
{
    return path && MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, path, -1, out, capacity) > 0;
}

#endif
