#pragma once

/*
 *  Console + log file output.
 *
 *  Every line goes to the console and to valorant-esp.log next to the exe (truncated at start-up).
 *  Lines are flushed one by one, so the file is complete even if the program is killed.
 */
namespace Log
{
    void Init(const wchar_t* file_path);   /* nullptr = console only */
    void Shutdown();

    void Info(const char* fmt, ...);   /* "[+] ..." */
    void Note(const char* fmt, ...);   /* "[*] ..." */
    void Warn(const char* fmt, ...);   /* "[!] ..." */
}
