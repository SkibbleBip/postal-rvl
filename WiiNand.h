

#ifndef __WII_NAND_H__
#define __WII_NAND_H__


#include <gctypes.h>

#ifndef GAME_ID
#define GAME_ID "PSTX01"
#endif // GAME_ID

class WiiNand{
private:
        int m_error = 0;
        static bool m_initialised;

public:

        WiiNand(void);
        ~WiiNand(void);
        static int PostalCreateNandDirectory(const char* path);
        static const int getError(void);
        static const char* getSaveDir(void);
        static const char* getGameDir(void);

        //s32 EnsureSaveDirectory(void);

        // Basic file operations.
        static s32 Open(const char* path, u8 mode);
        static s32 CreateFile(const char* path);
        static s32 Close(s32 fd);

        static s32 Read(s32 fd, void* buffer, u32 length);
        static s32 Write(s32 fd, const void* buffer, u32 length);
        static s32 Seek(s32 fd, s32 offset, s32 origin);

        static s32 GetFileSize(const char* path, u32* size);
        static bool FileExists(const char* path);
        static s32 DeleteFile(const char* path);
        static s32 RenameFile(const char* oldPath, const char* newPath);


};


const int Init_WiiNand(void);


#endif // __WII_NAND_H__
