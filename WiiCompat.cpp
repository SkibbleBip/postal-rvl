

#include "WiiCompat.h"
#include "Wiimote.h"
#include "WiiNand.h"

#include <fat.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>


#ifndef POSTAL_SD_ROOT
#define POSTAL_SD_ROOT "sd:/apps/postal"
#endif


#ifdef WII_SD_CARD_DEBUG
#warning "Compiling debug image for SD card"
#endif // WII_SD_CARD_DEBUG

#define POSTAL_NAND_DATA_DIR  POSTAL_NAND_TITLE_DIR "/data"


WiiCompatGodClass s_wiiCompatGodClass;




bool WiiCompatGodClass::PostalSDInitFilesystem(void)
{
    Log(LOG_TYPE::LOG_DEBUG, "Initializing SD filesystem...\n");

    bool result = fatInitDefault();

    Log("fatInitDefault() returned: %d\n", result);

    if (!result)
        return false;

    Log(LOG_TYPE::LOG_DEBUG, "Changing directory...\n");

    int rc = chdir(POSTAL_SD_ROOT);

    Log(LOG_TYPE::LOG_DEBUG, "chdir() returned: %d", rc);

    if (rc != 0) {
        Log(LOG_TYPE::LOG_DEBUG, "Error: %s\n", strerror(errno));
        return false;
    }

    Log(LOG_TYPE::LOG_DEBUG, "SD filesystem initialized successfully!\n");

    return true;
}



int WiiCompatGodClass::PostalSavegameInit(void) {

#ifdef WII_SD_CARD_DEBUG
        if( mkdir("savegame", 0777) != 0 && errno != EEXIST) {
                Log(LOG_TYPE::LOG_ERROR, "Failed to create savegame dir: %s", strerror(errno));
                return errno;
        }
#else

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
        ret = Init_WiiNand();
        if(ret != 0){
                printf("[ERROR] Failed to init the NAND");
                fflush(stdout);
                return;
        }
        printf("[NOTICE] Successfully init Wii NAND");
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





