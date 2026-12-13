#pragma once
#include "Platform.h"
#include <cstdarg>
#include <cstdio>
#include <mutex>

// 줄 안 섞이게 락만 건 콘솔 로그
inline void Log(const char* fmt, ...)
{
    static std::mutex s_lock;

    char body[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(body, sizeof(body), fmt, args);
    va_end(args);

    SYSTEMTIME t;
    GetLocalTime(&t);

    std::lock_guard<std::mutex> lock(s_lock);
    std::printf("[%02d:%02d:%02d.%03d][T%05lu] %s\n",
        t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentThreadId(), body);
}
