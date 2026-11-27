#include "World.h"
#include "../core/Log.h"
#include "../core/Pacer.h"
#include "../dma/Dma.h"
#include "../math/Camera.h"
#include "Skeleton.h"

#include <algorithm>
#include <cstring>
#include <vector>

/*
 *  How a tick works
 *  ================
 *  The pointer walk ("resolve") from the PlayerState array down to each enemy's components
 *  changes at most a few times per round, so it is cached, and a normal tick is ONE scatter
 *  request:
 *      camera view + every enemy's health and position          (the data that moves)
 *    + live UWorld pointer, PlayerState array header + entries  (change detectors)
 *  If the world pointer, the array header or any array entry differs from what the cache was
 *  built from, the cache is rebuilt on the next tick (2 ms later). It is also rebuilt every
 *  resolve_interval_ms (100 ms) regardless, to pick up pawn / component swaps inside a
 *  PlayerState (e.g. SpawnedCharacter appearing after level start, RootComponent nulled).
 *
 *  Every read reports how many bytes it really got, so "read failed" and "the value is 0"
 *  are told apart everywhere - in the reject checks and in auto-recovery.
 */

namespace
{
    constexpr const char* kGameExe = "Valorant-Win64-Shipping.exe";
    constexpr int kMaxEnemies = EspFrame::kMaxBoxes;

    using dma::LooksLikePointer;

    /* ---- per-enemy state ------------------------------------------------------------------ */

    struct PawnFields
    {
        uint64_t damage_handler = 0, root = 0, mesh = 0;
        uint8_t  was_ally = 0;
        DWORD    ok_dh = 0, ok_root = 0, ok_mesh = 0, ok_ally = 0;
    };

    struct Enemy
    {
        /* resolve */
        uint64_t   player_state = 0;
        uint64_t   spawned = 0, priv = 0;     /* SpawnedCharacter, PawnPrivate */
        DWORD      ok_spawned = 0, ok_priv = 0;
        PawnFields f_spawned, f_priv;

        uint64_t pawn = 0, damage_handler = 0, root = 0, mesh = 0;
        uint8_t  was_ally = 0;
        bool     from_mesh = false;           /* position from Mesh because RootComponent is 0 */
        bool     pawn_fields_read = false;    /* the chosen pawn's field reads all succeeded */

        /* skeleton (resolve): the Mesh's bone array and which rig it is, -1 = no skeleton */
        uint64_t bone_data  = 0;
        int      bone_count = 0;
        int      shift      = -1;
        bool     rig_logged = false;           /* "unknown skeleton" was logged for this Mesh */

        /* hot read */
        float   health = 0;
        FVector pos;
        DWORD   ok_health = 0, ok_pos = 0;

        /* hot read, skeleton */
        bool         bones_queued = false;
        bool         bones_ok     = false;    /* every bone and the transform were read this tick */
        TArrayHeader hot_bone_hdr{};
        DWORD        ok_bone_hdr = 0;
        FTransform   c2w{};
        DWORD        ok_c2w = 0;
        FVector      bones[Skeleton::kSlots];
        DWORD        ok_bones[Skeleton::kSlots] = {};

        /* carried across resolves (matched by PlayerState, then pawn) */
        float   max_health   = 0;
        float   last_health  = 0;             /* last health that was read successfully */
        bool    drawn_before = false;
        int64_t fail_since   = 0;             /* first failed read of a drawn-before enemy, 0 = fine */
    };

    struct Chain
    {
        uint64_t world_ref = 0;               /* [base + UWorld] */
        uint64_t world = 0;                   /* [world_ref] */
        uint64_t game_instance = 0, game_state = 0;
        uint64_t local_player = 0, player_controller = 0;
        uint64_t local_pawn = 0, camera_manager = 0;
        bool Valid() const { return world && game_state && camera_manager; }
    };

    class Reader
    {
    public:
        Reader(dma::Vmm& vmm, const GameOffsets& off, Shared& sh) : vmm_(vmm), off_(off), sh_(sh) {}

        void Run();

    private:
        /* settings + status */
        void SyncSettings(Pacer& pacer);
        void SetLink(LinkState s) { sh_.status.link.store(s, std::memory_order_relaxed); }
        void CountRead(int64_t now);

        /* connection / process */
        bool EnsureAttached(int64_t now);
        void Reconnect(const char* why);
        void ResetScatters();
        void InvalidateAll();

        /* reads */
        bool RefreshChain();
        void Resolve(int64_t now);
        void ResolveBones();
        bool HotRead();

        /* output */
        void BuildAndPublish(int64_t read_time);
        void PublishEmpty();
        bool SkeletonWorld(const Enemy& e, FVector* world) const;
        bool ProjectSkeleton(const FVector* world, double* sx, double* sy, ScreenRect& rect) const;

        /* checks */
        bool Drawable(const Enemy& e) const;
        bool WantBones() const { return cfg_.skeleton || cfg_.box_from_bones; }
        bool BoneCandidate(const Enemy& e) const { return e.pawn && e.pawn != chain_.local_pawn && !e.was_ally && e.mesh; }
        void UpdateRecovery(int64_t now);

        dma::Vmm&          vmm_;
        const GameOffsets& off_;
        Shared&            sh_;
        Settings           cfg_;              /* this thread's copy of the live settings */
        uint32_t           cfg_version_ = 0;
        int                reads_ = 0;        /* hot reads since rate_t0_ */
        int64_t            rate_t0_ = 0;

        dma::Scatter hot_;    /* hot path: never resolves paged-out memory */
        dma::Scatter slow_;   /* chain + resolve */

        Chain   chain_;
        int64_t chain_time_ = 0;
        int64_t chain_fail_since_ = 0;        /* base + UWorld unreadable since (game closed?) */

        std::vector<Enemy> enemies_;
        TArrayHeader resolved_header_{};
        uint64_t     resolved_entries_[kMaxEnemies] = {};
        bool         resolve_needed_ = true;
        int          garbage_streak_ = 0;
        int64_t      resolve_time_ = 0;

        /* hot read change detectors */
        uint64_t     hot_world_ = 0;
        DWORD        ok_hot_world_ = 0;
        TArrayHeader hot_header_{};
        DWORD        ok_hot_header_ = 0;
        uint64_t     hot_entries_[kMaxEnemies] = {};
        bool         have_hot_header_ = false;

        FMinimalViewInfo view_{};
        DWORD            ok_view_ = 0;
        Camera           cam_;

        /* attach / recovery */
        int64_t next_attach_try_ = 0;
        bool    waiting_logged_ = false;
        int     recovery_stage_ = 0;          /* 0 fine, 1 caches dropped, 2 reconnected */
        int64_t stage_time_ = 0;
        int64_t unreadable_since_ = 0;
        bool    last_published_empty_ = false;
    };

    /* ---- connection ----------------------------------------------------------------------- */

    void Reader::ResetScatters()
    {
        hot_.Create(vmm_, dma::kFlagsFast);
        slow_.Create(vmm_, cfg_.allow_paged_reads ? dma::kFlagsFull : dma::kFlagsFast);
    }

    void Reader::InvalidateAll()
    {
        chain_ = {};
        chain_time_ = 0;
        enemies_.clear();
        resolved_header_ = {};
        have_hot_header_ = false;
        resolve_needed_ = true;
    }

    bool Reader::EnsureAttached(int64_t now)
    {
        if (vmm_.Pid() && vmm_.Base()) return true;
        if (now < next_attach_try_) return false;
        next_attach_try_ = now + 2000000;

        if (!vmm_.IsOpen()) {
            Log::Note("Opening the DMA device...");
            if (!vmm_.Open(dma::MakeOpenOptions(cfg_))) return false;
        }
        if (!waiting_logged_) {
            Log::Note("Waiting for %s...", kGameExe);
            waiting_logged_ = true;
        } else {
            /* -norefresh: MemProcFS won't notice a newly started game on its own */
            vmm_.RefreshProcessList();
        }
        if (!vmm_.Attach(kGameExe)) return false;

        Log::Info("Found the game (PID %lu), module base 0x%llx", vmm_.Pid(), vmm_.Base());
        waiting_logged_ = false;
        chain_fail_since_ = 0;
        ResetScatters();
        InvalidateAll();
        return true;
    }

    /*
     *  Heavy recovery: a brand-new DMA connection, the same as restarting this program. The
     *  game is not touched. Runs on this thread, the only one using the handle.
     */
    void Reader::Reconnect(const char* why)
    {
        PublishEmpty();
        Log::Note("Reconnecting DMA (%s) - takes a few seconds...", why);
        hot_.Destroy();
        slow_.Destroy();
        vmm_.Close();
        if (vmm_.Open(dma::MakeOpenOptions(cfg_)) && vmm_.Attach(kGameExe)) {
            Log::Info("Reconnected (PID %lu, base 0x%llx).", vmm_.Pid(), vmm_.Base());
            ResetScatters();
        } else {
            Log::Warn("Reconnect failed - will keep trying (or press Reconnect in the menu).");
            waiting_logged_ = false;
        }
        InvalidateAll();
    }

    /* ---- pointer chain: UWorld -> GameInstance -> LocalPlayer -> PlayerController ---------- */

    bool Reader::RefreshChain()
    {
        Chain c;
        DWORD ok = 0;
        uint64_t lp_data = 0;

        auto level = [&](uint64_t addr, uint64_t* out) -> bool {
            slow_.Add(addr, out, &ok);
            slow_.Execute();
            return ok == sizeof(uint64_t) && LooksLikePointer(*out);
        };

        /* double dereference: world_ref = [base + UWorld], UWorld = [world_ref] */
        slow_.Add(vmm_.Base() + off_.UWorld, &c.world_ref, &ok);
        slow_.Execute();
        if (ok != sizeof(uint64_t)) {
            chain_ = {};
            return false;   /* the module itself is unreadable - caller checks for a closed game */
        }
        chain_fail_since_ = 0;

        if (!LooksLikePointer(c.world_ref) || !level(c.world_ref, &c.world)) { chain_ = {}; return true; }

        DWORD ok_gi = 0, ok_gs = 0;
        slow_.Add(c.world + off_.GameInstance, &c.game_instance, &ok_gi);
        slow_.Add(c.world + off_.GameState, &c.game_state, &ok_gs);
        slow_.Execute();
        if (!ok_gi || !ok_gs || !LooksLikePointer(c.game_instance) || !LooksLikePointer(c.game_state)) { chain_ = {}; return true; }

        if (!level(c.game_instance + off_.LocalPlayerArray, &lp_data) ||
            !level(lp_data, &c.local_player) ||
            !level(c.local_player + off_.PlayerController, &c.player_controller)) { chain_ = {}; return true; }

        DWORD ok_pawn = 0, ok_cam = 0;
        slow_.Add(c.player_controller + off_.APawn, &c.local_pawn, &ok_pawn);
        slow_.Add(c.player_controller + off_.CameraManager, &c.camera_manager, &ok_cam);
        slow_.Execute();
        if (!ok_cam || !LooksLikePointer(c.camera_manager)) { chain_ = {}; return true; }
        if (!ok_pawn || !LooksLikePointer(c.local_pawn)) c.local_pawn = 0;

        if (c.world != chain_.world || c.game_state != chain_.game_state)
            resolve_needed_ = true;   /* level change */
        chain_ = c;
        return true;
    }

    /* ---- resolve: PlayerState array -> pawn -> components ----------------------------------- */

    void Reader::Resolve(int64_t now)
    {
        resolve_needed_ = false;
        resolve_time_ = now;

        TArrayHeader hdr = hot_header_;
        bool hdr_ok = have_hot_header_;
        if (!hdr_ok) {
            DWORD ok = 0;
            slow_.Add(chain_.game_state + off_.PlayerStateArray, &hdr, &ok);
            slow_.Execute();
            hdr_ok = ok == sizeof(hdr);
        }

        /*
         *  A header read while the game is changing the array shows garbage (e.g. a count of
         *  1207368192 during level loads). Keep the current enemies and try again next tick -
         *  the hot read sees the header differ from resolved_header_. Only if it stays garbage
         *  for ~50 tries is the list dropped (nothing must be drawn from it forever).
         */
        uint64_t entries[kMaxEnemies] = {};
        DWORD ok_entries = 0;
        bool usable = hdr_ok && hdr.count >= 0 && hdr.count <= kMaxEnemies && hdr.max >= hdr.count &&
                      (hdr.count == 0 || LooksLikePointer(hdr.data));
        const int n = usable ? hdr.count : 0;

        /* pass 1: the PlayerState pointers */
        if (usable && n > 0) {
            slow_.Add(hdr.data, entries, (DWORD)(n * sizeof(uint64_t)), &ok_entries);
            slow_.Execute();
            if (ok_entries != n * sizeof(uint64_t))
                usable = false;
        }
        if (!usable) {
            if (++garbage_streak_ <= 50) {
                resolve_needed_ = true;
                return;
            }
            hdr = {};
        }
        garbage_streak_ = 0;

        std::vector<Enemy> old;
        old.swap(enemies_);
        resolved_header_ = hdr;
        memcpy(resolved_entries_, entries, sizeof(resolved_entries_));
        if (!usable || n == 0) return;

        enemies_.resize(n);
        for (int i = 0; i < n; i++) {
            Enemy& e = enemies_[i];
            e.player_state = LooksLikePointer(resolved_entries_[i]) ? resolved_entries_[i] : 0;
        }

        /* pass 2: both pawn pointers of each PlayerState */
        for (Enemy& e : enemies_) {
            if (!e.player_state) continue;
            slow_.Add(e.player_state + off_.SpawnedCharacter, &e.spawned, &e.ok_spawned);
            slow_.Add(e.player_state + off_.PawnPrivate, &e.priv, &e.ok_priv);
        }
        slow_.Execute();

        /*
         *  Some PlayerStates hold non-pointer data at SpawnedCharacter (two floats, e.g.
         *  0x3F80000000000000). Validating first means garbage falls back to PawnPrivate
         *  instead of hiding the enemy behind a bad pawn.
         */
        for (Enemy& e : enemies_) {
            if (!e.ok_spawned || !LooksLikePointer(e.spawned)) e.spawned = 0;
            if (!e.ok_priv || !LooksLikePointer(e.priv)) e.priv = 0;
        }

        /* pass 3: DamageHandler, RootComponent, Mesh, WasAlly - for BOTH candidates, they can disagree */
        auto queue = [&](uint64_t pawn, PawnFields& f) {
            if (!pawn || pawn == chain_.local_pawn) return;
            slow_.Add(pawn + off_.DamageHandler, &f.damage_handler, &f.ok_dh);
            slow_.Add(pawn + off_.RootComponent, &f.root, &f.ok_root);
            slow_.Add(pawn + off_.Mesh, &f.mesh, &f.ok_mesh);
            slow_.Add(pawn + off_.WasAlly, &f.was_ally, &f.ok_ally);
        };
        for (Enemy& e : enemies_) {
            queue(e.spawned, e.f_spawned);
            if (e.priv != e.spawned) queue(e.priv, e.f_priv);
        }
        slow_.Execute();

        /*
         *  Pick the pawn. SpawnedCharacter can point at an old character the game has torn down
         *  (RootComponent cleared, DamageHandler and health still there) while PawnPrivate points
         *  at the live one; at level start SpawnedCharacter is often 0 and only PawnPrivate is set.
         *  The first candidate with a real DamageHandler and something to take a position from
         *  (RootComponent, or the Mesh when the game nulled the root) wins.
         */
        for (Enemy& e : enemies_) {
            if (e.priv == e.spawned) e.f_priv = e.f_spawned;
            for (PawnFields* f : { &e.f_spawned, &e.f_priv }) {
                if (!f->ok_dh   || !LooksLikePointer(f->damage_handler)) f->damage_handler = 0;
                if (!f->ok_root || !LooksLikePointer(f->root))           f->root = 0;
                if (!f->ok_mesh || !LooksLikePointer(f->mesh))           f->mesh = 0;
                if (!f->ok_ally) f->was_ally = 0;
            }
            auto usable = [](uint64_t pawn, const PawnFields& f) { return pawn && f.damage_handler && (f.root || f.mesh); };

            const PawnFields* f = &e.f_spawned;
            if (chain_.local_pawn && (e.spawned == chain_.local_pawn || e.priv == chain_.local_pawn)) {
                e.pawn = chain_.local_pawn;
                f = nullptr;
            } else if (usable(e.spawned, e.f_spawned)) {
                e.pawn = e.spawned;
            } else if (usable(e.priv, e.f_priv)) {
                e.pawn = e.priv;
                f = &e.f_priv;
            } else {
                /* neither works - keep the first; Drawable() rejects it */
                e.pawn = e.spawned ? e.spawned : e.priv;
                if (!e.spawned) f = &e.f_priv;
            }
            if (f) {
                e.damage_handler   = f->damage_handler;
                e.root             = f->root;
                e.mesh             = f->mesh;
                e.was_ally         = f->was_ally;
                /* the reads that matter: DamageHandler, RootComponent, and Mesh when there's no root */
                e.pawn_fields_read = f->ok_dh && f->ok_root && (f->root || f->ok_mesh);
            }
            e.from_mesh = !e.root && e.mesh;

            /* carry history over: same PlayerState first, else same pawn */
            const Enemy* prev = nullptr;
            for (const Enemy& o : old)
                if (o.player_state && o.player_state == e.player_state) { prev = &o; break; }
            if (!prev && e.pawn)
                for (const Enemy& o : old)
                    if (o.pawn == e.pawn) { prev = &o; break; }
            if (prev && (prev->pawn == e.pawn || !e.pawn)) {
                e.max_health   = prev->max_health;
                e.last_health  = prev->last_health;
                e.drawn_before = prev->drawn_before;
                e.fail_since   = prev->fail_since;
            }
            /* same Mesh: keep the rig, so it isn't detected again every resolve */
            if (prev && e.mesh && prev->mesh == e.mesh) {
                e.bone_data  = prev->bone_data;
                e.bone_count = prev->bone_count;
                e.shift      = prev->shift;
                e.rig_logged = prev->rig_logged;
            }

            /* a drawn-before enemy whose PlayerState or pawn can't be read any more is failing */
            const bool ps_failed   = e.player_state && !e.ok_spawned && !e.ok_priv;
            const bool pawn_failed = e.pawn && e.pawn != chain_.local_pawn && f && !e.pawn_fields_read;
            if ((ps_failed || pawn_failed) && e.drawn_before && e.last_health > 0 && !e.fail_since)
                e.fail_since = now;
        }

        if (WantBones()) ResolveBones();
    }

    /*
     *  pass 4: each Mesh's bone array header, and the rig (shift) from the bone count. Only when
     *  the count is not a known one, three bones are read to tell the rig by shoulder symmetry.
     */
    void Reader::ResolveBones()
    {
        const size_t n = enemies_.size();
        std::vector<TArrayHeader> hdr(n);
        std::vector<DWORD> ok(n, 0);
        for (size_t i = 0; i < n; i++)
            if (BoneCandidate(enemies_[i]))
                slow_.Add(enemies_[i].mesh + off_.BoneArray, &hdr[i], &ok[i]);
        slow_.Execute();

        struct Probe { FVector l, b50, b51; DWORD ok[3] = {}; bool queued = false; };
        std::vector<Probe> probe(n);
        bool any = false;
        auto bone_pos = [](uint64_t data, int index) {
            return data + (uint64_t)index * Skeleton::kTransformSize + Skeleton::kTranslationOffset;
        };

        for (size_t i = 0; i < n; i++) {
            Enemy& e = enemies_[i];
            const TArrayHeader& h = hdr[i];
            if (!BoneCandidate(e) || ok[i] != sizeof(TArrayHeader) || !LooksLikePointer(h.data) ||
                h.count < Skeleton::kMinBoneCount || h.count > 4096 || h.max < h.count) {
                e.bone_data = 0; e.bone_count = 0; e.shift = -1;
                continue;
            }
            e.bone_data = h.data;
            if (e.shift >= 0 && h.count == e.bone_count) continue;   /* same rig as before */

            e.bone_count = h.count;
            e.shift = Skeleton::DetectShiftByCount(h.count);
            if (e.shift < 0) {
                Probe& p = probe[i];
                slow_.Add(bone_pos(h.data, 25), &p.l, &p.ok[0]);
                slow_.Add(bone_pos(h.data, 50), &p.b50, &p.ok[1]);
                slow_.Add(bone_pos(h.data, 51), &p.b51, &p.ok[2]);
                p.queued = any = true;
            }
        }
        if (!any) return;

        slow_.Execute();
        for (size_t i = 0; i < n; i++) {
            const Probe& p = probe[i];
            if (!p.queued) continue;
            Enemy& e = enemies_[i];
            if (p.ok[0] == sizeof(FVector) && p.ok[1] == sizeof(FVector) && p.ok[2] == sizeof(FVector))
                e.shift = Skeleton::DetectShiftByMirror(p.l, p.b50, p.b51);
            /* not clear yet: tried again on the next resolve, logged once */
            if (!e.rig_logged) {
                if (e.shift < 0)
                    Log::Note("Unknown skeleton (%d bones) - that enemy gets the plain box for now.", e.bone_count);
                else
                    Log::Note("Skeleton with %d bones detected as rig %d by shoulder symmetry.", e.bone_count, e.shift);
                e.rig_logged = true;
            }
        }
    }

    /* ---- hot read: one request per tick --------------------------------------------------- */

    bool Reader::HotRead()
    {
        hot_.Add(chain_.world_ref, &hot_world_, &ok_hot_world_);
        hot_.Add(chain_.game_state + off_.PlayerStateArray, &hot_header_, &ok_hot_header_);
        const int n = (int)enemies_.size();
        DWORD ok_entries = 0;
        if (n > 0)
            hot_.Add(resolved_header_.data, hot_entries_, (DWORD)(n * sizeof(uint64_t)), &ok_entries);

        /* the camera in the SAME request as the positions, so both are from the same moment */
        hot_.Add(chain_.camera_manager + off_.CameraPrivate + 0x10, &view_, &ok_view_);

        for (Enemy& e : enemies_) {
            e.ok_health = e.ok_pos = 0;
            if (!e.pawn || e.pawn == chain_.local_pawn || e.was_ally) continue;   /* never drawn, skip the reads */
            if (e.damage_handler)
                hot_.Add(e.damage_handler + off_.Health, &e.health, &e.ok_health);
            const uint64_t comp = e.root ? e.root : e.mesh;
            if (comp)
                hot_.Add(comp + off_.RelativeLocation, &e.pos, &e.ok_pos);

            /* skeleton: only the translation of the 17 bones used (24 bytes each), plus the
               Mesh's transform, and the array header to follow the array if it moves */
            e.bones_queued = e.bones_ok = false;
            if (WantBones() && e.shift >= 0 && e.bone_data && e.mesh) {
                hot_.Add(e.mesh + off_.BoneArray, &e.hot_bone_hdr, &e.ok_bone_hdr);
                hot_.Add(e.mesh + off_.ComponentToWorld, &e.c2w, &e.ok_c2w);
                for (int s = 0; s < Skeleton::kSlots; s++)
                    hot_.Add(e.bone_data + (uint64_t)Skeleton::BoneIndex(s, e.shift) * Skeleton::kTransformSize +
                             Skeleton::kTranslationOffset, &e.bones[s], &e.ok_bones[s]);
                e.bones_queued = true;
            }
        }
        hot_.Execute();

        /* level change (or the world went away): rebuild everything */
        if (ok_hot_world_ != sizeof(uint64_t) || hot_world_ != chain_.world) {
            chain_ = {};
            enemies_.clear();
            have_hot_header_ = false;
            resolve_needed_ = true;
            return false;
        }

        have_hot_header_ = ok_hot_header_ == sizeof(TArrayHeader);
        if (!have_hot_header_ ||
            hot_header_.data != resolved_header_.data || hot_header_.count != resolved_header_.count ||
            (n > 0 && (ok_entries != n * sizeof(uint64_t) || memcmp(hot_entries_, resolved_entries_, n * sizeof(uint64_t)) != 0)))
            resolve_needed_ = true;   /* enemies added / removed / replaced */

        for (Enemy& e : enemies_) {
            if (!e.pawn || e.pawn == chain_.local_pawn || e.was_ally) continue;

            if (e.bones_queued) {
                bool ok = e.ok_c2w == sizeof(FTransform);
                for (int s = 0; s < Skeleton::kSlots; s++) ok = ok && e.ok_bones[s] == sizeof(FVector);
                e.bones_ok = ok;
                if (e.ok_bone_hdr == sizeof(TArrayHeader)) {
                    if (e.hot_bone_hdr.count != e.bone_count)
                        resolve_needed_ = true;                   /* different mesh or rig: detect again */
                    else if (LooksLikePointer(e.hot_bone_hdr.data))
                        e.bone_data = e.hot_bone_hdr.data;        /* array moved: next tick reads the new one */
                }
            }

            const bool wanted_health = e.damage_handler != 0;
            const bool wanted_pos    = (e.root || e.mesh);
            const bool health_ok = !wanted_health || e.ok_health == sizeof(float);
            const bool pos_ok    = !wanted_pos || e.ok_pos == sizeof(FVector);
            if (e.ok_health == sizeof(float)) e.last_health = e.health;
            if (!health_ok || !pos_ok) {
                if (e.drawn_before && e.last_health > 0 && !e.fail_since) e.fail_since = NowUs();
            } else if (e.pawn_fields_read) {
                e.fail_since = 0;
            }
        }
        return ok_view_ == sizeof(FMinimalViewInfo);
    }

    /* ---- checks --------------------------------------------------------------------------- */

    /* true if the enemy's data is good enough to draw (screen culling not counted) */
    bool Reader::Drawable(const Enemy& e) const
    {
        if (!e.player_state || (!e.ok_spawned && !e.ok_priv)) return false;   /* PlayerState unreadable */
        if (!e.pawn || e.pawn == chain_.local_pawn || e.was_ally) return false;
        if (!e.damage_handler || e.ok_health != sizeof(float))   return false;
        /* positive form so a NaN health (garbage) is rejected too */
        if (!(e.health > 0.f && e.health <= cfg_.max_sane_health)) return false;
        if (!e.root && !e.mesh)                                  return false;
        if (e.ok_pos != sizeof(FVector))                         return false;
        if (!e.pos.IsFinite() || e.pos.IsZero())                 return false;
        /* an attached mesh's RelativeLocation is a small offset like (0,0,-100), not a world position */
        if (e.from_mesh && e.pos.Length() < cfg_.min_mesh_world_distance) return false;
        return true;
    }

    /*
     *  Auto-recovery, only for enemies that were drawn before, are still listed by the game and
     *  were last seen alive (so a dead player whose memory gets paged out doesn't count).
     *  Reads failing for 1 s straight = unreadable. While anything is unreadable:
     *    after 2 s  -> expire MemProcFS's memory + page-table caches (cheap)
     *    3 s later  -> full DMA reconnect
     *    then at most one reconnect per minute.
     *  Stage 1 deliberately avoids VMMDLL_OPT_REFRESH_ALL, which would also run the full
     *  process walk and the 5-minute "slow" refresh (a ~200 ms hitch).
     */
    void Reader::UpdateRecovery(int64_t now)
    {
        int unreadable = 0;
        for (const Enemy& e : enemies_)
            if (e.fail_since && now - e.fail_since >= 1000000) unreadable++;

        if (unreadable == 0) {
            recovery_stage_ = 0;
            unreadable_since_ = 0;
            return;
        }
        if (!unreadable_since_) unreadable_since_ = now;

        if (recovery_stage_ == 0 && now - unreadable_since_ >= 2000000) {
            Log::Note("%d enemy(s) unreadable - expiring the DMA caches.", unreadable);
            vmm_.ExpireCaches();
            ResetScatters();
            recovery_stage_ = 1;
            stage_time_ = now;
        } else if ((recovery_stage_ == 1 && now - stage_time_ >= 3000000) ||
                   (recovery_stage_ == 2 && now - stage_time_ >= 60000000)) {
            Reconnect("enemy still unreadable");
            recovery_stage_ = 2;
            stage_time_ = NowUs();
            unreadable_since_ = 0;
        }
    }

    /* ---- output --------------------------------------------------------------------------- */

    void Reader::PublishEmpty()
    {
        if (last_published_empty_) return;
        EspFrame& f = sh_.frames.WriteSlot();
        f.count = 0;
        f.time_us = NowUs();
        sh_.frames.Publish();
        sh_.status.enemies.store(0, std::memory_order_relaxed);
        last_published_empty_ = true;
    }

    /*
     *  Bones -> world. false unless every bone was read, the transform is sane and every bone
     *  is near the enemy (a bad read can't put a skeleton somewhere else).
     */
    bool Reader::SkeletonWorld(const Enemy& e, FVector* world) const
    {
        using namespace Skeleton;
        if (!e.bones_ok || !e.c2w.IsValid()) return false;

        const FVector origin = e.c2w.Translation;
        const double  max_d  = cfg_.max_bone_distance;
        if ((origin - e.pos).Length() > max_d) return false;

        for (int s = 0; s < kSlots; s++) {
            if (!e.bones[s].IsFinite()) return false;
            world[s] = e.c2w.TransformPosition(e.bones[s]);
            if (!world[s].IsFinite() || (world[s] - origin).Length() > max_d) return false;
        }
        /* a collapsed skeleton (all bones in one spot) is a bad read, not a pose */
        return (world[Head] - world[Pelvis]).Length() >= 10.0 && (world[Head] - world[Neck]).Length() >= 1.0;
    }

    /*
     *  World bones -> screen. false (capsule box instead) if any bone is behind the camera.
     *  `rect` is the box from the bones: their bounds, the top raised from the head bone (which
     *  sits at the base of the skull) to roughly the top of the head, then padded.
     */
    bool Reader::ProjectSkeleton(const FVector* world, double* sx, double* sy, ScreenRect& rect) const
    {
        using namespace Skeleton;
        for (int s = 0; s < kSlots; s++)
            if (!cam_.WorldToScreen(world[s], sx[s], sy[s])) return false;

        double l = 1e300, t = 1e300, r = -1e300, b = -1e300;
        auto grow = [&](double x, double y) { l = std::min(l, x); r = std::max(r, x); t = std::min(t, y); b = std::max(b, y); };
        for (int s = 0; s < kSlots; s++) grow(sx[s], sy[s]);

        const FVector head_top = world[Head] + (world[Head] - world[Neck]) * 1.5;
        double hx, hy;
        if (cam_.WorldToScreen(head_top, hx, hy)) grow(hx, hy);

        const double pad = (b - t) * cfg_.bone_box_padding;
        rect = { l - pad, t - pad, r + pad, b + pad };
        return true;
    }

    void Reader::BuildAndPublish(int64_t read_time)
    {
        EspFrame& f = sh_.frames.WriteSlot();
        f.count = 0;
        f.time_us = read_time;

        const bool cam_ok = ok_view_ == sizeof(FMinimalViewInfo) &&
                            cam_.Setup(view_, (double)sh_.screen_w, (double)sh_.screen_h);
        const double sw = sh_.screen_w, sh = sh_.screen_h;

        for (Enemy& e : enemies_) {
            if (!Drawable(e)) continue;
            e.drawn_before = true;

            /* highest health seen, tracked before culling so it survives leaving the view */
            e.max_health = std::max({ cfg_.assumed_max_health, e.health, e.max_health });

            FVector world[Skeleton::kSlots];
            const bool have_bones = WantBones() && SkeletonWorld(e, world);

            /* RootComponent = capsule centre, Mesh origin = feet */
            const double centre_z = e.from_mesh ? e.pos.z + cfg_.box_foot_below : e.pos.z;

            if (!cam_ok || f.count >= EspFrame::kMaxBoxes) continue;

            /* skeleton first: when it is good, it also gives the box its real size */
            double bx[Skeleton::kSlots], by[Skeleton::kSlots];
            ScreenRect bone_rect;
            const bool skel = have_bones && ProjectSkeleton(world, bx, by, bone_rect);

            ScreenRect r;
            if (skel && cfg_.box_from_bones) {
                r = bone_rect;
            } else {
                /* fallback: fixed capsule */
                if (!cam_.ProjectCylinder(e.pos, centre_z - cfg_.box_foot_below, centre_z + cfg_.box_head_above, cfg_.box_radius, r))
                    continue;
            }

            /* tall limit is generous so a player right in front of the camera still gets a box */
            if (r.Height() < 4.0 || r.Height() > sh * 4.0) continue;
            if (r.r < 0 || r.l > sw || r.b < 0 || r.t > sh) continue;   /* entirely off-screen */

            EspBox& box = f.boxes[f.count++];
            box.l = (float)r.l; box.t = (float)r.t; box.r = (float)r.r; box.b = (float)r.b;
            box.hp = e.health / e.max_health;
            box.line_count = 0;
            if (skel && cfg_.skeleton) {
                for (int k = 0; k < Skeleton::kLineCount && k < EspBox::kMaxLines; k++) {
                    const int a = Skeleton::kLines[k][0], c = Skeleton::kLines[k][1];
                    box.lines[box.line_count++] = { (float)bx[a], (float)by[a], (float)bx[c], (float)by[c] };
                }
            }
        }

        sh_.frames.Publish();
        sh_.status.enemies.store(f.count, std::memory_order_relaxed);
        last_published_empty_ = false;
    }

    /* ---- settings + status ---------------------------------------------------------------- */

    /* takes a fresh copy when the menu changed something; applies what needs applying */
    void Reader::SyncSettings(Pacer& pacer)
    {
        const uint32_t v = sh_.settings.Version();
        if (v == cfg_version_) return;
        const bool paged = cfg_.allow_paged_reads;
        const int  tick  = cfg_.tick_interval_us;
        cfg_ = sh_.settings.Get();
        cfg_version_ = v;
        if (cfg_.tick_interval_us != tick) pacer.SetInterval(cfg_.tick_interval_us);
        if (cfg_.allow_paged_reads != paged && vmm_.Pid()) ResetScatters();
    }

    void Reader::CountRead(int64_t now)
    {
        reads_++;
        if (now - rate_t0_ >= 1000000) {
            sh_.status.reads_per_sec.store((int)(reads_ * 1000000LL / (now - rate_t0_)), std::memory_order_relaxed);
            reads_ = 0;
            rate_t0_ = now;
        }
    }

    /* ---- main loop ------------------------------------------------------------------------ */

    void Reader::Run()
    {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

        cfg_version_ = sh_.settings.Version();
        cfg_ = sh_.settings.Get();
        Pacer pacer(cfg_.tick_interval_us);
        if (!pacer.HighResolution())
            Log::Note("High-resolution timer unavailable (Windows older than 10 1803) - tick timing is coarser.");

        if (vmm_.Pid()) ResetScatters();
        rate_t0_ = NowUs();

        while (sh_.running.load(std::memory_order_relaxed)) {
            pacer.Wait();
            const int64_t tick_start = NowUs();

            SyncSettings(pacer);
            vmm_.Maintain(tick_start);

            /* the menu's Reconnect button - works even while the ESP is off */
            if (sh_.reconnect_request.exchange(false)) {
                Reconnect("requested from the menu");
                recovery_stage_ = 2;
                stage_time_ = NowUs();
                continue;
            }

            const bool attached = EnsureAttached(tick_start);
            sh_.status.pid.store(vmm_.Pid(), std::memory_order_relaxed);
            if (!attached) {
                SetLink(vmm_.IsOpen() ? LinkState::WaitingForGame : LinkState::NoDevice);
                PublishEmpty();
                Sleep(50);
                continue;
            }

            /* ESP off: nothing to draw, so don't keep the DMA device busy */
            if (!cfg_.esp_enabled) {
                SetLink(LinkState::Paused);
                PublishEmpty();
                Sleep(50);
                continue;
            }

            /* pointer chain: once a second, or right away when it's missing */
            if (!chain_.Valid() || tick_start - chain_time_ >= (int64_t)cfg_.chain_interval_ms * 1000) {
                const bool module_ok = RefreshChain();
                chain_time_ = NowUs();

                if (!module_ok) {
                    /* the game's own module can't be read: closed or restarted? */
                    if (!chain_fail_since_) chain_fail_since_ = tick_start;
                    if (tick_start - chain_fail_since_ >= 3000000) {
                        if (!vmm_.ProcessStillListed(kGameExe)) {
                            Log::Warn("The game is gone (closed or restarted).");
                            vmm_.Detach();
                            InvalidateAll();
                        }
                        chain_fail_since_ = 0;
                    }
                }
                if (!chain_.Valid()) {
                    SetLink(LinkState::Loading);
                    PublishEmpty();
                    Sleep(100);   /* menu / loading screen - check again shortly */
                    continue;
                }
            }

            if (resolve_needed_ || tick_start - resolve_time_ >= (int64_t)cfg_.resolve_interval_ms * 1000)
                Resolve(NowUs());

            const int64_t t_hot = NowUs();
            const bool hot_ok = HotRead();
            if (!chain_.Valid()) {   /* world changed under us */
                PublishEmpty();
                continue;
            }

            if (hot_ok) {
                BuildAndPublish(t_hot);
                SetLink(LinkState::InGame);
                CountRead(NowUs());
            } else {
                PublishEmpty();
            }

            UpdateRecovery(NowUs());
        }

        hot_.Destroy();
        slow_.Destroy();
    }
}

namespace World
{
    void Run(dma::Vmm& vmm, const GameOffsets& off, Shared& shared)
    {
        Reader r(vmm, off, shared);
        r.Run();
    }
}
