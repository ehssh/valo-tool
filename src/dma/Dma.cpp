#include "Dma.h"
#include "../core/Log.h"

#include <filesystem>
#include <sstream>
#include <vector>

namespace dma
{
    // ---- libraries ---------------------------------------------------------------------------

    bool LoadLibraries()
    {
        /*
         *  vmm.dll / leechcore.dll are delay-loaded (see the .vcxproj). Loading them here first,
         *  by full path from the exe folder, means a missing DLL gives a clear message instead of
         *  a crash on the first call. FTD3XX.dll is loaded by leechcore for the FPGA over USB.
         */
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const std::filesystem::path dir = std::filesystem::path(exe).parent_path();

        bool ok = true;
        for (const wchar_t* name : { L"FTD3XX.dll", L"leechcore.dll", L"vmm.dll" }) {
            const std::wstring full = (dir / name).wstring();
            if (!LoadLibraryW(full.c_str())) {
                Log::Warn("Could not load %ls (error %lu) - it must be next to the exe.", name, GetLastError());
                if (wcscmp(name, L"FTD3XX.dll") != 0) ok = false;   /* FTD3XX is only needed for USB FPGA boards */
            }
        }
        return ok;
    }

    // ---- open / close ------------------------------------------------------------------------

    bool Vmm::Open(const OpenOptions& opt)
    {
        Close();

        auto try_open = [&](bool memmap) -> VMM_HANDLE {
            std::vector<LPCSTR> args = { "", "-device", opt.device.c_str() };
            if (memmap) {
                /*
                 *  MemProcFS reads the physical memory map from the target's kernel and gives it to
                 *  LeechCore itself, in a single open.
                 */
                args.push_back("-memmap");
                args.push_back("auto");
            }
            if (!opt.background_refresh)
                args.push_back("-norefresh");

            PLC_CONFIG_ERRORINFO err = nullptr;
            VMM_HANDLE h = VMMDLL_InitializeEx((DWORD)args.size(), args.data(), &err);
            if (!h && err && err->cwszUserText)
                Log::Warn("MemProcFS: %ls", err->wszUserText);
            if (err) LcMemFree(err);
            return h;
        };

        h_ = try_open(opt.memmap_auto);
        if (!h_ && opt.memmap_auto) {
            Log::Warn("Init with -memmap auto failed - retrying without a memory map...");
            h_ = try_open(false);
        }
        if (!h_) {
            Log::Warn("VMMDLL_Initialize failed - is the FPGA connected and not in use by another program?");
            return false;
        }

        ULONG64 fpga_id = 0, major = 0, minor = 0, dev_id = 0;
        VMMDLL_ConfigGet(h_, LC_OPT_FPGA_FPGA_ID, &fpga_id);
        VMMDLL_ConfigGet(h_, LC_OPT_FPGA_VERSION_MAJOR, &major);
        VMMDLL_ConfigGet(h_, LC_OPT_FPGA_VERSION_MINOR, &minor);
        VMMDLL_ConfigGet(h_, LC_OPT_FPGA_DEVICE_ID, &dev_id);
        Log::Info("DMA device open: FPGA id %llu, firmware %llu.%llu, PCIe device %02llx:%02llx.%llx",
                  fpga_id, major, minor, (dev_id >> 8) & 0xFF, (dev_id >> 3) & 0x1F, dev_id & 7);

        ULONG64 vmaj = 0, vmin = 0, vrev = 0;
        VMMDLL_ConfigGet(h_, VMMDLL_OPT_CONFIG_VMM_VERSION_MAJOR, &vmaj);
        VMMDLL_ConfigGet(h_, VMMDLL_OPT_CONFIG_VMM_VERSION_MINOR, &vmin);
        VMMDLL_ConfigGet(h_, VMMDLL_OPT_CONFIG_VMM_VERSION_REVISION, &vrev);
        Log::Info("MemProcFS %llu.%llu.%llu", vmaj, vmin, vrev);

        if (opt.fpga_register_fix)
            SetupFpga(major, minor);

        own_refresh_ = !opt.background_refresh;
        next_mem_refresh_ = next_tlb_refresh_ = 0;
        if (opt.background_refresh) {
            /*
             *  "background_refresh": true - MemProcFS's own refresh thread, with the process
             *  refreshes pushed out to 10 minutes. The 5-minute "slow" refresh has no option and
             *  stays on in this mode.
             */
            ULONG64 tick = 0;
            VMMDLL_ConfigGet(h_, VMMDLL_OPT_CONFIG_TICK_PERIOD, &tick);
            if (tick) {
                VMMDLL_ConfigSet(h_, VMMDLL_OPT_CONFIG_PROCCACHE_TICKS_PARTIAL, 600000 / tick);
                VMMDLL_ConfigSet(h_, VMMDLL_OPT_CONFIG_PROCCACHE_TICKS_TOTAL, 600000 / tick);
            }
        }
        Log::Note(opt.background_refresh ? "MemProcFS background refresh: on."
                                         : "MemProcFS background refresh: off (this program expires its caches itself).");
        return true;
    }

    void Vmm::Close()
    {
        if (h_) {
            VMMDLL_Close(h_);
            h_ = nullptr;
        }
        pid_  = 0;
        base_ = 0;
    }

    // ---- FPGA --------------------------------------------------------------------------------

    /*
     *  The PCIe register write DMALibrary does after opening the device. Experimental and off
     *  by default (settings.json "fpga_register_fix") - turn it on only to test whether it
     *  changes anything on your board.
     */
    void Vmm::SetupFpga(uint64_t major, uint64_t minor)
    {
        if (!(major >= 5 || (major == 4 && minor >= 7))) {
            Log::Note("FPGA register write skipped (needs firmware 4.7+).");
            return;
        }
        LC_CONFIG cfg = {};
        cfg.dwVersion = LC_CONFIG_VERSION;
        memcpy(cfg.szDevice, "existing", sizeof("existing"));
        HANDLE lc = LcCreate(&cfg);
        if (!lc) {
            Log::Warn("Could not open the LeechCore handle for the FPGA register write.");
            return;
        }
        BYTE data[4] = { 0x10, 0x00, 0x10, 0x00 };   /* value 0x0010, mask 0x0010 */
        if (LcCommand(lc, LC_CMD_FPGA_CFGREGPCIE_MARKWR | 0x002, sizeof(data), data, nullptr, nullptr))
            Log::Info("FPGA PCIe register 0x002 written (bit 0x10).");
        else
            Log::Warn("FPGA PCIe register write failed.");
        LcClose(lc);
    }

    // ---- process -----------------------------------------------------------------------------

    bool Vmm::Attach(const char* exe_name)
    {
        pid_ = 0;
        base_ = 0;
        if (!h_) return false;

        DWORD pid = 0;
        if (!VMMDLL_PidGetFromName(h_, exe_name, &pid) || !pid)
            return false;
        pid_ = pid;

        if (!FixCr3(exe_name))
            Log::Warn("CR3 fix failed - memory reads may not work.");

        base_ = VMMDLL_ProcessGetModuleBaseU(h_, pid_, exe_name);
        if (!base_) {
            Log::Warn("Found %s (PID %lu) but not its module base.", exe_name, pid_);
            pid_ = 0;
            return false;
        }
        return true;
    }

    void Vmm::RefreshProcessList()
    {
        if (h_) VMMDLL_ConfigSet(h_, VMMDLL_OPT_REFRESH_FREQ_MEDIUM, 1);
    }

    bool Vmm::ProcessStillListed(const char* exe_name)
    {
        if (!h_) return false;
        RefreshProcessList();
        DWORD pid = 0;
        return VMMDLL_PidGetFromName(h_, exe_name, &pid) && pid == pid_;
    }

    /*
     *  CR3 / DTB fix (from DMALibrary). Only needed when the game's page tables can't be found
     *  normally; usually the log shows "Module found without CR3 fix".
     */
    bool Vmm::FixCr3(const char* exe_name)
    {
        PVMMDLL_MAP_MODULEENTRY entry = nullptr;
        if (VMMDLL_Map_GetModuleFromNameU(h_, pid_, exe_name, &entry, 0)) {
            VMMDLL_MemFree(entry);
            Log::Info("Module found without CR3 fix.");
            return true;
        }

        Log::Note("Module not found - attempting the CR3/DTB fix (can take a while)...");
        if (!VMMDLL_InitializePlugins(h_)) {
            Log::Warn("VMMDLL_InitializePlugins failed.");
            return false;
        }

        /* wait for the procinfo plugin to finish (up to 60 s) */
        for (int attempt = 0; attempt < 600; attempt++) {
            char progress[8] = {};
            DWORD got = 0;
            if (VMMDLL_VfsReadU(h_, "\\misc\\procinfo\\progress_percent.txt", (PBYTE)progress, 3, &got, 0) == 0 &&
                atoi(progress) == 100)
                break;
            Sleep(100);
        }

        struct SizeCtx { ULONG64 size = 0; };
        SizeCtx ctx;
        VMMDLL_VFS_FILELIST2 list = {};
        list.dwVersion = VMMDLL_VFS_FILELIST_VERSION;
        list.h = &ctx;
        list.pfnAddFile = [](HANDLE h, LPCSTR name, ULONG64 cb, PVMMDLL_VFS_FILELIST_EXINFO) {
            if (strcmp(name, "dtb.txt") == 0) static_cast<SizeCtx*>(h)->size = cb;
        };
        list.pfnAddDirectory = [](HANDLE, LPCSTR, PVMMDLL_VFS_FILELIST_EXINFO) {};
        VMMDLL_VfsListU(h_, "\\misc\\procinfo\\", &list);
        if (!ctx.size) ctx.size = 0x80000;

        std::string text((size_t)ctx.size, '\0');
        DWORD got = 0;
        if (VMMDLL_VfsReadU(h_, "\\misc\\procinfo\\dtb.txt", (PBYTE)text.data(), (DWORD)ctx.size, &got, 0) != 0) {
            Log::Warn("Could not read dtb.txt.");
            return false;
        }
        text.resize(got);

        /*
         *  Line format (m_misc_procinfo.c): "%04x%7i %16llx %16llx %s" = index, pid, dtb, eprocess, name.
         *  index and pid can touch, so they are cut by width. Name is the 15-char EPROCESS name.
         *  Candidates: entries for our process name first, then unowned (pid 0) ones.
         */
        std::vector<uint64_t> named, unowned;
        std::istringstream lines(text);
        std::string line;
        while (std::getline(lines, line)) {
            if (line.size() < 12) continue;
            const int pid = atoi(line.substr(4, 7).c_str());
            std::istringstream rest(line.substr(11));
            uint64_t dtb = 0, eproc = 0;
            std::string name;
            if (!(rest >> std::hex >> dtb >> eproc >> name)) continue;
            if (pid == 0)
                unowned.push_back(dtb);
            else if (!name.empty() && strncmp(exe_name, name.c_str(), name.size()) == 0)
                named.push_back(dtb);
        }

        Log::Note("Trying %zu + %zu DTB candidates...", named.size(), unowned.size());
        for (const auto* list_ptr : { &named, &unowned }) {
            for (uint64_t dtb : *list_ptr) {
                VMMDLL_ConfigSet(h_, VMMDLL_OPT_PROCESS_DTB | pid_, dtb);
                entry = nullptr;
                if (VMMDLL_Map_GetModuleFromNameU(h_, pid_, exe_name, &entry, 0)) {
                    VMMDLL_MemFree(entry);
                    Log::Info("CR3/DTB fixed: DTB=0x%llx", dtb);
                    return true;
                }
            }
        }
        Log::Warn("Could not fix CR3/DTB - no working DTB found.");
        return false;
    }

    // ---- cache maintenance -------------------------------------------------------------------

    void Vmm::Maintain(int64_t now_us)
    {
        if (!h_ || !own_refresh_) return;

        /*
         *  Same periods MemProcFS's own refresh thread uses for a local FPGA (vmmproc.c):
         *  memory cache every 300 ms, page-table cache every 2 s. The *_PARTIAL calls expire a
         *  third of the cache each, so they run 3x as often. Both are just cache bookkeeping -
         *  no DMA traffic of their own. NOT done: the 5 s / 15 s process walks and the 5 min
         *  "slow" refresh (registry, services, users, kernel pool, physical memory map, and a
         *  full process walk) - that one is what lined up with the hitches every ~302 s.
         */
        if (now_us >= next_mem_refresh_) {
            VMMDLL_ConfigSet(h_, VMMDLL_OPT_REFRESH_FREQ_MEM_PARTIAL, 1);
            next_mem_refresh_ = now_us + 100000;   /* 300 ms / 3 */
        }
        if (now_us >= next_tlb_refresh_) {
            VMMDLL_ConfigSet(h_, VMMDLL_OPT_REFRESH_FREQ_TLB_PARTIAL, 1);
            next_tlb_refresh_ = now_us + 666667;   /* 2 s / 3 */
        }
    }

    void Vmm::ExpireCaches()
    {
        if (!h_) return;
        VMMDLL_ConfigSet(h_, VMMDLL_OPT_REFRESH_FREQ_MEM, 1);
        VMMDLL_ConfigSet(h_, VMMDLL_OPT_REFRESH_FREQ_TLB, 1);
    }

    // ---- reads -------------------------------------------------------------------------------

    bool Vmm::Read(uint64_t va, void* out, DWORD cb, DWORD flags)
    {
        memset(out, 0, cb);
        if (!h_ || !pid_ || !va) return false;
        DWORD got = 0;
        return VMMDLL_MemReadEx(h_, pid_, va, (PBYTE)out, cb, &got, flags) && got == cb;
    }

    // ---- scatter -----------------------------------------------------------------------------

    void Scatter::Create(Vmm& vmm, DWORD flags)
    {
        Destroy();
        vmm_   = &vmm;
        pid_   = vmm.Pid();
        flags_ = flags;
        if (vmm.Handle() && pid_)
            h_ = VMMDLL_Scatter_Initialize(vmm.Handle(), pid_, flags);
        if (!h_)
            Log::Warn("Scatter reads unavailable - falling back to single reads (slower).");
    }

    void Scatter::Destroy()
    {
        if (h_) VMMDLL_Scatter_CloseHandle(h_);
        h_ = nullptr;
        vmm_ = nullptr;
        queued_ = 0;
    }

    void Scatter::Add(uint64_t va, void* buf, DWORD cb, DWORD* cb_read)
    {
        if (cb_read) *cb_read = 0;
        if (!va || !buf || !cb) {
            if (buf && cb) memset(buf, 0, cb);
            return;
        }
        if (!h_) {
            /* no scatter support: read right away, callers don't need a second code path */
            const bool ok = vmm_ && vmm_->Read(va, buf, cb, flags_);
            if (cb_read) *cb_read = ok ? cb : 0;
            return;
        }
        /* PrepareEx zeroes the buffer now and fills it (and *cb_read) during Execute */
        if (VMMDLL_Scatter_PrepareEx(h_, va, cb, (PBYTE)buf, cb_read))
            queued_++;
    }

    void Scatter::Execute()
    {
        if (!h_ || !queued_) return;
        VMMDLL_Scatter_ExecuteRead(h_);
        VMMDLL_Scatter_Clear(h_, pid_, flags_);
        queued_ = 0;
    }
}
