

#include "WiiLogger.h"
#include <cstdarg>
#include <cstdio>
#include <cstdint>
#include <new>

#define LOG_FILE "postalLog.log"


#ifdef SD_LOGGING
class LogFactory{
public:
        FILE* logPtr = nullptr;

        LogFactory(void) {
                logPtr = fopen(LOG_FILE, "wb");

        }
        ~LogFactory(void) {
                if(logPtr){
                        fclose(logPtr);
                }
        }




};


static LogFactory* s_logFactory = nullptr;
alignas(LogFactory) static uint8_t s_logFactoryBuff[sizeof(LogFactory)] = {0};


#endif // SD_LOGGING


int Init_Log(void) {

#ifdef SD_LOGGING
        s_logFactory = new(s_logFactoryBuff) LogFactory();
        if(s_logFactory->logPtr == nullptr){
                printf("[ERROR] Logger failed\n");
                fflush(stdout);
                return 1;
        }
#endif // SD_LOGGING

        return 0;
}


void vLog(const LOG_TYPE type, const char* fmt, va_list args)
{
#ifdef SD_LOGGING
        static constexpr const char* types_str[] = {"NOTICE", "DEBUG", "WARN", "ERROR"};

        if (!s_logFactory || !s_logFactory->logPtr || !fmt) {
                return;
        }
        if (type < LOG_TYPE::LOG_NOTICE || type > LOG_TYPE::LOG_ERROR) {
                return;
        }

        fprintf(s_logFactory->logPtr, "[%s] ", types_str[type]);
        printf("[%s] ", types_str[type]);

        va_list args_copy;
        va_copy(args_copy, args);

        vfprintf(s_logFactory->logPtr, fmt, args);
        vfprintf(stdout, fmt, args_copy);

        va_end(args_copy);

        fprintf(s_logFactory->logPtr, "\n");
        fflush(s_logFactory->logPtr);
        fprintf(stdout, "\n");
        fflush(stdout);
#else
        (void)type;
        (void)fmt;
        (void)args;
#endif // SD_LOGGING
}

void Log(const char* fmt, ...)
{
        va_list args;
        va_start(args, fmt);
        vLog(LOG_TYPE::LOG_DEBUG, fmt, args);
        va_end(args);
}

void Log(const LOG_TYPE type, const char* fmt, ...)
{
        va_list args;
        va_start(args, fmt);
        vLog(type, fmt, args);
        va_end(args);
}

void Log(const LOG_TYPE type, const char* fmt, va_list args)
{
        vLog(type, fmt, args);
}
