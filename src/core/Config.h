#pragma once
#include <cstdint>
#include <string>

/*
 *  offsets.json - the game offsets. STRICT: every key must be there and valid, because the
 *  compiled-in values would be from an older game build. The program refuses to start otherwise.
 */
struct GameOffsets
{
    uint64_t UWorld           = 0;   /* RVA of the UWorld pointer slot (double dereference, see World.cpp) */
    uint64_t GameInstance     = 0;
    uint64_t GameState        = 0;
    uint64_t LocalPlayerArray = 0;
    uint64_t PlayerController = 0;
    uint64_t APawn            = 0;
    uint64_t RootComponent    = 0;
    uint64_t RelativeLocation = 0;
    uint64_t CameraManager    = 0;
    uint64_t CameraPrivate    = 0;   /* FMinimalViewInfo = CameraManager + CameraPrivate + 0x10 */
    uint64_t PlayerStateArray = 0;
    uint64_t SpawnedCharacter = 0;
    uint64_t PawnPrivate      = 0;
    uint64_t DamageHandler    = 0;
    uint64_t Health           = 0;   /* float on the DamageHandler */
    uint64_t WasAlly          = 0;   /* byte on the pawn */
    uint64_t Mesh             = 0;   /* ACharacter::Mesh */
    uint64_t BoneArray        = 0;   /* TArray<FTransform> on the Mesh, component space */
    uint64_t ComponentToWorld = 0;   /* FTransform on the Mesh */
};

/*
 *  settings.json - everything that can be tuned without rebuilding. OPTIONAL: a missing file or
 *  key keeps the default below; a key with a bad value is reported and keeps its default.
 */
struct Settings
{
    /* DMA */
    std::string device = "fpga://algo=0";  /* MemProcFS -device argument */
    bool memmap_auto = true;               /* -memmap auto: MemProcFS reads the physical memory map itself */
    bool background_refresh = false;       /* false = -norefresh + our own cheap refresh schedule (see Dma.cpp) */
    bool allow_paged_reads = false;        /* let MemProcFS try compressed/paged-out memory on the slow reads */
    bool fpga_register_fix = false;        /* DMALibrary's PCIe register write (experimental) */

    /* data thread timing */
    int tick_interval_us    = 2000;        /* hot read (camera + positions + health) every 2 ms */
    int resolve_interval_ms = 100;         /* re-walk PlayerState -> pawn -> components */
    int chain_interval_ms   = 1000;        /* re-walk UWorld -> ... -> PlayerController */

    /* enemies */
    float max_sane_health    = 200.f;      /* health outside (0, this] = bad read */
    float assumed_max_health = 100.f;      /* health bar is out of this unless more was seen */
    double min_mesh_world_distance = 500.0;

    /* box shape, world units (cm) around the RootComponent (capsule centre) */
    double box_head_above = 90.0;
    double box_foot_below = 100.0;
    double box_radius     = 38.0;          /* 38 = a 0.4 width/height aspect at eye level */

    /* skeleton (bones from the Mesh) */
    bool     skeleton           = true;    /* draw the stick figure */
    bool     box_from_bones     = true;    /* size the box from the bones; the capsule above is the fallback */
    double   bone_box_padding   = 0.06;    /* bone box grows by this fraction of its height on each side */
    double   max_bone_distance  = 3000.0;  /* a bone further than this (cm) from the enemy = bad read */
    uint32_t skeleton_color     = 0xFFFFFF;
    int      skeleton_thickness = 1;

    /* drawing */
    bool     esp_enabled   = true;         /* master switch */
    bool     box           = true;         /* draw the box */
    bool     box_outline   = true;         /* dark 1 px outline around the box */
    bool     vsync         = true;
    int      stale_ms      = 500;          /* data older than this isn't drawn (no frozen boxes) */
    uint32_t box_color     = 0xF02C56;     /* 0xRRGGBB */
    uint32_t outline_color = 0x202020;     /* must stay above the fuser's black key threshold */
    uint32_t bar_bg_color  = 0x282828;
    int      box_thickness = 2;
    bool     health_bar    = true;

    /* menu */
    uint32_t menu_accent = 0xF02C56;
    double   menu_scale  = 1.0;            /* on top of the monitor's DPI scale */
    int      menu_x      = -1;             /* top-left in pixels, -1 = centred */
    int      menu_y      = -1;
};

namespace Config
{
    bool LoadOffsets(const std::wstring& path, GameOffsets& out);
    void LoadSettings(const std::wstring& path, Settings& out);
    bool SaveSettings(const std::wstring& path, const Settings& s);   /* rewrites the whole file */
}
