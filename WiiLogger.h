#ifndef __WII_LOGGER_H__
#define __WII_LOGGER_H__


#include <cstdarg>

enum LOG_TYPE{
        LOG_NOTICE = 0,
        LOG_DEBUG = 1,
        LOG_WARN = 2,
        LOG_ERROR = 3,
};

int Init_Log(void);

void Log(const LOG_TYPE type, const char* fmt, ...);
void Log(const LOG_TYPE type, const char* fmt, va_list args);
void Log(const char* fmt, ...);


#endif // __WII_LOGGER_h__
