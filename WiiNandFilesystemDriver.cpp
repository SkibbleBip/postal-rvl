#include "WiiNandFilesystemDriver.h"
#include "WiiNand.h"

#include <errno.h>
#include <fcntl.h>
#include <ogc/ipc.h>
#include <ogc/isfs.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <unistd.h>
#include <reent.h>
#include <new>
#include <stdint.h>
#include <time.h>
#include <stdio.h>
#include <string.h>

#ifndef NAND_PATH_MAX
#define NAND_PATH_MAX ISFS_MAXPATH
#endif

struct NandOpenFile {
    s32 fd;
    int flags;
    char path[ISFS_MAXPATH];
};

struct NandTimeRecord {
    uint32_t magic;
    int64_t unixTime;
};

static const uint32_t NAND_TIME_RECORD_MAGIC = 0x4E544D31; /* "NTM1" */
static const char *NAND_METADATA_DIRECTORY = ".nand_metadata";

class WiiNandDevoptabClass {
private:
    int m_error;
public:
    WiiNandDevoptabClass();
    ~WiiNandDevoptabClass();
    int getError() const { return m_error; }
};

static bool nand_normalize_path(const char *input, char *output, size_t outputSize)
{
    if (!input || !output || outputSize == 0)
        return false;

    const char *p = input;
    if (strncmp(p, "nand:", 5) == 0)
        p += 5;
    while (*p == '/' || *p == '\\')
        ++p;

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
            if (used == 0)
                return false; // Do not allow escaping the NAND device root.
            while (used && output[used - 1] != '/')
                --used;
            if (used)
                --used;
            output[used] = '\0';
            continue;
        }

        if (used) {
            if (used + 1 >= outputSize)
                return false;
            output[used++] = '/';
        }
        if (length >= outputSize - used)
            return false;
        memcpy(output + used, component, length);
        used += length;
        output[used] = '\0';
    }

    return true;
}

static bool nand_make_path(const char *devicePath, char *fullPath, size_t fullPathSize)
{
    char relative[NAND_PATH_MAX];
    if (!nand_normalize_path(devicePath, relative, sizeof(relative)))
        return false;

    const char *root = WiiNand::getSaveDir();
    int written = relative[0]
        ? snprintf(fullPath, fullPathSize, "%s/%s", root, relative)
        : snprintf(fullPath, fullPathSize, "%s", root);

    return written >= 0 && (size_t)written < fullPathSize &&
           strlen(fullPath) < ISFS_MAXPATH;
}

/*
 * ISFS does not expose file timestamps. Keep them in small sidecar records
 * under data/.nand_metadata. The key is a hash of the complete NAND path,
 * so equal filenames in different directories do not share timestamps.
 */
static uint32_t nand_path_hash(const char *path)
{
    uint32_t hash = 2166136261u; /* FNV-1a */
    while (*path) {
        hash ^= (uint8_t)*path++;
        hash *= 16777619u;
    }
    return hash;
}

static bool nand_make_metadata_path(const char *fullPath, char *metadataPath,
                                    size_t metadataPathSize)
{
    char directory[ISFS_MAXPATH];
    int dirLength = snprintf(directory, sizeof(directory), "%s/%s",
                             WiiNand::getSaveDir(), NAND_METADATA_DIRECTORY);
    if (dirLength < 0 || (size_t)dirLength >= sizeof(directory))
        return false;

    int length = snprintf(metadataPath, metadataPathSize, "%s/%08lx.meta",
                          directory, (unsigned long)nand_path_hash(fullPath));
    return length >= 0 && (size_t)length < metadataPathSize &&
           (size_t)length < ISFS_MAXPATH;
}

static bool nand_ensure_metadata_directory(void)
{
    char directory[ISFS_MAXPATH];
    int length = snprintf(directory, sizeof(directory), "%s/%s",
                          WiiNand::getSaveDir(), NAND_METADATA_DIRECTORY);
    if (length < 0 || (size_t)length >= sizeof(directory))
        return false;

    s32 result = WiiNand::PostalCreateNandDirectory(directory);
    return result >= 0;
}

static bool nand_store_timestamp(const char *fullPath, time_t timestamp)
{
    if (!fullPath || timestamp < (time_t)946684800) /* 2000-01-01: reject unset RTC */
        return false;

    if (!nand_ensure_metadata_directory())
        return false;

    char metadataPath[ISFS_MAXPATH];
    if (!nand_make_metadata_path(fullPath, metadataPath, sizeof(metadataPath)))
        return false;

    if (WiiNand::FileExists(metadataPath)) {
        if (WiiNand::DeleteFile(metadataPath) < 0)
            return false;
    }

    if (WiiNand::CreateFile(metadataPath) < 0)
        return false;

    s32 fd = WiiNand::Open(metadataPath, ISFS_OPEN_WRITE);
    if (fd < 0) {
        WiiNand::DeleteFile(metadataPath);
        return false;
    }

    NandTimeRecord record;
    record.magic = NAND_TIME_RECORD_MAGIC;
    record.unixTime = (int64_t)timestamp;
    s32 written = WiiNand::Write(fd, &record, sizeof(record));
    s32 closeResult = WiiNand::Close(fd);

    if (written != (s32)sizeof(record) || closeResult < 0) {
        WiiNand::DeleteFile(metadataPath);
        return false;
    }
    return true;
}

static time_t nand_load_timestamp(const char *fullPath)
{
    char metadataPath[ISFS_MAXPATH];
    if (!nand_make_metadata_path(fullPath, metadataPath, sizeof(metadataPath)))
        return (time_t)0;

    s32 fd = WiiNand::Open(metadataPath, ISFS_OPEN_READ);
    if (fd >= 0) {
        NandTimeRecord record;
        s32 bytesRead = WiiNand::Read(fd, &record, sizeof(record));
        WiiNand::Close(fd);
        if (bytesRead == (s32)sizeof(record) &&
            record.magic == NAND_TIME_RECORD_MAGIC &&
            record.unixTime >= 946684800)
            return (time_t)record.unixTime;
    }

    /* Existing saves made before sidecar support get a one-time timestamp. */
    time_t now = time(NULL);
    if (now >= (time_t)946684800) {
        nand_store_timestamp(fullPath, now);
        return now;
    }
    return (time_t)0;
}

static void nand_remove_timestamp(const char *fullPath)
{
    char metadataPath[ISFS_MAXPATH];
    if (nand_make_metadata_path(fullPath, metadataPath, sizeof(metadataPath)) &&
        WiiNand::FileExists(metadataPath))
        WiiNand::DeleteFile(metadataPath);
}

static void nand_rename_timestamp(const char *oldFullPath, const char *newFullPath)
{
    char oldMetadataPath[ISFS_MAXPATH];
    char newMetadataPath[ISFS_MAXPATH];
    if (!nand_make_metadata_path(oldFullPath, oldMetadataPath, sizeof(oldMetadataPath)) ||
        !nand_make_metadata_path(newFullPath, newMetadataPath, sizeof(newMetadataPath)))
        return;

    if (WiiNand::FileExists(oldMetadataPath)) {
        if (WiiNand::FileExists(newMetadataPath))
            WiiNand::DeleteFile(newMetadataPath);
        WiiNand::RenameFile(oldMetadataPath, newMetadataPath);
    }
}

static int nand_errno_from_isfs(s32 result)
{
    if (result >= 0)
        return 0;
    if (result == ISFS_ENOMEM)
        return ENOMEM;
    if (result == ISFS_EINVAL)
        return EINVAL;
    /* IOS error values vary by operation; avoid misclassifying them. */
    return EIO;
}

static int nand_open_r(struct _reent *r, void *fileStruct,
                       const char *path, int flags, int mode)
{
    (void)mode;
    if (!fileStruct || !path) {
        r->_errno = EINVAL;
        return -1;
    }

    char fullPath[ISFS_MAXPATH];
    if (!nand_make_path(path, fullPath, sizeof(fullPath))) {
        r->_errno = ENAMETOOLONG;
        return -1;
    }

    const int access = flags & O_ACCMODE;
    if (access != O_RDONLY && access != O_WRONLY && access != O_RDWR) {
        r->_errno = EINVAL;
        return -1;
    }

    const bool wantsWrite = (access != O_RDONLY);
    if ((flags & O_TRUNC) && !wantsWrite) {
        r->_errno = EACCES;
        return -1;
    }
    bool exists = WiiNand::FileExists(fullPath);
    bool timestampNeedsUpdate = false;

    if ((flags & O_EXCL) && (flags & O_CREAT) && exists) {
        r->_errno = EEXIST;
        return -1;
    }

    if (!exists) {
        if (!(flags & O_CREAT)) {
            r->_errno = ENOENT;
            return -1;
        }
        if (!wantsWrite) {
            r->_errno = EACCES;
            return -1;
        }
        s32 createResult = WiiNand::CreateFile(fullPath);
        if (createResult < 0) {
            r->_errno = nand_errno_from_isfs(createResult);
            return -1;
        }
        exists = true;
        timestampNeedsUpdate = true;
    } else if ((flags & O_TRUNC) && wantsWrite) {
        s32 deleteResult = WiiNand::DeleteFile(fullPath);
        if (deleteResult < 0) {
            r->_errno = nand_errno_from_isfs(deleteResult);
            return -1;
        }
        s32 createResult = WiiNand::CreateFile(fullPath);
        if (createResult < 0) {
            r->_errno = nand_errno_from_isfs(createResult);
            return -1;
        }
        timestampNeedsUpdate = true;
    }

    const u8 isfsMode = access == O_RDONLY ? ISFS_OPEN_READ :
                        access == O_WRONLY ? ISFS_OPEN_WRITE : ISFS_OPEN_RW;
    s32 fd = WiiNand::Open(fullPath, isfsMode);
    if (fd < 0) {
        r->_errno = nand_errno_from_isfs(fd);
        return -1;
    }

    if (flags & O_APPEND) {
        fstats stats __attribute__((aligned(32)));
        s32 statResult = ISFS_GetFileStats(fd, &stats);
        if (statResult < 0 || WiiNand::Seek(fd, (s32)stats.file_length, SEEK_SET) < 0) {
            WiiNand::Close(fd);
            r->_errno = EIO;
            return -1;
        }
    }

    NandOpenFile *handle = (NandOpenFile *)fileStruct;
    handle->fd = fd;
    handle->flags = flags;
    strncpy(handle->path, fullPath, sizeof(handle->path) - 1);
    handle->path[sizeof(handle->path) - 1] = '\0';

    if (timestampNeedsUpdate)
        nand_store_timestamp(fullPath, time(NULL));
    return 0;
}

static int nand_close_r(struct _reent *r, void *fileStruct)
{
    NandOpenFile *handle = (NandOpenFile *)fileStruct;
    if (!handle || handle->fd < 0) {
        r->_errno = EBADF;
        return -1;
    }
    s32 result = WiiNand::Close(handle->fd);
    handle->fd = -1;
    if (result < 0) {
        r->_errno = nand_errno_from_isfs(result);
        return -1;
    }
    return 0;
}

static ssize_t nand_read_r(struct _reent *r, void *fileStruct, char *buffer, size_t length)
{
    NandOpenFile *handle = (NandOpenFile *)fileStruct;
    if (!handle || handle->fd < 0 || (handle->flags & O_ACCMODE) == O_WRONLY || !buffer) {
        r->_errno = EBADF;
        return -1;
    }
    if (length == 0)
        return 0;

    s32 result = WiiNand::Read(handle->fd, buffer,
                               length > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)length);
    if (result < 0) {
        r->_errno = nand_errno_from_isfs(result);
        return -1;
    }
    return result;
}

static ssize_t nand_write_r(struct _reent *r, void *fileStruct, const char *buffer, size_t length)
{
    NandOpenFile *handle = (NandOpenFile *)fileStruct;
    if (!handle || handle->fd < 0 || (handle->flags & O_ACCMODE) == O_RDONLY || !buffer) {
        r->_errno = EBADF;
        return -1;
    }
    if (length == 0)
        return 0;

    s32 result = WiiNand::Write(handle->fd, buffer,
                                length > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)length);
    if (result < 0) {
        r->_errno = nand_errno_from_isfs(result);
        return -1;
    }
    if (result > 0)
        nand_store_timestamp(handle->path, time(NULL));
    return result;
}

static off_t nand_seek_r(struct _reent *r, void *fileStruct, off_t offset, int whence)
{
    NandOpenFile *handle = (NandOpenFile *)fileStruct;
    if (!handle || handle->fd < 0) {
        r->_errno = EBADF;
        return (off_t)-1;
    }
    if (offset < (-2147483647 - 1) || offset > 2147483647) {
        r->_errno = EOVERFLOW;
        return (off_t)-1;
    }
    s32 result = WiiNand::Seek(handle->fd, (s32)offset, whence);
    if (result < 0) {
        r->_errno = (result == ISFS_EINVAL) ? EINVAL : EIO;
        return (off_t)-1;
    }
    return (off_t)result;
}

static int nand_fstat_r(struct _reent *r, void *fileStruct, struct stat *st)
{
    NandOpenFile *handle = (NandOpenFile *)fileStruct;
    if (!handle || handle->fd < 0 || !st) {
        r->_errno = EBADF;
        return -1;
    }
    fstats stats __attribute__((aligned(32)));
    s32 result = ISFS_GetFileStats(handle->fd, &stats);
    if (result < 0) {
        r->_errno = nand_errno_from_isfs(result);
        return -1;
    }
    memset(st, 0, sizeof(*st));
    st->st_size = (off_t)stats.file_length;
    st->st_mode = S_IFREG | S_IRUSR | S_IWUSR;
    st->st_mtime = nand_load_timestamp(handle->path);
    st->st_atime = st->st_mtime;
    st->st_ctime = st->st_mtime;
    return 0;
}

static int nand_stat_r(struct _reent *r, const char *path, struct stat *st)
{
    if (!st) {
        r->_errno = EFAULT;
        return -1;
    }
    char fullPath[ISFS_MAXPATH];
    if (!nand_make_path(path, fullPath, sizeof(fullPath))) {
        r->_errno = ENAMETOOLONG;
        return -1;
    }

    s32 fd = WiiNand::Open(fullPath, ISFS_OPEN_READ);
    if (fd >= 0) {
        fstats stats __attribute__((aligned(32)));
        s32 result = ISFS_GetFileStats(fd, &stats);
        WiiNand::Close(fd);
        if (result < 0) {
            r->_errno = nand_errno_from_isfs(result);
            return -1;
        }
        memset(st, 0, sizeof(*st));
        st->st_size = (off_t)stats.file_length;
        st->st_mode = S_IFREG | S_IRUSR | S_IWUSR;
        st->st_mtime = nand_load_timestamp(fullPath);
        st->st_atime = st->st_mtime;
        st->st_ctime = st->st_mtime;
        return 0;
    }

    /* ISFS_ReadDir with a NULL name buffer is used as a directory existence check. */
    u32 entries = 0;
    s32 dirResult = ISFS_ReadDir(fullPath, NULL, &entries);
    if (dirResult >= 0) {
        memset(st, 0, sizeof(*st));
        st->st_mode = S_IFDIR | S_IRUSR | S_IWUSR | S_IXUSR;
        return 0;
    }

    r->_errno = ENOENT;
    return -1;
}

static int nand_unlink_r(struct _reent *r, const char *path)
{
    char fullPath[ISFS_MAXPATH];
    if (!nand_make_path(path, fullPath, sizeof(fullPath))) {
        r->_errno = ENAMETOOLONG;
        return -1;
    }
    s32 result = WiiNand::DeleteFile(fullPath);
    if (result < 0) {
        r->_errno = nand_errno_from_isfs(result);
        return -1;
    }
    nand_remove_timestamp(fullPath);
    return 0;
}

static int nand_mkdir_r(struct _reent *r, const char *path, int mode)
{
    (void)mode;
    char fullPath[ISFS_MAXPATH];
    if (!nand_make_path(path, fullPath, sizeof(fullPath))) {
        r->_errno = ENAMETOOLONG;
        return -1;
    }
    s32 result = WiiNand::PostalCreateNandDirectory(fullPath);
    if (result < 0) {
        r->_errno = nand_errno_from_isfs(result);
        return -1;
    }
    return 0;
}

static int nand_rename_r(struct _reent *r, const char *oldPath, const char *newPath)
{
    char oldFull[ISFS_MAXPATH], newFull[ISFS_MAXPATH];
    if (!nand_make_path(oldPath, oldFull, sizeof(oldFull)) ||
        !nand_make_path(newPath, newFull, sizeof(newFull))) {
        r->_errno = ENAMETOOLONG;
        return -1;
    }
    s32 result = WiiNand::RenameFile(oldFull, newFull);
    if (result < 0) {
        r->_errno = nand_errno_from_isfs(result);
        return -1;
    }
    nand_rename_timestamp(oldFull, newFull);
    return 0;
}

static int nand_chdir_r(struct _reent *r, const char *path)
{
    struct stat st;
    if (nand_stat_r(r, path, &st) != 0)
        return -1;
    if (!S_ISDIR(st.st_mode)) {
        r->_errno = ENOTDIR;
        return -1;
    }
    return 0;
}

static const devoptab_t g_nand_devoptab = {
    .name         = "nand",
    .structSize   = sizeof(NandOpenFile),
    .open_r       = nand_open_r,
    .close_r      = nand_close_r,
    .write_r      = nand_write_r,
    .read_r       = nand_read_r,
    .seek_r       = nand_seek_r,
    .fstat_r      = nand_fstat_r,
    .stat_r       = nand_stat_r,
    .link_r       = NULL,
    .unlink_r     = nand_unlink_r,
    .chdir_r      = nand_chdir_r,
    .rename_r     = nand_rename_r,
    .mkdir_r      = nand_mkdir_r,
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

WiiNandDevoptabClass::WiiNandDevoptabClass()
{
    m_error = AddDevice(&g_nand_devoptab) >= 0 ? 0 : -1;
}

WiiNandDevoptabClass::~WiiNandDevoptabClass()
{
    RemoveDevice("nand");
}

static WiiNandDevoptabClass *s_nandDevoptab = NULL;
alignas(WiiNandDevoptabClass) static uint8_t s_nandDevoptabStorage[sizeof(WiiNandDevoptabClass)];

int Init_WiiNandFileSystemOps(void)
{
    if (s_nandDevoptab)
        return s_nandDevoptab->getError();
    s_nandDevoptab = new (s_nandDevoptabStorage) WiiNandDevoptabClass();
    return s_nandDevoptab->getError();
}
