#pragma once
#include "../math/Types.h"
#include <cmath>

/*
 *  Player skeletons
 *  ==============
 *  The players use two rigs that are identical except for helper bones:
 *      rig 0 (slim)  - the base layout
 *      rig 1 (tall)  - one extra bone before the right arm (+1) and one more before the legs (+2)
 *  So every bone of the stick figure is "base index + shift * step", with shift 0 or 1.
 *
 *  The rig is told apart by the bone count, and when the count is one we have never seen, by
 *  which bone mirrors the left shoulder (see DetectShiftByMirror). If neither gives a clear
 *  answer, the enemy gets no skeleton and keeps the capsule box.
 */
namespace Skeleton
{
    /* the 17 bones of the stick figure, in this order */
    enum Slot
    {
        Head, Neck, Chest, Spine, Pelvis,
        LShoulder, LElbow, LHand,
        RShoulder, RElbow, RHand,
        LHip, LKnee, LFoot,
        RHip, RKnee, RFoot,
        kSlots
    };

    struct BoneDef { int base; int step; };   /* index = base + shift * step */

    inline constexpr BoneDef kBones[kSlots] = {
        { 8, 0 }, { 7, 0 }, { 6, 0 }, { 3, 0 }, { 74, 2 },   /* head, neck, chest, spine, pelvis */
        { 25, 0 }, { 26, 0 }, { 27, 0 },                     /* left arm */
        { 50, 1 }, { 51, 1 }, { 52, 1 },                     /* right arm */
        { 77, 2 }, { 78, 2 }, { 80, 2 },                     /* left leg */
        { 84, 2 }, { 85, 2 }, { 87, 2 },                     /* right leg */
    };

    inline constexpr int BoneIndex(int slot, int shift) { return kBones[slot].base + shift * kBones[slot].step; }

    /* the highest bone index used by rig 1, so the array must have more bones than this */
    inline constexpr int kMinBoneCount = 87 + 2 + 1;

    /* the 16 lines of the stick figure (slot pairs) */
    inline constexpr int kLines[][2] = {
        { Head, Neck }, { Neck, Chest }, { Chest, Spine }, { Spine, Pelvis },
        { Chest, LShoulder }, { LShoulder, LElbow }, { LElbow, LHand },
        { Chest, RShoulder }, { RShoulder, RElbow }, { RElbow, RHand },
        { Pelvis, LHip }, { LHip, LKnee }, { LKnee, LFoot },
        { Pelvis, RHip }, { RHip, RKnee }, { RKnee, RFoot },
    };
    inline constexpr int kLineCount = (int)(sizeof(kLines) / sizeof(kLines[0]));

    /* 0 or 1 from the bone count, -1 if the count is not one of the known rigs */
    inline int DetectShiftByCount(int bone_count)
    {
        switch (bone_count) {
        case 102: case 103:          return 0;
        case 94:  case 105: case 106: return 1;
        default:                     return -1;
        }
    }

    /*
     *  The right shoulder mirrors the left one (bone 25) across the mesh's Y axis, in component
     *  space. In rig 0 that is bone 50, in rig 1 bone 51. -1 unless one is clearly closer.
     */
    inline int DetectShiftByMirror(const FVector& l_shoulder, const FVector& bone50, const FVector& bone51)
    {
        const FVector mirror(l_shoulder.x, -l_shoulder.y, l_shoulder.z);
        const double d50 = (bone50 - mirror).Length();
        const double d51 = (bone51 - mirror).Length();
        if (!std::isfinite(d50) || !std::isfinite(d51)) return -1;
        if (d50 < d51 * 0.5) return 0;
        if (d51 < d50 * 0.5) return 1;
        return -1;
    }

    /* offset of FTransform::Translation inside each array element */
    inline constexpr uint64_t kTranslationOffset = 0x20;
    inline constexpr uint64_t kTransformSize     = sizeof(FTransform);
}
