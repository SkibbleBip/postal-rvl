/*
 * Wii FST filesystem driver.
 *
 * The apploader has already loaded the game's FST into low-memory's FST
 * pointer (0x80000038).  Do not locate a partition or reload boot.bin/FST.
 * File data is read through IOS /dev/di; the USB Loader/cIOS boot path is
 * responsible for preparing the DATA partition and redirecting DI reads.
 * Full disclosure: AI wrote most of this because there's very little documentation
 * on correctly opening files via FST and the AI needed alot of strong-arming into
 * getting this into a usable state.
 */

#include "WiiFilesystemDriver.h"

#include <gccore.h>
#include <ogc/ios.h>
#include <ogc/mutex.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "WiiLogger.h"

#define FST_LOW_MEM_PTR       0x80000038u
#define FST_LOW_MEM_SIZE      0x8000003Cu
#define FST_ENTRY_SIZE        12u
#define FST_MAX_ENTRIES       8192u
#define FST_MAX_PATH          512u
#define FST_MAX_NAME          255u
#define DVD_IO_ALIGN          32u
#define DVD_STAGE_SIZE        4096u
#define IOCTL_DI_READ         0x71u

struct FstEntry {
    char path[FST_MAX_PATH];
    u32 parent;
    u32 next_index;       /* Directory end index; unused for files. */
    u64 file_offset;      /* Byte offset relative to the opened DATA partition. */
    u32 file_size;
    bool is_directory;
};

struct FstFileHandle {
    u32 entry_index;
    u32 position;
};

struct FstDirectoryHandle {
    u32 directory_index;
    u32 next_entry;
};

struct FstDirectoryStackEntry {
    u32 entry_index;
    u32 end_index;
};

static FstEntry *s_entries = NULL;
static u32 s_entry_count = 0;
static u32 s_file_count = 0;
static bool s_device_registered = false;
static s32 s_di_fd = -1;
static const char s_di_path[] __attribute__((aligned(32))) = "/dev/di";
static u32 s_di_input[8] __attribute__((aligned(32)));
static u32 s_read_mutex = 0;
static u8 s_dvd_stage[DVD_STAGE_SIZE] __attribute__((aligned(DVD_IO_ALIGN)));

static inline u32 read_be32(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) |
           ((u32)p[2] << 8) | (u32)p[3];
}

static inline u32 read_be24(const u8 *p)
{
    return ((u32)p[0] << 16) | ((u32)p[1] << 8) | (u32)p[2];
}

static void set_errno_value(struct _reent *r, int value)
{
    if (r)
        r->_errno = value;
}

static bool normalize_path(const char *input, char *output, size_t output_size)
{
    if (!input || !output || output_size == 0)
        return false;

    const char *p = strchr(input, ':');
    p = p ? p + 1 : input;
    size_t used = 0;
    output[0] = '\0';

    while (*p) {
        while (*p == '/' || *p == '\\')
            ++p;
        if (!*p)
            break;

        const char *component = p;
        while (*p && *p != '/' && *p != '\\')
            ++p;
        size_t length = (size_t)(p - component);

        if (length == 1 && component[0] == '.')
            continue;

        if (length == 2 && component[0] == '.' && component[1] == '.') {
            if (used) {
                while (used && output[used - 1] != '/')
                    --used;
                if (used)
                    --used;
                output[used] = '\0';
            }
            continue;
        }

        if (length == 0 || length >= output_size - used)
            return false;
        if (used) {
            if (used + 1 >= output_size)
                return false;
            output[used++] = '/';
        }
        if (length >= output_size - used)
            return false;
        memcpy(output + used, component, length);
        used += length;
        output[used] = '\0';
    }

    return true;
}

static const char *path_basename(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static int find_entry(const char *normalized)
{
    if (!normalized || !*normalized)
        return 0;

    for (u32 i = 1; i < s_entry_count; ++i) {
        if (strcmp(s_entries[i].path, normalized) == 0)
            return (int)i;
    }
    return -1;
}

static bool path_is_directory(const char *normalized, u32 *index_out)
{
    int index = find_entry(normalized);
    if (index == 0) {
        if (index_out)
            *index_out = 0;
        return true;
    }
    if (index < 0 || !s_entries[index].is_directory)
        return false;
    if (index_out)
        *index_out = (u32)index;
    return true;
}

static int parse_apploader_fst(void)
{
    const volatile u32 *lowmem_ptr = (const volatile u32 *)FST_LOW_MEM_PTR;
    const volatile u32 *lowmem_size = (const volatile u32 *)FST_LOW_MEM_SIZE;
    u32 fst_address = *lowmem_ptr;
    u32 fst_size = *lowmem_size;

    Log("[FST] Apploader FST pointer: 0x%08X, size: %u (0x%X)\n",
           fst_address, fst_size, fst_size);

    if (!fst_address || fst_size < FST_ENTRY_SIZE || fst_size > (32u * 1024u * 1024u)) {
        printf("[FST] Invalid low-memory FST pointer or size\n");
        return -1;
    }

    const u8 *fst = (const u8 *)(uintptr_t)fst_address;
    u32 count = read_be32(fst + 8);
    u64 table_bytes64 = (u64)count * FST_ENTRY_SIZE;

    if (count < 1 || count > FST_MAX_ENTRIES || table_bytes64 > fst_size) {
        Log(LOG_TYPE::LOG_ERROR, "[FST] Invalid FST entry count: %u\n", count);
        return -1;
    }

    u32 table_bytes = (u32)table_bytes64;
    const char *strings = (const char *)(fst + table_bytes);
    u32 strings_size = fst_size - table_bytes;

    /* Entry zero must be the root directory and its end index is total count. */
    u32 root_type_name = read_be32(fst);
    u32 root_parent = read_be32(fst + 4);
    u32 root_end = read_be32(fst + 8);
    if (!(root_type_name & 0x01000000u) || root_parent != 0 || root_end != count) {
        Log(LOG_TYPE::LOG_ERROR, "[FST] Invalid root directory entry");
        return -1;
    }

    FstEntry *entries = (FstEntry *)calloc(count, sizeof(FstEntry));
    if (!entries) {
        Log(LOG_TYPE::LOG_ERROR, "[FST] Could not allocate %u FST entries\n", count);
        return -1;
    }

    entries[0].path[0] = '\0';
    entries[0].parent = 0;
    entries[0].next_index = count;
    entries[0].is_directory = true;

    FstDirectoryStackEntry stack[64];
    u32 depth = 0;
    stack[depth].entry_index = 0;
    stack[depth].end_index = count;
    ++depth;

    u32 files = 0;
    for (u32 i = 1; i < count; ++i) {
        while (depth > 1 && i >= stack[depth - 1].end_index)
            --depth;
        if (depth == 0) {
            free(entries);
            Log(LOG_TYPE::LOG_ERROR, "[FST] Directory stack underflow at entry %u\n", i);
            return -1;
        }

        const u8 *raw = fst + (i * FST_ENTRY_SIZE);
        u32 type_name = read_be32(raw);
        u32 name_offset = type_name & 0x00FFFFFFu;
        bool is_directory = (type_name & 0x01000000u) != 0;
        u32 field2 = read_be32(raw + 4);
        u32 field3 = read_be32(raw + 8);
        u32 parent = stack[depth - 1].entry_index;

        if (name_offset >= strings_size) {
            free(entries);
            Log(LOG_TYPE::LOG_ERROR, "[FST] Invalid name offset at entry %u\n", i);
            return -1;
        }

        const char *name = strings + name_offset;
        size_t remaining = strings_size - name_offset;
        const char *terminator = (const char *)memchr(name, '\0', remaining);
        if (!terminator || terminator == name) {
            Log(LOG_TYPE::LOG_ERROR, "[FST] Invalid name string at entry %u\n", i);
            Log(LOG_TYPE::LOG_ERROR, "[FST]   FST address:       0x%08X\n", fst_address);
            Log(LOG_TYPE::LOG_ERROR, "[FST]   FST size:          %u\n", fst_size);
            Log(LOG_TYPE::LOG_ERROR, "[FST]   Entry count:       %u\n", count);
            Log(LOG_TYPE::LOG_ERROR, "[FST]   Table bytes:       %u\n", table_bytes);
            Log(LOG_TYPE::LOG_ERROR, "[FST]   String table size: %u\n", strings_size);
            Log(LOG_TYPE::LOG_ERROR, "[FST]   Name offset:       0x%06X\n", name_offset);
            Log(LOG_TYPE::LOG_ERROR, "[FST]   Remaining bytes:   %u\n", (u32)remaining);
            Log(LOG_TYPE::LOG_ERROR, "[FST]   Raw entry:");

            free(entries);
            return -1;
        }
        size_t name_length = (size_t)(terminator - name);
        if (name_length > FST_MAX_NAME) {
            free(entries);
            Log(LOG_TYPE::LOG_ERROR, "[FST] Name too long at entry %u\n", i);
            return -1;
        }

        FstEntry *entry = &entries[i];
        entry->parent = parent;
        entry->is_directory = is_directory;

        int written;
        if (parent == 0)
            written = snprintf(entry->path, sizeof(entry->path), "%s", name);
        else
            written = snprintf(entry->path, sizeof(entry->path), "%s/%s",
                               entries[parent].path, name);
        if (written < 0 || (size_t)written >= sizeof(entry->path)) {
            free(entries);
            Log(LOG_TYPE::LOG_ERROR, "[FST] Full path too long at entry %u", i);
            return -1;
        }

        if (is_directory) {
            if (field2 != parent || field3 <= i || field3 > count || depth >= 64) {
                free(entries);
                Log(LOG_TYPE::LOG_ERROR, "[FST] Invalid directory bounds at entry %u", i);
                return -1;
            }
            entry->next_index = field3;
            stack[depth].entry_index = i;
            stack[depth].end_index = field3;
            ++depth;
        } else {
            /* Wii FST file offsets are stored in 4-byte words. */
            entry->file_offset = ((u64)field2) << 2;
            entry->file_size = field3;
            ++files;
        }
    }

    free(s_entries);
    s_entries = entries;
    s_entry_count = count;
    s_file_count = files;

    Log("[FST] Indexed %u entries (%u files, %u directories)\n",
           s_entry_count, s_file_count, s_entry_count - s_file_count);
    return 0;
}

/*
 * Read arbitrary bytes from the already-open DATA partition.
 *
 * Do not call DVD_Mount()/DI_Mount(): the USB loader/cIOS has already opened
 * the DATA partition.  The cIOS DIP layer services IOS /dev/di reads from the
 * WBFS image.  This is the same low-level 0x71 read ioctl used by libdi's
 * DI_Read(), but it deliberately avoids libdi's physical-drive init/mount
 * state machine.
 */
static ssize_t read_partition_bytes_unlocked(u64 offset, void *destination, size_t length)
{
    if ((!destination && length) || s_di_fd < 0)
        return -1;
    if (!length)
        return 0;

    u8 *output = (u8 *)destination;
    size_t completed = 0;

    while (completed < length) {
        u64 position = offset + completed;
        u64 aligned_position = position & ~((u64)DVD_IO_ALIGN - 1u);
        u32 within = (u32)(position - aligned_position);
        size_t remaining = length - completed;
        u32 chunk = (u32)(remaining > (DVD_STAGE_SIZE - within)
                              ? (DVD_STAGE_SIZE - within) : remaining);
        u32 read_length = (within + chunk + (DVD_IO_ALIGN - 1u)) & ~(DVD_IO_ALIGN - 1u);

        if (read_length > DVD_STAGE_SIZE || (aligned_position & 3u) ||
            (aligned_position >> 2) > 0xFFFFFFFFu)
            return completed ? (ssize_t)completed : -1;

        memset(s_di_input, 0, sizeof(s_di_input));
        s_di_input[0] = IOCTL_DI_READ << 24;
        s_di_input[1] = read_length;
        /* IOCTL_DI_READ's offset argument is expressed in 4-byte words. */
        s_di_input[2] = (u32)(aligned_position >> 2);
        memset(s_dvd_stage, 0, read_length);

        s32 result = IOS_Ioctl(s_di_fd, IOCTL_DI_READ,
                               s_di_input, sizeof(s_di_input),
                               s_dvd_stage, read_length);
        if (result != 1) {
            Log(LOG_TYPE::LOG_ERROR, "[FST] /dev/di read failed: IOS_Ioctl=%d offset=0x%llX len=%u\n",
                   result, (unsigned long long)aligned_position, read_length);
            return completed ? (ssize_t)completed : -1;
        }

        memcpy(output + completed, s_dvd_stage + within, chunk);
        completed += chunk;
    }

    return (ssize_t)completed;
}

static ssize_t read_partition_bytes(u64 offset, void *destination, size_t length)
{
    if (!length)
        return 0;
    if (!s_read_mutex)
        return -1;

    LWP_MutexLock(s_read_mutex);
    ssize_t result = read_partition_bytes_unlocked(offset, destination, length);
    LWP_MutexUnlock(s_read_mutex);
    return result;
}

static int fst_open_r(struct _reent *r, void *file_struct,
                      const char *path, int flags, int mode)
{
    (void)mode;
    if ((flags & O_ACCMODE) != O_RDONLY ||
        (flags & (O_CREAT | O_TRUNC | O_APPEND))) {
        set_errno_value(r, EROFS);
        return -1;
    }

    char normalized[FST_MAX_PATH];
    if (!normalize_path(path, normalized, sizeof(normalized))) {
        set_errno_value(r, ENAMETOOLONG);
        return -1;
    }

    if (path_is_directory(normalized, NULL)) {
        set_errno_value(r, EISDIR);
        return -1;
    }

    int index = find_entry(normalized);
    if (index < 0 || s_entries[index].is_directory) {
        set_errno_value(r, ENOENT);
        return -1;
    }

    FstFileHandle *handle = (FstFileHandle *)file_struct;
    handle->entry_index = (u32)index;
    handle->position = 0;
    return 0;
}

static int fst_close_r(struct _reent *r, void *file_struct)
{
    (void)r;
    FstFileHandle *handle = (FstFileHandle *)file_struct;
    if (handle) {
        handle->entry_index = 0;
        handle->position = 0;
    }
    return 0;
}

static ssize_t fst_read_r(struct _reent *r, void *file_struct, char *buffer, size_t length)
{
    FstFileHandle *handle = (FstFileHandle *)file_struct;
    if (!handle || handle->entry_index >= s_entry_count ||
        s_entries[handle->entry_index].is_directory) {
        set_errno_value(r, EBADF);
        return -1;
    }
    if (!buffer && length) {
        set_errno_value(r, EFAULT);
        return -1;
    }

    const FstEntry *entry = &s_entries[handle->entry_index];
    if (!length || handle->position >= entry->file_size)
        return 0;

    u32 available = entry->file_size - handle->position;
    size_t requested = length < available ? length : available;
    ssize_t result = read_partition_bytes(entry->file_offset + handle->position,
                                          buffer, requested);
    if (result < 0) {
        set_errno_value(r, EIO);
        return -1;
    }
    handle->position += (u32)result;
    return result;
}

static off_t fst_seek_r(struct _reent *r, void *file_struct, off_t offset, int whence)
{
    FstFileHandle *handle = (FstFileHandle *)file_struct;
    if (!handle || handle->entry_index >= s_entry_count ||
        s_entries[handle->entry_index].is_directory) {
        set_errno_value(r, EBADF);
        return (off_t)-1;
    }

    const FstEntry *entry = &s_entries[handle->entry_index];
    s64 base = 0;
    if (whence == SEEK_SET)
        base = 0;
    else if (whence == SEEK_CUR)
        base = handle->position;
    else if (whence == SEEK_END)
        base = entry->file_size;
    else {
        set_errno_value(r, EINVAL);
        return (off_t)-1;
    }

    s64 target = base + (s64)offset;
    if (target < 0 || target > entry->file_size) {
        set_errno_value(r, EINVAL);
        return (off_t)-1;
    }
    handle->position = (u32)target;
    return (off_t)handle->position;
}

static void fill_stat(const FstEntry *entry, struct stat *st)
{
    memset(st, 0, sizeof(*st));
    st->st_nlink = 1;
    if (entry->is_directory) {
        st->st_mode = S_IFDIR | S_IRUSR | S_IXUSR |
                      S_IRGRP | S_IXGRP | S_IROTH | S_IXOTH;
    } else {
        st->st_mode = S_IFREG | S_IRUSR | S_IRGRP | S_IROTH;
        st->st_size = (off_t)entry->file_size;
    }
}

static int fst_fstat_r(struct _reent *r, void *file_struct, struct stat *st)
{
    FstFileHandle *handle = (FstFileHandle *)file_struct;
    if (!handle || handle->entry_index >= s_entry_count || !st) {
        set_errno_value(r, EBADF);
        return -1;
    }
    fill_stat(&s_entries[handle->entry_index], st);
    return 0;
}

static int fst_stat_r(struct _reent *r, const char *path, struct stat *st)
{
    if (!st) {
        set_errno_value(r, EFAULT);
        return -1;
    }
    char normalized[FST_MAX_PATH];
    if (!normalize_path(path, normalized, sizeof(normalized))) {
        set_errno_value(r, ENAMETOOLONG);
        return -1;
    }
    int index = find_entry(normalized);
    if (index < 0) {
        set_errno_value(r, ENOENT);
        return -1;
    }
    fill_stat(&s_entries[index], st);
    return 0;
}

static int fst_chdir_r(struct _reent *r, const char *path)
{
    char normalized[FST_MAX_PATH];
    if (!normalize_path(path, normalized, sizeof(normalized))) {
        set_errno_value(r, ENAMETOOLONG);
        return -1;
    }
    if (!path_is_directory(normalized, NULL)) {
        set_errno_value(r, ENOTDIR);
        return -1;
    }
    return 0;
}

static DIR_ITER *fst_diropen_r(struct _reent *r, DIR_ITER *dir_state, const char *path)
{
    char normalized[FST_MAX_PATH];
    u32 directory_index;
    if (!normalize_path(path, normalized, sizeof(normalized))) {
        set_errno_value(r, ENAMETOOLONG);
        return NULL;
    }
    if (!path_is_directory(normalized, &directory_index)) {
        set_errno_value(r, ENOENT);
        return NULL;
    }

    FstDirectoryHandle *handle = (FstDirectoryHandle *)dir_state->dirStruct;
    handle->directory_index = directory_index;
    handle->next_entry = directory_index + 1;
    return dir_state;
}

static int fst_dirreset_r(struct _reent *r, DIR_ITER *dir_state)
{
    (void)r;
    FstDirectoryHandle *handle = (FstDirectoryHandle *)dir_state->dirStruct;
    handle->next_entry = handle->directory_index + 1;
    return 0;
}

static int fst_dirnext_r(struct _reent *r, DIR_ITER *dir_state,
                         char *filename, struct stat *st)
{
    if (!filename || !st) {
        set_errno_value(r, EFAULT);
        return -1;
    }

    FstDirectoryHandle *handle = (FstDirectoryHandle *)dir_state->dirStruct;
    while (handle->next_entry < s_entry_count) {
        u32 index = handle->next_entry++;
        const FstEntry *entry = &s_entries[index];
        if (entry->parent != handle->directory_index)
            continue;

        const char *name = path_basename(entry->path);
        size_t length = strlen(name);
        if (length > FST_MAX_NAME) {
            set_errno_value(r, ENAMETOOLONG);
            return -1;
        }
        memcpy(filename, name, length + 1);
        fill_stat(entry, st);
        return 0;
    }

    set_errno_value(r, ENOENT);
    return -1;
}

static int fst_dirclose_r(struct _reent *r, DIR_ITER *dir_state)
{
    (void)r;
    FstDirectoryHandle *handle = (FstDirectoryHandle *)dir_state->dirStruct;
    handle->directory_index = 0;
    handle->next_entry = 0;
    return 0;
}

static const devoptab_t s_fst_devoptab = {
    .name         = "fst",
    .structSize   = sizeof(FstFileHandle),
    .open_r       = fst_open_r,
    .close_r      = fst_close_r,
    .write_r      = NULL,
    .read_r       = fst_read_r,
    .seek_r       = fst_seek_r,
    .fstat_r      = fst_fstat_r,
    .stat_r       = fst_stat_r,
    .link_r       = NULL,
    .unlink_r     = NULL,
    .chdir_r      = fst_chdir_r,
    .rename_r     = NULL,
    .mkdir_r      = NULL,
    .dirStateSize = sizeof(FstDirectoryHandle),
    .diropen_r    = fst_diropen_r,
    .dirreset_r   = fst_dirreset_r,
    .dirnext_r    = fst_dirnext_r,
    .dirclose_r   = fst_dirclose_r,
    .statvfs_r    = NULL,
    .ftruncate_r  = NULL,
    .fsync_r      = NULL,
    .deviceData   = NULL,
    .chmod_r      = NULL,
    .fchmod_r     = NULL,
};

int Init_WiiFileSystemOps(void)
{
    Log("[FST] Initializing filesystem from apploader memory...");

    if (parse_apploader_fst() != 0)
        return -1;

    if (!s_read_mutex) {
        s32 mutex_result = LWP_MutexInit(&s_read_mutex, false);
        if (mutex_result < 0) {
            Log(LOG_TYPE::LOG_ERROR, "[FST] Failed to create disc-read mutex: %d", mutex_result);
            return -1;
        }
    }

    if (s_di_fd < 0) {
        s_di_fd = IOS_Open(s_di_path, 2);
        if (s_di_fd < 0) {
            Log(LOG_TYPE::LOG_ERROR, "[FST] IOS_Open(/dev/di) failed: %d", s_di_fd);
            return -1;
        }
        Log("[FST] Opened /dev/di handle %d\n", s_di_fd);
    }

    if (!s_device_registered) {
        int slot = AddDevice(&s_fst_devoptab);
        if (slot < 0) {
            Log(LOG_TYPE::LOG_ERROR, "[FST] AddDevice(fst) failed: %d", slot);
            return -1;
        }
        s_device_registered = true;
    }

    Log("[FST] Filesystem ready: fst:/ (%u entries, %u files)\n",
           s_entry_count, s_file_count);
    return 0;
}
