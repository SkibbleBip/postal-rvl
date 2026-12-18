

#include "WiiCompat.h"
#include "Wiimote.h"
#include "WiiNand.h"
#include "WiiNandFilesystemDriver.h"
#include "WiiFilesystemDriver.h"

#include <fat.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <ogc/dvd.h>
#include <di/di.h>


#ifndef POSTAL_SD_ROOT
#define POSTAL_SD_ROOT "sd:/apps/postal"
#endif


#ifdef WII_SD_CARD_DEBUG
#warning "Compiling debug image for SD card"
#endif // WII_SD_CARD_DEBUG

#define POSTAL_NAND_DATA_DIR  POSTAL_NAND_TITLE_DIR "/data"

#ifndef WII_SD_CARD_DEBUG
static int PostalSeedNandPrefs(void)
{
    struct stat st;
    if (stat("nand:/POSTAL.INI", &st) == 0) {
        Log(LOG_TYPE::LOG_NOTICE, "Using existing NAND preferences file");
        return 0;
    }

    if (errno != ENOENT) {
        Log(LOG_TYPE::LOG_ERROR,
            "Could not check NAND preferences file: %s", strerror(errno));
        return errno ? errno : EIO;
    }

    FILE *source = fopen("fst:/POSTAL.INI", "rb");
    if (!source) {
        Log(LOG_TYPE::LOG_ERROR,
            "Could not open disc preferences template: %s", strerror(errno));
        return errno ? errno : EIO;
    }

    FILE *destination = fopen("nand:/POSTAL.INI", "wb");
    if (!destination) {
        int error = errno ? errno : EIO;
        fclose(source);
        Log(LOG_TYPE::LOG_ERROR,
            "Could not create NAND preferences file: %s", strerror(error));
        return error;
    }

    char buffer[1024];
    size_t bytesRead;
    bool failed = false;
    while ((bytesRead = fread(buffer, 1, sizeof(buffer), source)) > 0) {
        if (fwrite(buffer, 1, bytesRead, destination) != bytesRead) {
            failed = true;
            break;
        }
    }

    if (ferror(source) || ferror(destination))
        failed = true;

    if (fclose(source) != 0)
        failed = true;
    if (fclose(destination) != 0)
        failed = true;

    if (failed) {
        remove("nand:/POSTAL.INI");
        Log(LOG_TYPE::LOG_ERROR, "Failed while copying POSTAL.INI to NAND");
        return EIO;
    }

    Log(LOG_TYPE::LOG_NOTICE, "Seeded NAND preferences from disc POSTAL.INI");
    return 0;
}
#endif

WiiCompatGodClass s_wiiCompatGodClass;




bool WiiCompatGodClass::PostalSDInitFilesystem(void)
{
    printf("[DEBUG] Initialising SD filesystem...\n");

    bool result = fatInitDefault();

    printf("[DEBUG] fatInitDefault() returned: %d\n", result);

    if (!result)
        return false;

    printf("[DEBUG] Changing directory...\n");

    int rc = chdir(POSTAL_SD_ROOT);

    printf("[DEBUG] chdir() returned: %d", rc);

    if (rc != 0) {
        printf("[ERROR] Error: %s\n", strerror(errno));
        return false;
    }

    printf("[DEBUG] SD filesystem initialized successfully!\n");

    return true;
}


bool WiiCompatGodClass::PostalDVDInitFilesystem(void) {
        printf("[DEBUG] Initialising Wii disc interface...\n");

        int ret = DI_Init();
        if (ret < 0) {
                printf("[ERROR] DI_Init failed: %d\n", ret);
                return false;
        }

        printf("[DEBUG] Mounting disc...\n");
        DI_Mount();

        /* DI_Mount completes asynchronously. Wait for the drive state. */
        int attempts = 0;
        int status = DI_GetStatus();
        while ((status & DVD_INIT) && attempts < 30000) {
                usleep(500);
                status = DI_GetStatus();
                ++attempts;
        }

        if (!(status & DVD_READY)) {
                printf("[ERROR] Disc did not become ready (status=%08X)\n",
                       status);
                return false;
        }

        printf("[DEBUG] Disc ready; loading FST...\n");
        ret = Init_WiiFileSystemOps();
        if (ret != 0) {
                printf("[ERROR] Failed to initialize Wii FST filesystem: %d\n", ret);
                return false;
        }

        printf("[DEBUG] FST devoptab registered successfully\n");
        int rc = chdir("fst:/");
        if (rc != 0) {
                printf("[ERROR] Failed to change to FST root: %s\n",
                       strerror(errno));
                return false;
        }

        printf("[DEBUG] Changed working directory to fst:/\n");
        return true;
}


int WiiCompatGodClass::PostalSavegameInit(void) {

#ifdef WII_SD_CARD_DEBUG
        if( mkdir("savegame", 0777) != 0 && errno != EEXIST) {
                Log(LOG_TYPE::LOG_ERROR, "Failed to create savegame dir: %s", strerror(errno));
                return errno;
        }
#else
        /* The Wii title installer creates the title/data directory.
           nand:/ is rooted there, so only create Postal's subdirectory. */
        int ret = mkdir("nand:/savegame", 0777);
        if (ret != 0 && errno != EEXIST) {
                Log(LOG_TYPE::LOG_ERROR, "Failed to create NAND savegame directory: %s", strerror(errno));
                return errno ? errno : EIO;
        }

        ret = PostalSeedNandPrefs();
        if (ret != 0)
                return ret;
#endif

        return 0;

}

WiiCompatGodClass::WiiCompatGodClass(void) {

        int ret = 0;

#ifdef DEBUG_LOGGER
        SYS_STDIO_Report(true);
        // initialise OSREPORT for dolphin emulator

#endif // DEBUG_LOGGER


#ifdef WII_SD_CARD_DEBUG

        if(PostalSDInitFilesystem() == false){
        // must happen before resources can be opened on the wii
                m_error = 1;
                printf("[ERROR] Failed to init SD card file system\n");
                fflush(stdout);
                return;
        }
        printf("[NOTICE] Successfully init the SD card file system\n");
        fflush(stdout);
#else
        if(PostalDVDInitFilesystem() == false){
                m_error = 1;
                printf("[ERROR] count not init the DVD filesystem\n");
                fflush(stdout);
                return;
        }

        ret = Init_WiiNand();
        if(ret != 0){
                m_error = 1;
                printf("[ERROR] Failed to init the NAND");
                fflush(stdout);
                return;
        }
        printf("[NOTICE] Successfully init Wii NAND\n");
        fflush(stdout);

        ret = Init_WiiNandFileSystemOps();
        if (ret != 0) {
                m_error = ret;
                printf("[ERROR] Failed to register NAND devoptab: %d\n", ret);
                fflush(stdout);
                return;
        }
        printf("[NOTICE] Registered nand:/ filesystem\n");
        fflush(stdout);

#endif // WII_SD_CARD_DEBUG

        ret = Init_Log();
        if(ret != 0){
                m_error = ret;
                Log(LOG_TYPE::LOG_ERROR, "Failed to init logger");
                // log that it failed to init logger (not that you can even _see_ it...)
                return;
        }
        Log(LOG_TYPE::LOG_NOTICE, "Successfully init the logger");

        if( (ret = PostalSavegameInit()) != 0) {
                Log(LOG_TYPE::LOG_ERROR, "Failed to allocate savegame properties");
                m_error = ret;
                return;
        }
        Log(LOG_TYPE::LOG_NOTICE, "Successfully allocated savegame properties");

        ret = Init_Wiimote();
        if(ret != 0){
                m_error = 1;
                Log(LOG_TYPE::LOG_ERROR, "Failed to init wiimote(s)");
                return;
        }

        Log(LOG_TYPE::LOG_NOTICE, "Successfully init Wiimote(s)");


}


WiiCompatGodClass::~WiiCompatGodClass(void) {

}

const int WiiCompatGodClass::getError(void) {
        return s_wiiCompatGodClass.m_error;
}





