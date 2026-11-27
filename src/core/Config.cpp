#include "Config.h"
#include "Json.h"
#include "Log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <set>

namespace
{
    /* just the file name: the full path holds the Windows user name, and logs get shared */
    std::string FileName(const std::wstring& path)
    {
        std::string s;
        for (wchar_t c : std::filesystem::path(path).filename().wstring()) s += (c < 128) ? (char)c : '?';
        return s;
    }

    /* "0x1D8", "1D8" (hex, as the offset tools write them) or a plain JSON number */
    bool ToOffset(const Json::Value& v, uint64_t& out)
    {
        if (v.type == Json::Value::Type::Number) {
            if (v.num < 0) return false;
            out = (uint64_t)v.num;
            return true;
        }
        if (v.type != Json::Value::Type::String || v.str.empty()) return false;
        char* end = nullptr;
        const unsigned long long x = strtoull(v.str.c_str(), &end, 16);
        if (end == v.str.c_str() || *end != '\0') return false;
        out = x;
        return true;
    }

    /* "#F02C56", "F02C56", "0xF02C56" or a number */
    bool ToColor(const Json::Value& v, uint32_t& out)
    {
        if (v.type == Json::Value::Type::Number) {
            out = (uint32_t)v.num & 0xFFFFFF;
            return true;
        }
        if (v.type != Json::Value::Type::String) return false;
        const char* p = v.str.c_str();
        if (*p == '#') p++;
        char* end = nullptr;
        const unsigned long x = strtoul(p, &end, 16);
        if (end == p || *end != '\0' || x > 0xFFFFFF) return false;
        out = (uint32_t)x;
        return true;
    }
}

namespace Config
{
    bool LoadOffsets(const std::wstring& path, GameOffsets& o)
    {
        const std::string name = FileName(path);
        std::string text, err;
        if (!Json::ReadFile(path, text)) {
            Log::Warn("Could not open %s", name.c_str());
            return false;
        }
        Json::Object obj;
        if (!Json::Parse(text, obj, err)) {
            Log::Warn("%s: %s", name.c_str(), err.c_str());
            return false;
        }

        struct Field { const char* key; uint64_t* dst; };
        const Field fields[] = {
            { "UWorld", &o.UWorld },                     { "GameInstance", &o.GameInstance },
            { "GameState", &o.GameState },               { "LocalPlayerArray", &o.LocalPlayerArray },
            { "PlayerController", &o.PlayerController }, { "APawn", &o.APawn },
            { "RootComponent", &o.RootComponent },       { "RelativeLocation", &o.RelativeLocation },
            { "CameraManager", &o.CameraManager },       { "CameraPrivate", &o.CameraPrivate },
            { "PlayerStateArray", &o.PlayerStateArray }, { "SpawnedCharacter", &o.SpawnedCharacter },
            { "PawnPrivate", &o.PawnPrivate },           { "DamageHandler", &o.DamageHandler },
            { "Health", &o.Health },                     { "WasAlly", &o.WasAlly },
            { "Mesh", &o.Mesh },                         { "BoneArray", &o.BoneArray },
            { "ComponentToWorld", &o.ComponentToWorld },
        };

        bool ok = true;
        std::set<std::string> known;
        for (const Field& f : fields) {
            known.insert(f.key);
            auto it = obj.find(f.key);
            if (it == obj.end()) {
                Log::Warn("offsets.json: \"%s\" is missing.", f.key);
                ok = false;
            } else if (!ToOffset(it->second, *f.dst)) {
                Log::Warn("offsets.json: \"%s\" has a bad value \"%s\".", f.key, it->second.str.c_str());
                ok = false;
            }
        }
        for (const auto& kv : obj)
            if (!known.count(kv.first))
                Log::Warn("offsets.json: unknown key \"%s\" (ignored).", kv.first.c_str());

        if (ok)
            Log::Info("Loaded %d offsets from %s", (int)(sizeof(fields) / sizeof(fields[0])), name.c_str());
        return ok;
    }

    void LoadSettings(const std::wstring& path, Settings& s)
    {
        const std::string name = FileName(path);
        std::string text, err;
        if (!Json::ReadFile(path, text)) {
            Log::Note("No settings.json - using the defaults.");
            return;
        }
        Json::Object obj;
        if (!Json::Parse(text, obj, err)) {
            Log::Warn("%s: %s - using the defaults.", name.c_str(), err.c_str());
            return;
        }

        std::set<std::string> used;
        auto get = [&](const char* key) -> const Json::Value* {
            used.insert(key);
            auto it = obj.find(key);
            return it == obj.end() ? nullptr : &it->second;
        };
        auto bad = [&](const char* key) { Log::Warn("settings.json: \"%s\" has a bad value - keeping the default.", key); };

        auto b = [&](const char* key, bool& dst) {
            if (const Json::Value* v = get(key)) {
                if (v->type == Json::Value::Type::Bool) dst = v->b; else bad(key);
            }
        };
        auto i = [&](const char* key, int& dst, int lo, int hi) {
            if (const Json::Value* v = get(key)) {
                if (v->type == Json::Value::Type::Number && v->num >= lo && v->num <= hi) dst = (int)v->num; else bad(key);
            }
        };
        auto f = [&](const char* key, float& dst, double lo, double hi) {
            if (const Json::Value* v = get(key)) {
                if (v->type == Json::Value::Type::Number && v->num >= lo && v->num <= hi) dst = (float)v->num; else bad(key);
            }
        };
        auto d = [&](const char* key, double& dst, double lo, double hi) {
            if (const Json::Value* v = get(key)) {
                if (v->type == Json::Value::Type::Number && v->num >= lo && v->num <= hi) dst = v->num; else bad(key);
            }
        };
        auto str = [&](const char* key, std::string& dst) {
            if (const Json::Value* v = get(key)) {
                if (v->type == Json::Value::Type::String && !v->str.empty()) dst = v->str; else bad(key);
            }
        };
        auto col = [&](const char* key, uint32_t& dst) {
            if (const Json::Value* v = get(key)) {
                if (!ToColor(*v, dst)) bad(key);
            }
        };

        str("device", s.device);
        b("memmap_auto", s.memmap_auto);
        b("background_refresh", s.background_refresh);
        b("allow_paged_reads", s.allow_paged_reads);
        b("fpga_register_fix", s.fpga_register_fix);

        i("tick_interval_us", s.tick_interval_us, 250, 100000);
        i("resolve_interval_ms", s.resolve_interval_ms, 10, 5000);
        i("chain_interval_ms", s.chain_interval_ms, 100, 60000);

        f("max_sane_health", s.max_sane_health, 1, 1e9);
        f("assumed_max_health", s.assumed_max_health, 1, 1e9);
        d("min_mesh_world_distance", s.min_mesh_world_distance, 0, 1e9);

        d("box_head_above", s.box_head_above, 0, 10000);
        d("box_foot_below", s.box_foot_below, 0, 10000);
        d("box_radius", s.box_radius, 1, 10000);

        b("skeleton", s.skeleton);
        b("box_from_bones", s.box_from_bones);
        d("bone_box_padding", s.bone_box_padding, 0, 1);
        d("max_bone_distance", s.max_bone_distance, 100, 1e6);
        col("skeleton_color", s.skeleton_color);
        i("skeleton_thickness", s.skeleton_thickness, 1, 10);

        b("esp_enabled", s.esp_enabled);
        b("box", s.box);
        b("box_outline", s.box_outline);
        b("vsync", s.vsync);
        i("stale_ms", s.stale_ms, 20, 60000);
        col("box_color", s.box_color);
        col("outline_color", s.outline_color);
        col("bar_bg_color", s.bar_bg_color);
        i("box_thickness", s.box_thickness, 1, 10);
        b("health_bar", s.health_bar);

        col("menu_accent", s.menu_accent);
        d("menu_scale", s.menu_scale, 0.5, 3.0);
        i("menu_x", s.menu_x, -1, 100000);
        i("menu_y", s.menu_y, -1, 100000);

        for (const auto& kv : obj)
            if (!used.count(kv.first) && kv.first.rfind("_", 0) != 0)   /* "_comment" style keys are allowed */
                Log::Warn("settings.json: unknown key \"%s\" (ignored).", kv.first.c_str());

        if (s.box_color == 0 || s.outline_color == 0 || s.bar_bg_color == 0 || s.skeleton_color == 0 || s.menu_accent == 0)
            Log::Warn("settings.json: a colour is pure black (000000) - the fuser keys black out, so it will be invisible.");

        Log::Info("Loaded settings from %s", name.c_str());
    }

    bool SaveSettings(const std::wstring& path, const Settings& s)
    {
        std::string out = "{\n    // Saved by the in-game menu (F1). Every key is explained in README.md.\n";
        bool first = true;
        std::string section;
        auto put = [&](const char* key, const std::string& value) {
            out += first ? "\n" : ",\n";
            first = false;
            out += section;
            section.clear();
            out += "    \"" + std::string(key) + "\": " + value;
        };
        auto sec = [&](const char* title) { section = std::string(first ? "" : "\n") + "    // --- " + title + " ---\n"; };
        auto b   = [&](const char* k, bool v) { put(k, v ? "true" : "false"); };
        auto i   = [&](const char* k, int v) { put(k, std::to_string(v)); };
        auto d   = [&](const char* k, double v) { char t[64]; snprintf(t, sizeof(t), "%.6g", v); put(k, t); };
        auto col = [&](const char* k, uint32_t v) { char t[16]; snprintf(t, sizeof(t), "\"#%06X\"", v & 0xFFFFFF); put(k, t); };
        auto str = [&](const char* k, const std::string& v) {
            std::string q = "\"";
            for (char c : v) { if (c == '"' || c == '\\') q += '\\'; q += c; }
            put(k, q + "\"");
        };

        sec("DMA");
        str("device", s.device);
        b("memmap_auto", s.memmap_auto);
        b("background_refresh", s.background_refresh);
        b("allow_paged_reads", s.allow_paged_reads);
        b("fpga_register_fix", s.fpga_register_fix);

        sec("timing");
        i("tick_interval_us", s.tick_interval_us);
        i("resolve_interval_ms", s.resolve_interval_ms);
        i("chain_interval_ms", s.chain_interval_ms);

        sec("enemies");
        d("max_sane_health", s.max_sane_health);
        d("assumed_max_health", s.assumed_max_health);
        d("min_mesh_world_distance", s.min_mesh_world_distance);

        sec("fallback box shape (cm around the RootComponent)");
        d("box_head_above", s.box_head_above);
        d("box_foot_below", s.box_foot_below);
        d("box_radius", s.box_radius);

        sec("skeleton");
        b("skeleton", s.skeleton);
        b("box_from_bones", s.box_from_bones);
        d("bone_box_padding", s.bone_box_padding);
        d("max_bone_distance", s.max_bone_distance);
        col("skeleton_color", s.skeleton_color);
        i("skeleton_thickness", s.skeleton_thickness);

        sec("drawing");
        b("esp_enabled", s.esp_enabled);
        b("box", s.box);
        b("box_outline", s.box_outline);
        b("vsync", s.vsync);
        i("stale_ms", s.stale_ms);
        col("box_color", s.box_color);
        col("outline_color", s.outline_color);
        col("bar_bg_color", s.bar_bg_color);
        i("box_thickness", s.box_thickness);
        b("health_bar", s.health_bar);

        sec("menu");
        col("menu_accent", s.menu_accent);
        d("menu_scale", s.menu_scale);
        i("menu_x", s.menu_x);
        i("menu_y", s.menu_y);
        out += "\n}\n";

        /* write a temp file, then swap it in, so a crash mid-write can't leave half a file */
        const std::wstring tmp = path + L".tmp";
        FILE* f = _wfopen(tmp.c_str(), L"wb");
        if (!f) {
            Log::Warn("Could not save settings.json.");
            return false;
        }
        const bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
        fclose(f);
        if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(tmp.c_str());
            Log::Warn("Could not save settings.json.");
            return false;
        }
        Log::Info("Settings saved.");
        return true;
    }

}
