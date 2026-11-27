#pragma once
#include "Types.h"
#include <initializer_list>

/*
 *  World-to-screen for a UE camera, all in double precision.
 *
 *  Everything stays double until the final pixel, and the per-frame work (axes, projection
 *  scale, the ring table for boxes) is done once in Setup(), so a projection is 3 dot products
 *  and one division.
 *
 *  Conventions (UE): X forward, Y right, Z up; FRotator in degrees; FOV is horizontal, so both
 *  axes scale by the half-width (square pixels).
 */
struct ScreenRect
{
    double l = 0, t = 0, r = 0, b = 0;
    double Height() const { return b - t; }
};

class Camera
{
public:
    static constexpr int    kRing    = 12;     /* points per cylinder cap: 30 deg apart, <= 3.5% under-size */
    static constexpr double kNearClip = 10.0;  /* UE's default near clip plane (cm) */

    /* false if the view is garbage (non-finite) - then nothing should be drawn this frame */
    bool Setup(const FMinimalViewInfo& view, double screen_w, double screen_h)
    {
        if (!view.Location.IsFinite() || !view.Rotation.IsFinite()) return false;

        constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
        const double p = view.Rotation.pitch * kDegToRad;
        const double y = view.Rotation.yaw   * kDegToRad;
        const double r = view.Rotation.roll  * kDegToRad;
        const double sp = std::sin(p), cp = std::cos(p);
        const double sy = std::sin(y), cy = std::cos(y);
        const double sr = std::sin(r), cr = std::cos(r);

        /* rows of UE's FRotationMatrix */
        fwd_   = { cp * cy,                 cp * sy,                 sp };
        right_ = { sr * sp * cy - cr * sy,  sr * sp * sy + cr * cy,  -sr * cp };
        up_    = { -(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp };
        loc_   = view.Location;

        /* positive range check so a NaN FOV also falls back */
        double fov = view.FOV;
        if (!(fov >= 1.0 && fov <= 170.0)) fov = 90.0;

        cx_    = screen_w * 0.5;
        cy_    = screen_h * 0.5;
        scale_ = cx_ / std::tan(fov * kDegToRad * 0.5);

        /* each ring point's offset (cos, sin, 0) dotted with the three axes */
        const Ring& ring = RingTable();
        for (int k = 0; k < kRing; k++) {
            ring_f_[k] = ring.c[k] * fwd_.x   + ring.s[k] * fwd_.y;
            ring_r_[k] = ring.c[k] * right_.x + ring.s[k] * right_.y;
            ring_u_[k] = ring.c[k] * up_.x    + ring.s[k] * up_.y;
        }
        return true;
    }

    /*
     *  false only when the point is behind the near plane. Off-screen points still project
     *  (possibly to negative coordinates) so a box partly off the edge keeps its real size.
     */
    bool WorldToScreen(const FVector& world, double& sx, double& sy) const
    {
        const FVector d = world - loc_;
        const double depth = d.Dot(fwd_);
        if (!(depth >= kNearClip)) return false;
        const double k = scale_ / depth;
        sx = cx_ + d.Dot(right_) * k;
        sy = cy_ - d.Dot(up_) * k;
        return true;
    }

    /*
     *  Screen rectangle around an upright cylinder (the enemy's capsule): axis through
     *  centre.x/centre.y, from z_bottom to z_top, given radius. Both end caps are sampled at
     *  kRing points and the 2D bounds taken.
     *
     *  Unlike "project head + foot, width = 0.4 * height", this stays correct when looking
     *  down or up at an enemy (the projected height shrinks while the real width doesn't).
     *  false if any part is behind the near plane.
     */
    bool ProjectCylinder(const FVector& centre, double z_bottom, double z_top, double radius, ScreenRect& out) const
    {
        double l = 1e300, t = 1e300, r = -1e300, b = -1e300;
        for (const double z : { z_bottom, z_top }) {
            const FVector d = FVector(centre.x, centre.y, z) - loc_;
            const double df = d.Dot(fwd_), dr = d.Dot(right_), du = d.Dot(up_);
            for (int k = 0; k < kRing; k++) {
                const double depth = df + radius * ring_f_[k];
                if (!(depth >= kNearClip)) return false;
                const double inv = scale_ / depth;
                const double x = cx_ + (dr + radius * ring_r_[k]) * inv;
                const double y = cy_ - (du + radius * ring_u_[k]) * inv;
                if (x < l) l = x;
                if (x > r) r = x;
                if (y < t) t = y;
                if (y > b) b = y;
            }
        }
        out = { l, t, r, b };
        return true;
    }

private:
    struct Ring { double c[kRing]; double s[kRing]; };
    static const Ring& RingTable()
    {
        static const Ring table = [] {
            Ring t{};
            for (int k = 0; k < kRing; k++) {
                const double a = 2.0 * 3.14159265358979323846 * k / kRing;
                t.c[k] = std::cos(a);
                t.s[k] = std::sin(a);
            }
            return t;
        }();
        return table;
    }

    FVector loc_, fwd_, right_, up_;
    double  cx_ = 0, cy_ = 0, scale_ = 1;
    double  ring_f_[kRing] = {}, ring_r_[kRing] = {}, ring_u_[kRing] = {};
};
