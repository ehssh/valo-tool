#include "Log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <cstdarg>
#include <cstdio>
#include <share.h>
#include <mutex>

namespace
{
    std::mutex g_mutex;
    FILE*      g_file = nullptr;

    void Write(const char* prefix, const char* fmt, va_list args)
    {
        char line[2048];
        int n = snprintf(line, sizeof(line), "%s", prefix);
        if (n < 0) n = 0;
        int m = vsnprintf(line + n, sizeof(line) - n - 2, fmt, args);
        if (m < 0) m = 0;
        size_t len = (size_t)n + (size_t)m;
        if (len > sizeof(line) - 2) len = sizeof(line) - 2;
        line[len++] = '\n';
        line[len]   = '\0';

        std::lock_guard<std::mutex> lock(g_mutex);
        fwrite(line, 1, len, stdout);
        fflush(stdout);
        if (g_file) {
            fwrite(line, 1, len, g_file);
            fflush(g_file);
        }
    }
}

namespace Log
{
    void Init(const wchar_t* file_path)
    {
        if (file_path) {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_file = _wfsopen(file_path, L"w", _SH_DENYWR);
        }
    }

    void Shutdown()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_file) {
            fclose(g_file);
            g_file = nullptr;
        }
    }

    void Info(const char* fmt, ...) { va_list a; va_start(a, fmt); Write("[+] ", fmt, a); va_end(a); }
    void Note(const char* fmt, ...) { va_list a; va_start(a, fmt); Write("[*] ", fmt, a); va_end(a); }
    void Warn(const char* fmt, ...) { va_list a; va_start(a, fmt); Write("[!] ", fmt, a); va_end(a); }
}
