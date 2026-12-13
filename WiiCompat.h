

#ifndef __WII_COMPAT_H__
#define __WII_COMPAT_H__

#include "WiiLogger.h"

class WiiCompatGodClass{
private:
        int m_error = 0;
        static bool PostalSDInitFilesystem(void);
        static int PostalSavegameInit(void);

public:
        WiiCompatGodClass(void);
        ~WiiCompatGodClass(void);
        static const int getError(void);


};

extern WiiCompatGodClass s_wiiCompatGodClass;


#endif // __WII_COMPAT_H__
