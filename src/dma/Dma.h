#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <bcrypt.h>   /* NTSTATUS - vmmdll.h expects it from the full Windows.h, which LEAN_AND_MEAN trims */
#include <cstdint>
#include <string>

#include <vmmdll.h>   /* official MemProcFS v5.17 header (third_party/memprocfs/include) */

#include "../core/Config.h"

/*
 *  MemProcFS (vmm.dll / leechcore.dll) wrapper.
 *
 *  Uses the official headers and import libraries, delay-loaded.
 *
 *  Only the data thread may call into this (MemProcFS handles are shared, but our reconnect
 *  replaces the handle, so a single owner keeps that safe).
 */
namespace dma
{
    /* read flags */
    constexpr DWORD kFlagsFast = VMMDLL_FLAG_NOCACHE | VMMDLL_FLAG_NOPAGING;   /* hot path: never touch paged-out memory */
    constexpr DWORD kFlagsFull = VMMDLL_FLAG_NOCACHE;                          /* may resolve compressed/paged-out pages (slow) */

    struct OpenOptions
    {
        std::string device             = "fpga://algo=0";
        bool        memmap_auto        = true;
        bool        background_refresh = false;
        bool        fpga_register_fix  = false;
    };

    inline OpenOptions MakeOpenOptions(const Settings& s)
    {
        OpenOptions o;
        o.device             = s.device;
        o.memmap_auto        = s.memmap_auto;
        o.background_refresh = s.background_refresh;
        o.fpga_register_fix  = s.fpga_register_fix;
        return o;
    }

    /* true when the three DLLs can be loaded (call before anything else, gives a readable error) */
    bool LoadLibraries();

    class Vmm
    {
    public:
        ~Vmm() { Close(); }

        bool Open(const OpenOptions& opt);
        void Close();
        bool IsOpen() const { return h_ != nullptr; }
        VMM_HANDLE Handle() const { return h_; }

        /* process */
        bool  Attach(const char* exe_name);   /* PID + CR3 fix + module base */
        void  Detach() { pid_ = 0; base_ = 0; }
        DWORD Pid()  const { return pid_; }
        uint64_t Base() const { return base_; }
        bool  ProcessStillListed(const char* exe_name);   /* refreshes the process list - slow, only on trouble */
        void  RefreshProcessList();

        /*
         *  Our own cache maintenance, called every tick. With -norefresh MemProcFS's background
         *  thread is off; this does the two cheap parts of it (memory + page-table cache expiry)
         *  on the same schedule MemProcFS uses, and skips the expensive process/registry/etc.
         *  walks that caused the periodic hitches.
         */
        void Maintain(int64_t now_us);
        /*
         *  Expire the memory and page-table caches at once (recovery stage 1). Deliberately not
         *  VMMDLL_OPT_REFRESH_ALL, which also runs the slow process/registry walk.
         */
        void ExpireCaches();

        bool Read(uint64_t va, void* out, DWORD cb, DWORD flags = kFlagsFull);
        template<class T> bool Read(uint64_t va, T& out, DWORD flags = kFlagsFull) { return Read(va, &out, sizeof(T), flags); }

    private:
        bool FixCr3(const char* exe_name);
        void SetupFpga(uint64_t major, uint64_t minor);

        VMM_HANDLE h_   = nullptr;
        DWORD      pid_ = 0;
        uint64_t   base_ = 0;
        bool       own_refresh_ = false;
        int64_t    next_mem_refresh_ = 0;
        int64_t    next_tlb_refresh_ = 0;
    };

    /*
     *  One batch of reads sent to the device in a single request.
     *  Add() only queues; the buffers are filled by Execute(). Each Add() can take a DWORD that
     *  receives the number of bytes actually read, so a failed read can be told apart from a
     *  value that really is 0.
     *  Falls back to direct reads if a scatter handle can't be created.
     */
    class Scatter
    {
    public:
        ~Scatter() { Destroy(); }
        void Create(Vmm& vmm, DWORD flags);
        void Destroy();

        void Add(uint64_t va, void* buf, DWORD cb, DWORD* cb_read = nullptr);
        template<class T> void Add(uint64_t va, T* buf, DWORD* cb_read = nullptr) { Add(va, buf, (DWORD)sizeof(T), cb_read); }

        void Execute();

    private:
        VMMDLL_SCATTER_HANDLE h_ = nullptr;
        Vmm*  vmm_   = nullptr;
        DWORD pid_   = 0;
        DWORD flags_ = 0;
        int   queued_ = 0;
    };

    /* a real user-mode object pointer on x64 Windows: canonical lower half, above 64 KB, 8-aligned */
    inline bool LooksLikePointer(uint64_t p)
    {
        return p >= 0x10000 && p <= 0x7FFFFFFFFFFFull && (p & 7) == 0;
    }
}
