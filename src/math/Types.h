#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>

/*
 *  UE5 types, laid out exactly as in game memory so DMA reads can copy straight into them.
 *  UE5 uses doubles for world positions (Large World Coordinates).
 */

struct FVector
{
    double x = 0, y = 0, z = 0;

    constexpr FVector() = default;
    constexpr FVector(double X, double Y, double Z) : x(X), y(Y), z(Z) {}

    constexpr FVector operator+(const FVector& o) const { return { x + o.x, y + o.y, z + o.z }; }
    constexpr FVector operator-(const FVector& o) const { return { x - o.x, y - o.y, z - o.z }; }
    constexpr FVector operator*(double s)         const { return { x * s, y * s, z * s }; }

    constexpr double Dot(const FVector& o) const { return x * o.x + y * o.y + z * o.z; }
    double Length() const { return std::sqrt(Dot(*this)); }
    bool   IsFinite() const { return std::isfinite(x) && std::isfinite(y) && std::isfinite(z); }
    constexpr bool IsZero() const { return x == 0 && y == 0 && z == 0; }
};

/* memory order is Pitch, Yaw, Roll (degrees) */
struct FRotator
{
    double pitch = 0, yaw = 0, roll = 0;
    bool IsFinite() const { return std::isfinite(pitch) && std::isfinite(yaw) && std::isfinite(roll); }
};

/* the part of FMinimalViewInfo we read: Location, Rotation, FOV (horizontal, degrees) */
struct FMinimalViewInfo
{
    FVector  Location;
    FRotator Rotation;
    float    FOV = 0;
};

/* UE5 FQuat (doubles, 16-byte aligned) */
struct alignas(16) FQuat
{
    double x = 0, y = 0, z = 0, w = 1;

    /* rotates v by this (unit) quaternion */
    FVector Rotate(const FVector& v) const
    {
        /* t = 2 * (q x v);  v' = v + w * t + q x t */
        const FVector q(x, y, z);
        const FVector t(2.0 * (q.y * v.z - q.z * v.y), 2.0 * (q.z * v.x - q.x * v.z), 2.0 * (q.x * v.y - q.y * v.x));
        return v + t * w + FVector(q.y * t.z - q.z * t.y, q.z * t.x - q.x * t.z, q.x * t.y - q.y * t.x);
    }
    bool IsFinite() const { return std::isfinite(x) && std::isfinite(y) && std::isfinite(z) && std::isfinite(w); }
    double SizeSquared() const { return x * x + y * y + z * z + w * w; }
};

/* UE5 FTransform: Rotation, Translation, Scale3D (each padded to 0x20) */
struct alignas(16) FTransform
{
    FQuat   Rotation;
    FVector Translation;
    double  pad0 = 0;
    FVector Scale3D;
    double  pad1 = 0;

    /* local -> world, the same order as UE's TransformPosition: scale, rotate, translate */
    FVector TransformPosition(const FVector& p) const
    {
        return Rotation.Rotate(FVector(p.x * Scale3D.x, p.y * Scale3D.y, p.z * Scale3D.z)) + Translation;
    }
    bool IsValid() const
    {
        const double q = Rotation.SizeSquared();
        return Rotation.IsFinite() && Translation.IsFinite() && Scale3D.IsFinite() &&
               q > 0.9 && q < 1.1 && !Scale3D.IsZero();
    }
};

/* UE TArray header */
struct TArrayHeader
{
    uint64_t data  = 0;
    int32_t  count = 0;
    int32_t  max   = 0;
};

static_assert(sizeof(FVector) == 0x18, "FVector must be 3 doubles (UE5)");
static_assert(sizeof(FRotator) == 0x18, "FRotator must be 3 doubles (UE5)");
static_assert(offsetof(FMinimalViewInfo, Rotation) == 0x18, "FMinimalViewInfo layout");
static_assert(offsetof(FMinimalViewInfo, FOV) == 0x30, "FMinimalViewInfo layout");
static_assert(sizeof(TArrayHeader) == 0x10, "TArray header layout");
static_assert(sizeof(FQuat) == 0x20, "FQuat must be 4 doubles (UE5)");
static_assert(offsetof(FTransform, Translation) == 0x20, "FTransform layout");
static_assert(offsetof(FTransform, Scale3D) == 0x40, "FTransform layout");
static_assert(sizeof(FTransform) == 0x60, "FTransform must be 0x60 bytes (UE5)");
