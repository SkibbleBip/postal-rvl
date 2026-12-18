



#include "WiiFilesystemDriver.h"


#include <errno.h>
#include <fcntl.h>
#include <gccore.h>
#include <ogc/dvd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <new>

/* Set to 2 if FST file offsets are stored as 32-bit word offsets (offset * 4),
 * or 0 if already stored as byte offsets. Verify with `wit DUMP` and Dolphin. */
#ifndef FST_OFFSET_SHIFT
#define FST_OFFSET_SHIFT 2
#endif

#ifndef FST_MAX_FILES
#define FST_MAX_FILES 2048
#endif

#ifndef FST_MAX_PATH
#define FST_MAX_PATH 256
#endif

#define DVD_ALIGN 32
#define DVD_STAGE_SIZE 4096

typedef struct {
    char path[FST_MAX_PATH];
    u64 disc_offset; /* Byte offset on disc/partition */
    u32 size;        /* File size in bytes */
} FstFileRecord;

typedef struct {
    const FstFileRecord *file;
    u32 cursor;
} FstOpenFile;


class WiiDevoptabClass{
private:
        static inline int m_error = 0;
public:
        WiiDevoptabClass(void);
        ~WiiDevoptabClass(void);
        int getError(void) { return m_error; }

};

FstFileRecord g_files[FST_MAX_FILES];
u32 g_file_count = 0;
u8 g_dvd_stage[DVD_STAGE_SIZE] __attribute__((aligned(DVD_ALIGN)));
bool g_dvd_ready = false;

static WiiDevoptabClass *s_wiiDevoptabClass = nullptr;
alignas(WiiDevoptabClass) static uint8_t s_WiiDevoptabClassBuff[sizeof(WiiDevoptabClass)] = {0};


int Init_WiiFileSystemOps(void) {
        s_wiiDevoptabClass = new(s_WiiDevoptabClassBuff) WiiDevoptabClass();

        return s_wiiDevoptabClass->getError();
}




/* Big-endian readers for PowerPC/Wii FST structures */
static inline u32 read_be32(const u8 *p) {
    return ((u32)p[0] << 24) |
           ((u32)p[1] << 16) |
           ((u32)p[2] << 8)  |
           ((u32)p[3]);
}

static inline u32 read_be24(const u8 *p) {
    return ((u32)p[0] << 16) |
           ((u32)p[1] << 8)  |
           ((u32)p[2]);
}

static const char *normalize_lookup_path(const char *raw_path) {
    if (!raw_path) return NULL;
    const char *colon = strchr(raw_path, ':');
    const char *p = colon ? (colon + 1) : raw_path;
    while (*p == '/') {
        p++;
    }
    return (*p != '\0') ? p : NULL;
}

static const FstFileRecord *fst_find_file(const char *path) {
    const char *norm = normalize_lookup_path(path);
    if (!norm) return NULL;

    for (u32 i = 0; i < g_file_count; i++) {
        if (strcmp(g_files[i].path, norm) == 0) {
            return &g_files[i];
        }
    }
    return NULL;
}

/* Parses a Wii FST binary image (12-byte entries followed by string table).
 * Builds flat relative paths like "levels/world1.bin" -> (disc_offset, size). */
static int parse_fst_table(const u8 *fst_buf, u32 fst_size, u64 base_offset) {
    if (!fst_buf || fst_size < 12) return -1;

    u32 num_entries = read_be32(fst_buf + 8);
    if (num_entries == 0) return -1;

    u64 entries_bytes = (u64)num_entries * 12ULL;
    if (entries_bytes > fst_size) return -1;

    const char *str_table = (const char *)(fst_buf + entries_bytes);
    u32 str_table_max = fst_size - (u32)entries_bytes;

    /* Stack of active directory prefixes indexed by end_entry_index */
    typedef struct {
        char prefix[FST_MAX_PATH];
        u32 end_index;
    } DirScope;

    DirScope dir_stack[64];
    int dir_depth = 0;

    g_file_count = 0;

    for (u32 i = 1; i < num_entries; i++) {
        while (dir_depth > 0 && i >= dir_stack[dir_depth - 1].end_index) {
            dir_depth--;
        }

        const u8 *ent = fst_buf + ((u64)i * 12ULL);
        u8 flags = ent[0];
        u32 name_off = read_be24(ent + 1);
        u32 field2 = read_be32(ent + 4);
        u32 field3 = read_be32(ent + 8);

        if (name_off >= str_table_max) return -1;
        const char *name = str_table + name_off;

        char full_path[FST_MAX_PATH];
        const char *parent_prefix = (dir_depth > 0) ? dir_stack[dir_depth - 1].prefix : "";
        int written = snprintf(full_path, sizeof(full_path), "%s%s", parent_prefix, name);
        if (written < 0 || (size_t)written >= sizeof(full_path)) {
            return -1;
        }

        if (flags & 0x01) {
            /* Directory: field2 = parent index, field3 = end entry index */
            if (dir_depth < 64) {
                int dlen = snprintf(dir_stack[dir_depth].prefix,
                                    sizeof(dir_stack[dir_depth].prefix),
                                    "%s/", full_path);
                if (dlen > 0 && (size_t)dlen < sizeof(dir_stack[dir_depth].prefix)) {
                    dir_stack[dir_depth].end_index = field3;
                    dir_depth++;
                }
            }
        } else {
            /* File: field2 = file offset, field3 = file byte size */
            if (g_file_count >= FST_MAX_FILES) return -1;

            u64 raw_file_off = ((u64)field2) << FST_OFFSET_SHIFT;
            FstFileRecord *rec = &g_files[g_file_count++];
            strncpy(rec->path, full_path, sizeof(rec->path) - 1);
            rec->path[sizeof(rec->path) - 1] = '\0';
            rec->disc_offset = base_offset + raw_file_off;
            rec->size = field3;
        }
    }

    return 0;
}

/* Low-level aligned DVD read helper */
static int dvd_read_aligned_block(void *aligned_dst, s32 len, s64 byte_offset) {
    if (!g_dvd_ready) return -1;
    dvdcmdblk cmd_block = {};
    s32 ret = DVD_ReadPrio(&cmd_block, aligned_dst, len, byte_offset, 2);
    return (ret == len) ? 0 : -1;
}

/* Streaming read of arbitrary byte range from disc using 32-byte aligned staging */
static ssize_t dvd_read_stream(u64 disc_pos, void *dst, size_t len) {
    u8 *out = (u8 *)dst;
    size_t total_read = 0;

    while (total_read < len) {
        u64 cur_pos = disc_pos + total_read;
        u64 aligned_pos = cur_pos & ~((u64)(DVD_ALIGN - 1));
        u32 within_block = (u32)(cur_pos - aligned_pos);

        size_t remaining_req = len - total_read;
        u32 max_from_block = DVD_STAGE_SIZE - within_block;
        u32 chunk = (remaining_req < max_from_block) ? (u32)remaining_req : max_from_block;

        u32 read_len = (within_block + chunk + (DVD_ALIGN - 1)) & ~((u32)(DVD_ALIGN - 1));
        if (read_len > DVD_STAGE_SIZE) {
            read_len = DVD_STAGE_SIZE;
            chunk = read_len - within_block;
        }

        if (dvd_read_aligned_block(g_dvd_stage, (s32)read_len, (s64)aligned_pos) != 0) {
            return (total_read > 0) ? (ssize_t)total_read : -1;
        }

        memcpy(out + total_read, g_dvd_stage + within_block, chunk);
        total_read += chunk;
    }

    return (ssize_t)total_read;
}

/* devoptab_t callbacks */
static int fst_open_r(struct _reent *r, void *fileStruct, const char *path, int flags, int mode) {
    (void)mode;
    int accmode = flags & O_ACCMODE;
    if (accmode != O_RDONLY || (flags & (O_WRONLY | O_RDWR | O_APPEND | O_CREAT | O_TRUNC))) {
        r->_errno = EROFS;
        return -1;
    }

    const FstFileRecord *rec = fst_find_file(path);
    if (!rec) {
        r->_errno = ENOENT;
        return -1;
    }

    FstOpenFile *handle = (FstOpenFile *)fileStruct;
    handle->file = rec;
    handle->cursor = 0;
    return 0;
}

static int fst_close_r(struct _reent *r, void *fd) {
    (void)r;
    FstOpenFile *handle = (FstOpenFile *)fd;
    if (handle) {
        handle->file = NULL;
        handle->cursor = 0;
    }
    return 0;
}

static ssize_t fst_read_r(struct _reent *r, void *fd, char *ptr, size_t len) {
    FstOpenFile *handle = (FstOpenFile *)fd;
    if (!handle || !handle->file) {
        r->_errno = EBADF;
        return -1;
    }
    if (!ptr) {
        r->_errno = EFAULT;
        return -1;
    }

    u32 file_size = handle->file->size;
    if (handle->cursor >= file_size || len == 0) {
        return 0;
    }

    u32 avail = file_size - handle->cursor;
    size_t to_read = (len < avail) ? len : (size_t)avail;

    u64 disc_pos = handle->file->disc_offset + handle->cursor;
    ssize_t nread = dvd_read_stream(disc_pos, ptr, to_read);
    if (nread < 0) {
        r->_errno = EIO;
        return -1;
    }

    handle->cursor += (u32)nread;
    return nread;
}

static off_t fst_seek_r(struct _reent *r, void *fd, off_t pos, int dir) {
    FstOpenFile *handle = (FstOpenFile *)fd;
    if (!handle || !handle->file) {
        r->_errno = EBADF;
        return -1;
    }

    s64 base = 0;
    switch (dir) {
        case SEEK_SET:
            base = 0;
            break;
        case SEEK_CUR:
            base = (s64)handle->cursor;
            break;
        case SEEK_END:
            base = (s64)handle->file->size;
            break;
        default:
            r->_errno = EINVAL;
            return -1;
    }

    s64 target = base + (s64)pos;
    if (target < 0 || target > (s64)handle->file->size) {
        r->_errno = EINVAL;
        return -1;
    }

    handle->cursor = (u32)target;
    return (off_t)handle->cursor;
}

static int fst_fstat_r(struct _reent *r, void *fd, struct stat *st) {
    FstOpenFile *handle = (FstOpenFile *)fd;
    if (!handle || !handle->file || !st) {
        r->_errno = EBADF;
        return -1;
    }

    memset(st, 0, sizeof(*st));
    st->st_size = (off_t)handle->file->size;
    st->st_mode = S_IFREG | S_IRUSR | S_IRGRP | S_IROTH;
    return 0;
}

static int fst_stat_r(struct _reent *r, const char *path, struct stat *st) {
    if (!st) {
        r->_errno = EFAULT;
        return -1;
    }

    const FstFileRecord *rec = fst_find_file(path);
    if (!rec) {
        r->_errno = ENOENT;
        return -1;
    }

    memset(st, 0, sizeof(*st));
    st->st_size = (off_t)rec->size;
    st->st_mode = S_IFREG | S_IRUSR | S_IRGRP | S_IROTH;
    return 0;
}

static const devoptab_t g_fst_devoptab = {
    .name         = "fst",
    .structSize   = sizeof(FstOpenFile),
    .open_r       = fst_open_r,
    .close_r      = fst_close_r,
    .write_r      = NULL,
    .read_r       = fst_read_r,
    .seek_r       = fst_seek_r,
    .fstat_r      = fst_fstat_r,
    .stat_r       = fst_stat_r,
    .link_r       = NULL,
    .unlink_r     = NULL,
    .chdir_r      = NULL,
    .rename_r     = NULL,
    .mkdir_r      = NULL,
    .dirStateSize = 0,
    .diropen_r    = NULL,
    .dirreset_r   = NULL,
    .dirnext_r    = NULL,
    .dirclose_r   = NULL,
    .statvfs_r    = NULL,
    .ftruncate_r  = NULL,
    .fsync_r      = NULL,
    .deviceData   = NULL,
    .chmod_r      = NULL,
    .fchmod_r     = NULL,
};


WiiDevoptabClass::WiiDevoptabClass(void) {
        int slot = AddDevice(&g_fst_devoptab);
        m_error =  (slot >= 0) ? 0 : -1;
}

WiiDevoptabClass::~WiiDevoptabClass(void) {
        /// @todo
}
