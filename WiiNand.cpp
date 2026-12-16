

#include "WiiNand.h"
#include "WiiLogger.h"
#include <new>
#include <ogc/isfs.h>
#include <string>
#include <array>
#include <cstring>
#include <malloc.h>


struct SavePathArray {
    std::array<uint8_t, 31> data;
};

constexpr char kHexDigits[17] = "0123456789ABCDEF";
constexpr char kTemplatePath[31] = "/title/00010000/XXXXXXXX";

constexpr uint8_t hexHighChar(const uint8_t byte) {
    return static_cast<uint8_t>(kHexDigits[(byte >> 4) & 0x0F]);
}

constexpr uint8_t hexLowChar(const uint8_t byte) {
    return static_cast<uint8_t>(kHexDigits[byte & 0x0F]);
}

template <std::size_t N>
constexpr uint8_t pathByteAt(const char (&game_id)[N], const std::size_t idx) {
    // Indices 16..23 correspond to "XXXXXXXX" (4 bytes * 2 hex chars each)
    return (idx == 16) ? hexHighChar(static_cast<uint8_t>(game_id[0])) :
           (idx == 17) ? hexLowChar(static_cast<uint8_t>(game_id[0]))  :
           (idx == 18) ? hexHighChar(static_cast<uint8_t>(game_id[1])) :
           (idx == 19) ? hexLowChar(static_cast<uint8_t>(game_id[1]))  :
           (idx == 20) ? hexHighChar(static_cast<uint8_t>(game_id[2])) :
           (idx == 21) ? hexLowChar(static_cast<uint8_t>(game_id[2]))  :
           (idx == 22) ? hexHighChar(static_cast<uint8_t>(game_id[3])) :
           (idx == 23) ? hexLowChar(static_cast<uint8_t>(game_id[3]))  :
                         static_cast<uint8_t>(kTemplatePath[idx]);
}

template <std::size_t N>
constexpr SavePathArray generatePath() {
    static_assert(N - 1 == 6, "GAME ID must be in the format ABCDXY");

    return SavePathArray{
        {{
            pathByteAt<N>(GAME_ID, 0),  pathByteAt<N>(GAME_ID, 1),  pathByteAt<N>(GAME_ID, 2),
            pathByteAt<N>(GAME_ID, 3),  pathByteAt<N>(GAME_ID, 4),  pathByteAt<N>(GAME_ID, 5),
            pathByteAt<N>(GAME_ID, 6),  pathByteAt<N>(GAME_ID, 7),  pathByteAt<N>(GAME_ID, 8),
            pathByteAt<N>(GAME_ID, 9),  pathByteAt<N>(GAME_ID, 10), pathByteAt<N>(GAME_ID, 11),
            pathByteAt<N>(GAME_ID, 12), pathByteAt<N>(GAME_ID, 13), pathByteAt<N>(GAME_ID, 14),
            pathByteAt<N>(GAME_ID, 15), pathByteAt<N>(GAME_ID, 16), pathByteAt<N>(GAME_ID, 17),
            pathByteAt<N>(GAME_ID, 18), pathByteAt<N>(GAME_ID, 19), pathByteAt<N>(GAME_ID, 20),
            pathByteAt<N>(GAME_ID, 21), pathByteAt<N>(GAME_ID, 22), pathByteAt<N>(GAME_ID, 23),
            pathByteAt<N>(GAME_ID, 24), pathByteAt<N>(GAME_ID, 25), pathByteAt<N>(GAME_ID, 26),
            pathByteAt<N>(GAME_ID, 27), pathByteAt<N>(GAME_ID, 28), pathByteAt<N>(GAME_ID, 29),
            pathByteAt<N>(GAME_ID, 30)
        }}
    };
}

constexpr SavePathArray kSaveData = generatePath<sizeof(GAME_ID)>();
const char* save_data_path_c_str = reinterpret_cast<const char*>(kSaveData.data.data());
// an AI wrote this for me.... I was too dumb to figure it out myself :(

std::string NANDPath = save_data_path_c_str;
std::string dataPath = NANDPath + "/data";

const char* WiiNand::getSaveDir(void) {
        return dataPath.c_str();
}

const char* WiiNand::getGameDir(void) {
        return NANDPath.c_str();
}


static WiiNand* s_wiiNand = nullptr;
alignas(WiiNand) static uint8_t s_WiinandBuffer[sizeof(WiiNand)] = {0};
bool WiiNand::m_initialised = false;

const int Init_WiiNand(void) {

        s_wiiNand = new(s_WiinandBuffer) WiiNand();
        if(0 == WiiNand::getError()){
                return 0;
        }

        return WiiNand::getError();
}


const int WiiNand::getError(void) {
        return s_wiiNand->m_error;
}


int WiiNand::PostalCreateNandDirectory(const char* path)
{
    s32 result = ISFS_CreateDir(path, 0, 3, 3, 3);

    // -105 means the directory already exists.
    if (result == 0 || result == -105)
        return 0;

    Log(LOG_TYPE::LOG_ERROR,
        "Failed to create NAND directory %s (ISFS error %d)\n",
        path, result);

    return result;
}


WiiNand::WiiNand(void) {

        s32 result = ISFS_Initialize();
        if(result < 0) {
                printf("[ERROR] Failed to init ISFS: %d\n", result);
                m_error = result;
                m_initialised = false;
                return;
        }

        result = WiiNand::PostalCreateNandDirectory("/title/00010000");
        // create the game saves dir if it doesnt exist
        if(result != 0){
                printf("[ERROR] Failed to create /title/00010000 : %d\n", result);
                m_error = result;
                m_initialised = false;
        }

        m_initialised = true;
        printf("[NOTICE] Initialised the ISFS for save files");
}


s32 WiiNand::Open(const char* path, u8 mode)
{
        if (!m_initialised || path == NULL)
            return ISFS_EINVAL;

        return ISFS_Open(path, mode);
}

s32 WiiNand::CreateFile(const char* path)
{
        if (!m_initialised || path == NULL)
            return ISFS_EINVAL;

        return ISFS_CreateFile(path, 0, 3, 3, 3);
}

s32 WiiNand::Close(s32 fd)
{
        return ISFS_Close(fd);
}

s32 WiiNand::Read(s32 fd, void* buffer, u32 length)
{
        if (fd < 0 || buffer == NULL)
            return ISFS_EINVAL;

        if (length == 0)
            return 0;

        void* alignedBuffer = memalign(32, (length + 31) & ~31);

        if (alignedBuffer == NULL)
            return ISFS_ENOMEM;

        s32 result = ISFS_Read(fd, alignedBuffer, length);

        if (result > 0)
            memcpy(buffer, alignedBuffer, result);

        free(alignedBuffer);

        return result;
}

s32 WiiNand::Write(s32 fd, const void* buffer, u32 length)
{
        if (fd < 0 || buffer == NULL)
            return ISFS_EINVAL;

        if (length == 0)
            return 0;

        void* alignedBuffer = memalign(32, (length + 31) & ~31);

        if (alignedBuffer == NULL)
            return ISFS_ENOMEM;

        memcpy(alignedBuffer, buffer, length);

        s32 result = ISFS_Write(fd, alignedBuffer, length);

        free(alignedBuffer);

        return result;
}

s32 WiiNand::Seek(s32 fd, s32 offset, s32 origin)
{
        if (fd < 0)
            return ISFS_EINVAL;

        return ISFS_Seek(fd, offset, origin);
}

s32 WiiNand::GetFileSize(const char* path, u32* size)
{
        if (!m_initialised || path == NULL || size == NULL)
            return ISFS_EINVAL;

        s32 fd = ISFS_Open(path, ISFS_OPEN_READ);

        if (fd < 0)
            return fd;

        fstats stats __attribute__((aligned(32)));

        s32 result = ISFS_GetFileStats(fd, &stats);

        ISFS_Close(fd);

        if (result < 0)
            return result;

        *size = stats.file_length;

        return 0;
}

bool WiiNand::FileExists(const char* path)
{
        if (!m_initialised || path == NULL)
            return false;

        s32 fd = ISFS_Open(path, ISFS_OPEN_READ);

        if (fd < 0)
            return false;

        ISFS_Close(fd);

return true;
}

s32 WiiNand::DeleteFile(const char* path)
{
        if (!m_initialised || path == NULL)
            return ISFS_EINVAL;

        return ISFS_Delete(path);
}


