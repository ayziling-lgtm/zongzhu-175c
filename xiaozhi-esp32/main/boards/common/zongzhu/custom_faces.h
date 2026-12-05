#pragma once
// Pure procedural vector renderer + part-level animations for the 20 illustrated Xiaozhi emotions.
// Strictly monochrome (#000000, #FFFFFF, and grayscale shades) on a normalized [-160..+160] canvas.
// Neutral (Idle), Speaking, Listening, Resting, and Dizzy remain on the classic capsule eye engine.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include "face_raster.h"
#include "eye_model.h"

namespace zongzhu_faces {

inline bool IsIllustrated(eyes::Mood m) {
    using eyes::Mood;
    switch (m) {
        case Mood::Happy:
        case Mood::Laughing:
        case Mood::Funny:
        case Mood::Sad:
        case Mood::Angry:
        case Mood::Crying:
        case Mood::Loving:
        case Mood::Embarrassed:
        case Mood::Surprised:
        case Mood::Shocked:
        case Mood::Thinking:
        case Mood::Winking:
        case Mood::Cool:
        case Mood::Relaxed:
        case Mood::Delicious:
        case Mood::Kissy:
        case Mood::Confident:
        case Mood::Sleepy:
        case Mood::Silly:
        case Mood::Confused:
            return true;
        default:
            return false;
    }
}

struct Pen {
    FaceRaster& raster;
    float cx;
    float cy;
    float k;

    void Poly(const Pt* points, int count, uint8_t gray = 255,
              lv_opa_t opacity = LV_OPA_COVER) const {
        if (count > FaceRaster::kMaxPoints)
            return;
        Pt mapped[FaceRaster::kMaxPoints];
        for (int i = 0; i < count; ++i)
            mapped[i] = {cx + points[i].x * k, cy + points[i].y * k};
        raster.Fill(mapped, count, gray, opacity);
    }

    void Strip(const Pt* top, const Pt* bottom, int count, uint8_t gray = 255,
               lv_opa_t opacity = LV_OPA_COVER) const {
        if (count < 2 || count > FaceRaster::kMaxPoints / 2)
            return;
        Pt contour[FaceRaster::kMaxPoints];
        for (int i = 0; i < count; ++i) {
            contour[i] = top[i];
            contour[count + i] = bottom[count - i - 1];
        }
        Poly(contour, count * 2, gray, opacity);
    }

    void Oval(float x, float y, float rx, float ry, uint8_t gray = 255,
              lv_opa_t opacity = LV_OPA_COVER) const {
        if (rx <= 0.25f || ry <= 0.25f || !opacity)
            return;
        constexpr int kSteps = 40;
        Pt points[kSteps];
        for (int i = 0; i < kSteps; ++i) {
            const float angle = 6.283185307f * i / kSteps;
            points[i] = {x + rx * std::cos(angle), y + ry * std::sin(angle)};
        }
        Poly(points, kSteps, gray, opacity);
    }

    void Circle(float x, float y, float radius, uint8_t gray = 255,
                lv_opa_t opacity = LV_OPA_COVER) const {
        Oval(x, y, radius, radius, gray, opacity);
    }

    void RRect(float x, float y, float width, float height, float radius, uint8_t gray = 255,
               lv_opa_t opacity = LV_OPA_COVER) const {
        if (width <= 0.4f || height <= 0.4f || !opacity)
            return;
        const float half_w = width * 0.5f, half_h = height * 0.5f;
        radius = std::clamp(radius, 0.0f, std::min(half_w, half_h));
        constexpr int kSteps = 7;
        Pt points[4 * (kSteps + 1)];
        int n = 0;
        for (int corner = 0; corner < 4; ++corner) {
            const float sx = corner == 0 || corner == 3 ? 1.0f : -1.0f;
            const float sy = corner < 2 ? 1.0f : -1.0f;
            for (int i = 0; i <= kSteps; ++i) {
                const float angle = (corner + static_cast<float>(i) / kSteps) * 1.570796327f;
                points[n++] = {x + sx * (half_w - radius) + radius * std::cos(angle),
                               y + sy * (half_h - radius) + radius * std::sin(angle)};
            }
        }
        Poly(points, n, gray, opacity);
    }

    void Line(float x1, float y1, float x2, float y2, float width, uint8_t gray = 255,
              lv_opa_t opacity = LV_OPA_COVER) const {
        if (width <= 0.2f || !opacity)
            return;
        const float direction = std::atan2(y2 - y1, x2 - x1);
        const float radius = std::max(0.5f / k, width * 0.5f);
        constexpr int kSteps = 8;
        Pt points[2 * (kSteps + 1)];
        int n = 0;
        for (int end = 0; end < 2; ++end) {
            const float x = end ? x1 : x2, y = end ? y1 : y2;
            for (int i = 0; i <= kSteps; ++i) {
                const float angle =
                    direction + (end - 0.5f + static_cast<float>(i) / kSteps) * 3.141592654f;
                points[n++] = {x + radius * std::cos(angle), y + radius * std::sin(angle)};
            }
        }
        Poly(points, n, gray, opacity);
    }

    void Arc(float x, float y, float radius, float start, float end, float width, uint8_t gray = 255,
             lv_opa_t opacity = LV_OPA_COVER) const {
        if (radius <= 0.5f || width <= 0.2f || end <= start || !opacity)
            return;
        constexpr float kDegrees = 0.01745329252f;
        constexpr int kCapSteps = 8;
        const int steps = std::clamp(static_cast<int>(std::ceil((end - start) / 9)), 2, 28);
        const float half = width * 0.5f;
        Pt outline[FaceRaster::kMaxPoints];
        int n = 0;
        auto add = [&](float center_x, float center_y, float angle, float r) {
            outline[n++] = {center_x + r * std::cos(angle), center_y + r * std::sin(angle)};
        };
        for (int i = 0; i <= steps; ++i)
            add(x, y, (start + (end - start) * i / steps) * kDegrees, radius + half);
        const float last = end * kDegrees, first = start * kDegrees;
        for (int i = 1; i < kCapSteps; ++i)
            add(x + radius * std::cos(last), y + radius * std::sin(last),
                last + i * 3.141592654f / kCapSteps, half);
        for (int i = steps; i >= 0; --i)
            add(x, y, (start + (end - start) * i / steps) * kDegrees, std::max(0.0f, radius - half));
        for (int i = 1; i < kCapSteps; ++i)
            add(x + radius * std::cos(first), y + radius * std::sin(first),
                first + (1.0f + static_cast<float>(i) / kCapSteps) * 3.141592654f, half);
        Poly(outline, n, gray, opacity);
    }

    void Bezier(Pt p0, Pt p1, Pt p2, float w, uint8_t g = 255,
                lv_opa_t opa = LV_OPA_COVER) const {
        constexpr int kSteps = 12;
        Pt prev = p0;
        for (int i = 1; i <= kSteps; ++i) {
            const float t = static_cast<float>(i) / kSteps;
            const float mt = 1.0f - t;
            const Pt cur = {mt * mt * p0.x + 2.0f * mt * t * p1.x + t * t * p2.x,
                            mt * mt * p0.y + 2.0f * mt * t * p1.y + t * t * p2.y};
            Line(prev.x, prev.y, cur.x, cur.y, w, g, opa);
            prev = cur;
        }
    }

    void SectorPoly(float x, float y, float rx, float ry, float sdeg, float edeg,
                    uint8_t g = 255) const {
        constexpr int kSteps = 18;
        Pt pts[kSteps + 1];
        for (int i = 0; i <= kSteps; ++i) {
            const float a = (sdeg + (edeg - sdeg) * i / kSteps) * 0.0174532925f;
            pts[i] = {x + rx * std::cos(a), y + ry * std::sin(a)};
        }
        Poly(pts, kSteps + 1, g);
    }

    void DMouth(float mx, float top_y, float rx, float depth, uint8_t g = 255,
                float tilt_deg = 0.0f) const {
        constexpr int kSteps = 22;
        Pt pts[kSteps + 1];
        const float cr = std::cos(tilt_deg * 0.0174532925f);
        const float sr = std::sin(tilt_deg * 0.0174532925f);
        for (int i = 0; i <= kSteps; ++i) {
            const float a = 3.14159265f * i / kSteps;
            const float lx = rx * std::cos(a);
            const float ly = depth * std::sin(a);
            pts[i] = {mx + lx * cr - ly * sr, top_y + lx * sr + ly * cr};
        }
        Poly(pts, kSteps + 1, g);
    }

    void Heart(float x, float y, float sz, float rot_deg = 0.0f, uint8_t g = 255,
               lv_opa_t opa = LV_OPA_COVER) const {
        if (sz <= 1.0f || opa == 0)
            return;
        const float cr = std::cos(rot_deg * 0.0174532925f);
        const float sr = std::sin(rot_deg * 0.0174532925f);
        auto tf = [&](float px, float py) -> Pt {
            return {x + px * cr - py * sr, y + px * sr + py * cr};
        };
        auto cbez = [](Pt p0, Pt p1, Pt p2, Pt p3, float t) -> Pt {
            const float mt = 1.0f - t;
            const float a = mt * mt * mt, b = 3.0f * mt * mt * t;
            const float c = 3.0f * mt * t * t, d = t * t * t;
            return {a * p0.x + b * p1.x + c * p2.x + d * p3.x,
                    a * p0.y + b * p1.y + c * p2.y + d * p3.y};
        };
        // Smooth symmetric plump cubic-Bezier heart (zero circle-triangle seams)
        const Pt top{0.0f, -0.21f * sz};
        const Pt c1r{0.18f * sz, -0.52f * sz}, c2r{0.58f * sz, -0.44f * sz}, side_r{0.49f * sz, -0.02f * sz};
        const Pt c3r{0.43f * sz,  0.22f * sz}, c4r{0.16f * sz,  0.37f * sz}, bot{0.0f, 0.45f * sz};
        const Pt c1l{-c1r.x, c1r.y}, c2l{-c2r.x, c2r.y}, side_l{-side_r.x, side_r.y};
        const Pt c3l{-c3r.x, c3r.y}, c4l{-c4r.x, c4r.y};

        constexpr int kSeg = 9;
        Pt pts[kSeg * 4];
        int idx = 0;
        for (int i = 0; i < kSeg; ++i)
            pts[idx++] = tf(cbez(top, c1r, c2r, side_r, static_cast<float>(i) / kSeg).x,
                            cbez(top, c1r, c2r, side_r, static_cast<float>(i) / kSeg).y);
        for (int i = 0; i < kSeg; ++i)
            pts[idx++] = tf(cbez(side_r, c3r, c4r, bot, static_cast<float>(i) / kSeg).x,
                            cbez(side_r, c3r, c4r, bot, static_cast<float>(i) / kSeg).y);
        for (int i = 0; i < kSeg; ++i)
            pts[idx++] = tf(cbez(bot, c4l, c3l, side_l, static_cast<float>(i) / kSeg).x,
                            cbez(bot, c4l, c3l, side_l, static_cast<float>(i) / kSeg).y);
        for (int i = 0; i < kSeg; ++i)
            pts[idx++] = tf(cbez(side_l, c2l, c1l, top, static_cast<float>(i) / kSeg).x,
                            cbez(side_l, c2l, c1l, top, static_cast<float>(i) / kSeg).y);
        Poly(pts, idx, g, opa);
    }

    void Droplet(float x, float y, float r, float tilt_deg = 0.0f, uint8_t g = 255,
                 lv_opa_t opa = LV_OPA_COVER) const {
        if (r <= 0.4f || opa == 0)
            return;
        const float cr = std::cos(tilt_deg * 0.0174532925f);
        const float sr = std::sin(tilt_deg * 0.0174532925f);
        auto tf = [&](float px, float py) -> Pt {
            return {x + px * cr - py * sr, y + px * sr + py * cr};
        };
        constexpr int N = 24;
        Pt pts[N];
        for (int i = 0; i < N; ++i) {
            const float a = 6.2831853f * i / N;
            const float sa = (a <= 3.14159265f) ? a : (6.2831853f - a);
            const float sign = (a <= 3.14159265f) ? 1.0f : -1.0f;
            const float dx = sign * r * std::sin(sa) * std::pow(std::max(0.0f, std::sin(sa * 0.5f)), 0.72f);
            const float dy = -r * 1.45f * std::cos(a) + 0.15f * r;
            pts[i] = tf(dx, dy);
        }
        Poly(pts, N, g, opa);
    }

    void TongueU(float ax, float ay, float len, float half_w, float ang_deg, uint8_t g = 255,
                 int crease_g = -1) const {
        const float cr = std::cos(ang_deg * 0.0174532925f);
        const float sr = std::sin(ang_deg * 0.0174532925f);
        auto tf = [&](float lx, float ly) -> Pt {
            return {ax + lx * cr - ly * sr, ay + lx * sr + ly * cr};
        };
        // Plump cartoon tongue: narrower root at mouth, softly flared rounded belly/tip
        const float w0 = half_w * 0.78f;
        const float w1 = half_w * 1.06f;
        constexpr int kSide = 4;
        constexpr int kArc = 12;
        Pt pts[2 + kSide + (kArc - 1) + kSide];
        int idx = 0;
        pts[idx++] = tf(-w0, -4.0f);
        pts[idx++] = tf(w0, -4.0f);
        for (int i = 1; i <= kSide; ++i) {
            const float u = static_cast<float>(i) / kSide;
            const float wy = w0 + (w1 - w0) * std::sin(u * 1.5707963f);
            pts[idx++] = tf(wy, -4.0f + (len + 4.0f) * u);
        }
        for (int i = 1; i < kArc; ++i) {
            const float a = 3.14159265f * i / kArc;
            pts[idx++] = tf(w1 * std::cos(a), len + w1 * 0.92f * std::sin(a));
        }
        for (int i = kSide; i >= 1; --i) {
            const float u = static_cast<float>(i) / kSide;
            const float wy = w0 + (w1 - w0) * std::sin(u * 1.5707963f);
            pts[idx++] = tf(-wy, -4.0f + (len + 4.0f) * u);
        }
        Poly(pts, idx, g);
        if (crease_g >= 0) {
            const Pt p0 = tf(0.0f, len * 0.16f);
            const Pt p1 = tf(-half_w * 0.08f, len * 0.55f);
            const Pt p2 = tf(0.0f, len + w1 * 0.25f);
            Bezier(p0, p1, p2, std::max(4.0f, half_w * 0.22f), static_cast<uint8_t>(crease_g));
        }
    }

    void Sparkle(float x, float y, float r, uint8_t g = 255, lv_opa_t opa = LV_OPA_COVER) const {
        if (r <= 1.0f || opa == 0)
            return;
        Line(x - r, y, x + r, y, std::max(2.5f, r * 0.28f), g, opa);
        Line(x, y - r, x, y + r, std::max(2.5f, r * 0.28f), g, opa);
    }

    void QMark(float x, float y, float sc = 1.0f, float tilt_deg = 0.0f, uint8_t g = 255) const {
        const float cr = std::cos(tilt_deg * 0.0174532925f);
        const float sr = std::sin(tilt_deg * 0.0174532925f);
        auto tf = [&](float px, float py) -> Pt {
            return {x + px * cr - py * sr, y + px * sr + py * cr};
        };
        constexpr int kSteps = 14;
        Pt prev = tf(14.0f * sc * std::cos(195.0f * 0.0174532925f),
                     -16.0f * sc + 14.0f * sc * std::sin(195.0f * 0.0174532925f));
        for (int i = 1; i <= kSteps; ++i) {
            const float a = (195.0f + (430.0f - 195.0f) * i / kSteps) * 0.0174532925f;
            const Pt cur = tf(14.0f * sc * std::cos(a), -16.0f * sc + 14.0f * sc * std::sin(a));
            Line(prev.x, prev.y, cur.x, cur.y, 9.5f * sc, g);
            prev = cur;
        }
        const Pt p1 = tf(6.0f * sc, -4.0f * sc);
        const Pt p2 = tf(-1.0f * sc, 12.0f * sc);
        Line(p1.x, p1.y, p2.x, p2.y, 9.5f * sc, g);
        const Pt pd = tf(-2.0f * sc, 28.0f * sc);
        Circle(pd.x, pd.y, 5.8f * sc, g);
    }
};

// Smooth periodic blink curve: returns 1.0 when open, dips toward 0.08 during a quick blink.
inline float QuickBlink(float t, float period, float phase = 0.0f) {
    const float u = std::fmod(t + phase, period);
    const float dur = 0.19f;
    if (u > period - dur) {
        const float k = std::sin(((u - (period - dur)) / dur) * 3.14159265f);
        return std::max(0.08f, 1.0f - 0.92f * k);
    }
    return 1.0f;
}

inline void DrawFace(FaceRaster& raster, eyes::Mood mood, float cx, float cy, float scale,
                     float t, float gx, float gy) {
    using eyes::Mood;
    constexpr uint8_t W = 255, LG = 222, G = 180, DG = 95, K = 0;

    // Slight gaze shift on whole face + extra parallax on pupils; 1.18x fills the 466px yellow circle
    const float k = scale * 1.18f;
    const Pen p{raster, cx + gx * 14.0f * k, cy + gy * 10.0f * k, k};
    const float px = gx * 11.0f;
    const float py = gy * 8.0f;

    switch (mood) {
        case Mood::Happy: {
            const float bounce = -5.0f * std::fabs(std::sin(t * 3.6f));
            const float m_depth = 74.0f + 5.0f * std::sin(t * 7.2f);
            p.Arc(-75.0f, -12.0f + bounce, 38.0f, 195.0f, 345.0f, 18.0f, W);
            p.Arc( 75.0f, -12.0f + bounce, 38.0f, 195.0f, 345.0f, 18.0f, W);
            const float my = 42.0f + bounce * 0.6f;
            p.DMouth(0.0f, my, 72.0f, m_depth, W);
            constexpr int N = 17;
            Pt top[N], bot[N];
            for (int i = 0; i < N; ++i) {
                const float a = 3.14159265f * i / (N - 1);
                const float lx = 46.0f * std::cos(a);
                const float y_b = my + m_depth * std::sqrt(std::max(0.0f, 1.0f - (lx / 72.0f) * (lx / 72.0f)));
                top[i] = {lx, my + 54.0f - 22.0f * std::sin(a)};
                bot[i] = {lx, y_b};
            }
            p.Strip(top, bot, N, G);
            break;
        }

        case Mood::Laughing: {
            const float beat = std::fabs(std::sin(t * 8.0f));
            const float by = -9.0f * beat;
            const float sq = 3.5f * beat;
            p.Line(-104.0f, -54.0f + by + sq, -34.0f, -26.0f + by, 16.0f, W);
            p.Line(-104.0f,   2.0f + by - sq, -34.0f, -26.0f + by, 16.0f, W);
            p.Line( 104.0f, -54.0f + by + sq,  34.0f, -26.0f + by, 16.0f, W);
            p.Line( 104.0f,   2.0f + by - sq,  34.0f, -26.0f + by, 16.0f, W);
            p.DMouth(0.0f, 34.0f + by * 0.5f, 84.0f + 3.0f * beat, 84.0f + 8.0f * beat, W);
            break;
        }

        case Mood::Funny: {
            const float bl = QuickBlink(t, 3.4f, 0.7f);
            const float ox = 6.0f * std::sin(t * 3.0f) + px;
            const float oy = 4.5f * std::cos(t * 3.0f) + py;
            p.Oval(-68.0f, -12.0f, 48.0f, 48.0f * bl, W);
            if (bl > 0.35f)
                p.Circle(-50.0f + ox, 0.0f + oy, 17.0f, K);
            p.Oval(62.0f, -34.0f, 48.0f, 48.0f * bl, W);
            if (bl > 0.35f)
                p.Circle(46.0f - ox * 0.7f, -52.0f + oy, 17.0f, K);

            // Seamless pivoted U-tongue anchored cleanly inside the smile (zero notch!)
            const float wag_deg = -26.0f + 12.0f * std::sin(t * 4.5f);
            p.TongueU(34.0f, 72.0f, 22.0f, 24.0f, wag_deg, W);
            p.Bezier({-34.0f, 78.0f}, {14.0f, 96.0f}, {56.0f, 54.0f}, 13.0f, W);

            // Sliding sweat droplets
            const float s1 = std::fmod(t * 0.75f, 1.0f);
            const float s2 = std::fmod(t * 0.75f + 0.5f, 1.0f);
            p.Droplet(130.0f, 10.0f + s1 * 18.0f, 11.0f, -10.0f, LG,
                      static_cast<lv_opa_t>(255 - s1 * 95));
            p.Droplet(142.0f, -30.0f + s2 * 16.0f, 7.0f, -12.0f, LG,
                      static_cast<lv_opa_t>(255 - s2 * 95));
            break;
        }

        case Mood::Sad: {
            const float sigh = 3.5f * std::sin(t * 1.4f);
            const float bl = QuickBlink(t, 4.1f, 1.2f);
            const float quiver = 1.5f * std::sin(t * 9.0f);
            for (int s : {-1, 1}) {
                const float ex = s * 66.0f;
                constexpr int N = 22;
                Pt pts[N];
                for (int i = 0; i < N; ++i) {
                    const float a = 6.2831853f * i / N;
                    const float x = ex + 42.0f * std::cos(a);
                    const float y = -2.0f + sigh + 33.0f * bl * std::sin(a);
                    const float yl = -9.0f + sigh + (x - ex) * s * 0.27f;
                    pts[i] = {x, std::max(y, yl)};
                }
                p.Poly(pts, N, W);
                if (bl > 0.35f)
                    p.Circle(ex - s * 4.0f + px * 0.5f, 4.0f + sigh + py * 0.4f, 13.0f, K);
                p.Line(ex - s * 39.0f, -20.0f + sigh, ex + s * 41.0f, 2.0f + sigh, 11.0f, W);
                p.Bezier({ex - s * 30.0f, -64.0f + sigh * 0.6f + quiver},
                         {ex - s * 6.0f, -36.0f + sigh * 0.6f},
                         {ex + s * 40.0f, -32.0f + sigh * 0.6f}, 11.0f, W);
                p.Bezier({ex - s * 26.0f, 33.0f + sigh}, {ex + s * 4.0f, 47.0f + sigh},
                         {ex + s * 34.0f, 31.0f + sigh}, 5.5f, DG);
            }
            // Small teardrop forming & falling from right eye (GIF-accurate!)
            const float td = std::fmod(t * 0.55f, 1.0f);
            if (td > 0.25f) {
                const float u = (td - 0.25f) / 0.75f;
                p.Droplet(96.0f, 24.0f + u * 48.0f, 8.5f * std::min(1.0f, u * 3.0f), 0.0f, LG,
                          static_cast<lv_opa_t>(255 * (1.0f - u * 0.85f)));
            }
            p.Bezier({-52.0f, 98.0f + sigh}, {0.0f, 48.0f + sigh + quiver},
                     {52.0f, 98.0f + sigh}, 12.5f, W);
            p.Bezier({-15.0f, 96.0f + sigh}, {0.0f, 85.0f + sigh}, {15.0f, 96.0f + sigh}, 4.5f, DG);
            break;
        }

        case Mood::Angry: {
            const float jx = 2.6f * std::sin(t * 36.0f);
            const float jy = 1.6f * std::cos(t * 43.0f);
            for (int s : {-1, 1}) {
                const float ex = s * 62.0f + jx * 0.6f;
                constexpr int N = 20;
                Pt pts[N];
                for (int i = 0; i < N; ++i) {
                    const float a = 6.2831853f * i / N;
                    const float x = ex + 23.0f * std::cos(a);
                    const float y = -6.0f + jy + 23.0f * std::sin(a);
                    const float yb = -34.0f + jy + (x - ex) * (-s) * (18.0f / 39.0f);
                    pts[i] = {x, std::max(y, yb)};
                }
                p.Poly(pts, N, W);
                p.Line(ex - s * 40.0f, -16.0f + jy, ex + s * 38.0f, -54.0f + jy, 15.0f, W);
            }
            // Pulsing 4-corner anger vein (💢)
            const float vp = 1.0f + 0.22f * std::fabs(std::sin(t * 6.0f));
            const float vx = 76.0f, vy = -104.0f;
            for (int sx : {-1, 1}) {
                for (int sy : {-1, 1}) {
                    p.Bezier({vx + sx * 22.0f * vp, vy + sy * 6.0f * vp},
                             {vx + sx * 7.0f * vp, vy + sy * 7.0f * vp},
                             {vx + sx * 6.0f * vp, vy + sy * 22.0f * vp}, 5.5f, W);
                }
            }
            // Trembling clenched snarl mouth
            p.Bezier({-50.0f + jx, 72.0f + jy}, {16.0f + jx, 56.0f + jy},
                     {46.0f + jx, 58.0f + jy}, 16.0f, W);
            p.Bezier({-52.0f + jx, 86.0f - jy}, {16.0f + jx, 76.0f},
                     {52.0f + jx, 88.0f + jy}, 15.0f, W);
            p.Line(46.0f + jx, 58.0f + jy, 52.0f + jx, 88.0f + jy, 13.0f, W);
            p.Bezier({-42.0f + jx, 79.0f}, {16.0f + jx, 67.0f}, {46.0f + jx, 73.0f}, 4.5f, K);
            break;
        }

        case Mood::Crying: {
            const float sob = std::fabs(std::sin(t * 5.4f));
            const float qx = 1.5f * std::sin(t * 24.0f);
            for (int s : {-1, 1}) {
                const float ex = s * 74.0f;
                p.Bezier({ex - s * 30.0f + qx, -78.0f + sob * 3.0f},
                         {ex - s * 8.0f, -48.0f + sob * 3.0f},
                         {ex + s * 38.0f, -44.0f + sob * 2.0f}, 11.0f, W);
                p.Bezier({ex - s * 30.0f, -26.0f + sob * 3.5f},
                         {ex + s * 2.0f, -6.0f + sob * 4.0f},
                         {ex + s * 34.0f, -18.0f + sob * 3.0f}, 12.0f, W);

                // Waterfall tear stream clipped cleanly to round face circle (R=152)
                const float x_in_top = ex - s * 14.0f, x_out_top = ex + s * 14.0f;
                const float x_in_bot = ex - s * 15.0f, x_out_bot = ex + s * 19.0f;
                constexpr float R = 152.0f;
                Pt stream[11];
                stream[0] = {x_in_top, -6.0f + sob * 3.0f};
                stream[1] = {x_out_top, -6.0f + sob * 3.0f};
                for (int i = 0; i <= 8; ++i) {
                    const float xk = x_out_bot + (x_in_bot - x_out_bot) * i / 8.0f;
                    const float yk = std::sqrt(std::max(0.0f, R * R - xk * xk));
                    stream[2 + i] = {xk, yk};
                }
                p.Poly(stream, 11, W);

                // Flowing tear-ripple beads cascading down the stream
                for (int d = 0; d < 2; ++d) {
                    const float ph = std::fmod(t * 1.45f + d * 0.5f + (s > 0 ? 0.25f : 0.0f), 1.0f);
                    const float ry = 8.0f + ph * 118.0f;
                    p.Oval(ex + s * 2.0f, ry, 7.0f, 11.0f, LG);
                }
            }
            // Sobbing wailing arch mouth
            constexpr int NM = 17;
            Pt top[NM], bot[NM];
            const float mh = 54.0f + 7.0f * sob;
            for (int i = 0; i < NM; ++i) {
                const float a = 3.14159265f * i / (NM - 1);
                const float lx = 48.0f * std::cos(a);
                top[i] = {lx, 100.0f - mh * std::sin(a)};
                bot[i] = {lx, 100.0f - 5.0f * std::sin(a)};
            }
            p.Strip(top, bot, NM, W);
            break;
        }

        case Mood::Loving: {
            // Double-beat lub-dub heart pulse + tiny floating mini-heart (GIF-inspired!)
            const float s1 = std::max(0.0f, std::sin(t * 3.8f));
            const float s2 = std::max(0.0f, std::sin(t * 3.8f - 0.85f));
            const float beat = 1.0f + 0.14f * s1 * s1 * s1 + 0.09f * s2 * s2 * s2;
            const float sway = 4.0f * std::sin(t * 1.9f);
            p.Heart(-70.0f + px * 0.4f, -24.0f + py * 0.4f, 102.0f * beat, -sway, W);
            p.Heart( 70.0f + px * 0.4f, -24.0f + py * 0.4f, 102.0f * beat,  sway, W);
            const float mh = std::fmod(t * 0.65f, 1.0f);
            p.Heart(0.0f, -66.0f - mh * 26.0f, 20.0f * (0.7f + 0.4f * std::sin(mh * 3.14159f)),
                    0.0f, LG, static_cast<lv_opa_t>(240 * std::sin(mh * 3.14159f)));
            p.Arc(0.0f, 30.0f, 56.0f, 32.0f, 148.0f, 13.0f, W);
            break;
        }

        case Mood::Embarrassed: {
            // Bright pure-white eyes clearly distinct from sleek light-gray sweat drops
            const float bl = QuickBlink(t, 3.3f, 0.4f);
            p.Oval(-56.0f + px * 0.3f, -18.0f + py * 0.3f, 21.0f, 21.0f * bl, W);
            p.Oval( 60.0f + px * 0.3f, -18.0f + py * 0.3f, 21.0f, 21.0f * bl, W);

            // Plump rounded bean mouth (thick curved white stroke + soft gray lower-right highlight)
            const float mq = 2.0f * std::sin(t * 8.5f);
            p.Bezier({-34.0f + mq, 76.0f}, {0.0f + mq, 58.0f}, {34.0f + mq, 76.0f}, 34.0f, W);
            p.Bezier({  4.0f + mq, 79.0f}, {20.0f + mq, 77.0f}, {34.0f + mq, 79.0f}, 20.0f, G);

            // 4 sleek light-gray staggered sliding sweat drops at outer perimeter
            struct DropSpec { float x, y, r, ph; };
            static constexpr DropSpec kDrops[4] = {
                {-132.0f,   2.0f, 14.0f, 0.00f},
                {  44.0f, -106.0f, 15.0f, 0.25f},
                { 104.0f,  -82.0f, 18.0f, 0.55f},
                { 136.0f,  -12.0f,  9.0f, 0.80f},
            };
            for (const auto& d : kDrops) {
                const float u = std::fmod(t * 0.62f + d.ph, 1.0f);
                const lv_opa_t opa = static_cast<lv_opa_t>(240 - u * 110);
                p.Droplet(d.x, d.y + u * 14.0f, d.r * (0.88f + 0.14f * std::sin(u * 3.14159f)),
                          0.0f, LG, opa);
            }
            break;
        }

        case Mood::Surprised: {
            const float bl = QuickBlink(t, 3.8f, 1.5f);
            const float lift = -5.0f * std::fabs(std::sin(t * 3.0f));
            const float dart = 6.0f * std::sin(t * 2.2f) + px;
            p.Arc(-74.0f, -76.0f + lift, 42.0f, 225.0f, 315.0f, 11.0f, W);
            p.Arc( 76.0f, -76.0f + lift, 42.0f, 225.0f, 315.0f, 11.0f, W);
            for (float ex : {-68.0f, 70.0f}) {
                p.Oval(ex, -20.0f, 48.0f, 48.0f * bl, W);
                if (bl > 0.35f)
                    p.Circle(ex + dart, -20.0f + py, 15.0f, K);
            }
            p.Oval(2.0f, 80.0f, 28.0f, 37.0f + 4.5f * std::sin(t * 3.0f), LG);
            break;
        }

        case Mood::Shocked: {
            const float jx = 3.0f * std::sin(t * 42.0f);
            const float jy = 2.6f * std::cos(t * 49.0f);
            const float jaw = 4.5f * std::fabs(std::sin(t * 22.0f));
            // 3 vertical shock lines pulsing above center (shocked.gif!)
            const float sh_h = 10.0f + 5.0f * std::fabs(std::sin(t * 14.0f));
            for (float sx : {-14.0f, 0.0f, 14.0f})
                p.Line(sx, -110.0f, sx, -110.0f + sh_h, 4.5f, LG);
            p.Arc(-74.0f, -80.0f - jaw * 0.5f, 44.0f, 220.0f, 320.0f, 11.0f, W);
            p.Arc( 76.0f, -80.0f - jaw * 0.5f, 44.0f, 220.0f, 320.0f, 11.0f, W);
            for (float ex : {-68.0f, 69.0f}) {
                p.Circle(ex + jx * 0.4f, -26.0f + jy * 0.4f, 52.0f, W);
                p.Circle(ex + jx * 0.4f, -26.0f + jy * 0.4f, 40.0f, K);
                p.Circle(ex + jx + px * 0.5f, -26.0f + jy + py * 0.5f, 11.0f, W);
            }
            p.Arc(-72.0f, -22.0f, 66.0f + std::fabs(jx), 125.0f, 168.0f, 5.5f, DG);
            p.Arc( 72.0f, -22.0f, 66.0f + std::fabs(jx),  12.0f,  55.0f, 5.5f, DG);

            const float mb = 128.0f + jaw;
            const Pt cav[4] = {{-33.0f, 44.0f}, {33.0f, 44.0f}, {42.0f, mb}, {-42.0f, mb}};
            p.Poly(cav, 4, DG);
            p.RRect(0.0f, mb - 4.0f, 84.0f, 14.0f, 6.0f, DG);
            const Pt tng[3] = {{-38.0f, mb}, {41.0f, mb - 32.0f}, {42.0f, mb}};
            p.Poly(tng, 3, G);
            p.RRect(4.0f, mb - 3.0f, 76.0f, 12.0f, 6.0f, G);
            p.RRect(0.0f + jx * 0.3f, 48.0f, 66.0f, 18.0f, 7.0f, W);
            break;
        }

        case Mood::Thinking: {
            const float bl = QuickBlink(t, 4.2f, 0.9f);
            const float look_x = 7.0f * std::sin(t * 1.5f) + px * 0.6f;
            const float look_y = 3.0f * std::cos(t * 2.1f) + py * 0.5f;
            const float tap = 3.5f * std::sin(t * 3.6f);
            p.Arc(-74.0f, -56.0f, 42.0f, 225.0f, 315.0f, 10.0f, W);
            p.Oval(-72.0f, -16.0f, 45.0f, 45.0f * bl, W);
            if (bl > 0.35f)
                p.Circle(-82.0f + look_x, -28.0f + look_y, 19.0f, K);

            p.Line(4.0f, -22.0f, 14.0f, 6.0f, 9.0f, W);
            p.Bezier({14.0f, 6.0f}, {16.0f, 16.0f}, {2.0f, 16.0f}, 9.0f, W);

            p.Arc(50.0f, -34.0f, 32.0f, 215.0f, 325.0f, 9.0f, W);
            p.Arc(56.0f, -4.0f, 30.0f, 210.0f, 335.0f, 10.0f, W);
            p.Bezier({-16.0f, 56.0f}, {6.0f, 44.0f}, {28.0f, 48.0f}, 11.0f, W);

            // Chin-resting hand with gently tapping index finger
            p.Line(-66.0f, 122.0f, -56.0f, 82.0f, 22.0f, W);
            p.Line(-58.0f, 118.0f, 32.0f, 98.0f + tap, 22.0f, W);
            const Pt palm[4] = {{-72.0f, 116.0f}, {-12.0f, 106.0f + tap * 0.4f},
                                {-8.0f, 148.0f}, {-64.0f, 148.0f}};
            p.Poly(palm, 4, W);

            const float qb = -5.5f * std::sin(t * 2.6f);
            const float qt = 9.0f * std::cos(t * 2.6f);
            p.QMark(108.0f, -86.0f + qb, 1.0f, qt, W);
            break;
        }

        case Mood::Winking: {
            // Periodic single-eye wink on the right ring-eye + left wink crinkle + 4-pt sparkle
            const float w_open = QuickBlink(t, 2.4f, 1.6f);
            p.Arc(-70.0f, -10.0f + (1.0f - w_open) * 4.0f, 40.0f, 205.0f, 335.0f, 13.0f, W);
            if (w_open > 0.25f) {
                p.Oval(68.0f, -32.0f, 48.0f, 48.0f * w_open, W);
                p.Oval(68.0f, -32.0f, 36.0f, 36.0f * w_open, K);
                p.Circle(78.0f + 3.0f * std::sin(t * 2.2f) + px * 0.4f,
                         -44.0f * w_open + (1.0f - w_open) * (-32.0f), 12.0f * w_open, W);
            } else {
                p.Arc(68.0f, -12.0f, 38.0f, 205.0f, 335.0f, 13.0f, W);
            }
            const float sp = 0.5f + 0.5f * std::sin(t * 5.2f);
            p.Sparkle(-112.0f, -54.0f, 7.0f + 5.0f * sp, W, static_cast<lv_opa_t>(120 + 135 * sp));
            p.Arc(0.0f, 32.0f, 54.0f, 30.0f, 150.0f, 13.0f, W);
            break;
        }

        case Mood::Cool: {
            const float nod = 3.5f * std::sin(t * 2.0f);
            for (int s : {-1, 1}) {
                const float lx = s * 72.0f;
                constexpr int NL = 21;
                Pt pts[NL];
                pts[0] = {lx - 58.0f, -54.0f + nod};
                pts[1] = {lx + 58.0f, -54.0f + nod};
                for (int i = 0; i < NL - 2; ++i) {
                    const float a = 3.14159265f * i / (NL - 3);
                    pts[2 + i] = {lx + 58.0f * std::cos(a), -22.0f + nod + 50.0f * std::sin(a)};
                }
                p.Poly(pts, NL, W);
                p.RRect(lx, -38.0f + nod, 120.0f, 34.0f, 12.0f, W);
            }
            p.RRect(0.0f, -49.0f + nod, 272.0f, 16.0f, 7.0f, W);
            p.RRect(0.0f, -42.0f + nod, 52.0f, 15.0f, 5.0f, W);

            // Double diagonal gray lens glints sweeping across both Wayfarer lenses (cool.gif!)
            const float gp = std::fmod(t * 0.45f, 1.0f);
            if (gp < 0.52f) {
                const float u = gp / 0.52f;
                for (int s : {-1, 1}) {
                    const float gx0 = s * 72.0f - 34.0f + u * 62.0f;
                    if (std::fabs(gx0 - s * 72.0f) < 32.0f) {
                        p.Line(gx0 - 6.0f, -42.0f + nod, gx0 - 18.0f, 8.0f + nod, 7.5f, G);
                        p.Line(gx0 + 6.0f, -42.0f + nod, gx0 - 6.0f, 8.0f + nod, 4.0f, G);
                    }
                }
            }
            p.Arc(0.0f, 34.0f + nod * 0.4f, 48.0f, 28.0f, 112.0f, 13.0f, W);
            break;
        }

        case Mood::Relaxed: {
            const float br = 4.5f * std::sin(t * 1.15f);
            p.Arc(-68.0f, -28.0f + br, 40.0f, 22.0f, 158.0f, 13.0f, W);
            p.Arc( 70.0f, -28.0f + br, 40.0f, 22.0f, 158.0f, 13.0f, W);
            p.Arc(  2.0f,  36.0f + br * 0.7f, 50.0f, 30.0f, 150.0f, 13.0f, W);
            break;
        }

        case Mood::Delicious: {
            const float by = -3.5f * std::fabs(std::sin(t * 3.4f));
            const float lick_deg = -32.0f + 16.0f * std::sin(t * 4.4f);
            p.Arc(-66.0f, -20.0f + by, 38.0f, 200.0f, 340.0f, 13.0f, W);
            p.Arc( 68.0f, -20.0f + by, 38.0f, 200.0f, 340.0f, 13.0f, W);
            // Draw plump tongue BEHIND the white smile line so the smile overlaps the tongue root
            p.TongueU(24.0f, 52.0f, 42.0f, 26.0f, lick_deg, LG, K);
            p.Bezier({-74.0f, 24.0f}, {0.0f, 86.0f}, {68.0f, 20.0f}, 13.0f, W);
            break;
        }

        case Mood::Kissy: {
            const float bl = QuickBlink(t, 3.6f, 0.5f);
            const float pk = 0.5f + 0.5f * std::sin(t * 3.6f);  // 0..1 pucker & blow-kiss cycle
            p.Arc(-72.0f, -46.0f - pk * 3.0f, 38.0f, 205.0f, 315.0f, 10.0f, W);
            p.Oval(-55.0f + px * 0.4f, -18.0f + py * 0.4f, 18.0f, 25.0f * bl, W);
            p.Arc( 68.0f, -12.0f, 36.0f, 200.0f, 340.0f, 12.0f, W);

            const float lr = 14.0f + 2.5f * pk;
            p.Arc(12.0f + pk * 3.0f, 46.0f, lr, 255.0f, 455.0f, 11.0f, W);
            p.Arc(12.0f + pk * 3.0f, 74.0f, lr, 260.0f, 465.0f, 11.0f, W);

            // Floating & pulsing smooth cubic-Bezier blown heart
            const float hx = 96.0f + pk * 10.0f;
            const float hy = 52.0f - pk * 10.0f;
            const float hsz = 62.0f + pk * 11.0f;
            p.Heart(hx, hy, hsz, -14.0f + pk * 8.0f, W);
            break;
        }

        case Mood::Confident: {
            const float brow_lift = -5.0f * std::fabs(std::sin(t * 2.2f));
            const float slide = 4.0f * std::sin(t * 1.5f) + px * 0.35f;
            p.Line(-104.0f, -66.0f, -26.0f, -46.0f, 13.0f, W);
            p.Arc(72.0f, -38.0f + brow_lift, 46.0f, 215.0f, 330.0f, 13.0f, W);

            p.SectorPoly(-50.0f + slide, -24.0f, 25.0f, 27.0f, 0.0f, 180.0f, W);
            p.Line(-108.0f, -26.0f, -25.0f + std::max(0.0f, slide), -26.0f, 13.0f, W);

            p.SectorPoly(84.0f + slide, -24.0f, 25.0f, 27.0f, 0.0f, 180.0f, W);
            p.Line(26.0f, -26.0f, 109.0f + std::max(0.0f, slide), -26.0f, 13.0f, W);

            p.Line(-34.0f, 84.0f, 8.0f, 84.0f, 13.0f, W);
            p.Arc(8.0f, 36.0f + brow_lift * 0.3f, 48.0f, 22.0f, 90.0f, 13.0f, W);
            break;
        }

        case Mood::Sleepy: {
            const float br = std::sin(t * 1.05f);
            p.Arc(-68.0f, -20.0f + br * 3.5f, 42.0f, 22.0f, 158.0f, 13.0f, W);
            p.Arc( 72.0f, -20.0f + br * 3.5f, 42.0f, 22.0f, 158.0f, 13.0f, W);
            p.Circle(2.0f, 80.0f + br * 2.0f, 19.0f + br * 3.5f, W);

            // Three staggered floating 'z' 'Z' 'Z' letters (sleepy.gif!)
            for (int idx = 0; idx < 3; ++idx) {
                const float u = std::fmod(t * 0.38f + idx * 0.33f, 1.0f);
                const float zx = 48.0f + idx * 24.0f + u * 16.0f;
                const float zy = -46.0f - idx * 20.0f - u * 24.0f;
                const float zs = (11.0f + idx * 4.5f) * (0.85f + 0.25f * u);
                const float w = 6.0f + idx * 1.0f;
                const lv_opa_t opa = static_cast<lv_opa_t>(
                    245.0f * std::sin(u * 3.14159265f) + 10.0f);
                p.Line(zx - zs, zy - zs, zx + zs, zy - zs, w, W, opa);
                p.Line(zx + zs, zy - zs, zx - zs, zy + zs, w, W, opa);
                p.Line(zx - zs, zy + zs, zx + zs, zy + zs, w, W, opa);
            }
            break;
        }

        case Mood::Silly: {
            const float bl = QuickBlink(t, 3.7f, 2.0f);
            const float wag = 7.0f * std::sin(t * 4.2f);
            // 100% smooth curved asymmetric oval mouth (zero straight lines, zero sharp corners)
            const float cr = std::cos(-6.5f * 0.0174532925f);
            const float sr = std::sin(-6.5f * 0.0174532925f);
            auto tm = [&](float lx, float ly) -> Pt {
                return {2.0f + lx * cr - ly * sr, 50.0f + lx * sr + ly * cr};
            };
            constexpr int NM = 36;
            Pt mpts[NM];
            for (int i = 0; i < NM; ++i) {
                const float a = 6.2831853f * i / NM;
                const float sa = std::sin(a);
                mpts[i] = tm(68.0f * std::cos(a), (sa < 0.0f ? 15.0f : 46.0f) * sa);
            }
            p.Poly(mpts, NM, DG);

            // Tongue top edge follows the exact curved top arc of the rotated mouth
            constexpr int NT = 36;
            Pt tpts[NT];
            int tidx = 0;
            for (int i = 0; i <= 8; ++i) {
                const float lx = -30.0f + 62.0f * i / 8.0f;
                const float ly = -15.0f * std::sqrt(std::max(0.0f, 1.0f - (lx / 68.0f) * (lx / 68.0f)));
                tpts[tidx++] = tm(lx, ly);
            }
            const Pt r0 = tm(32.0f, -15.0f * std::sqrt(1.0f - (32.0f / 68.0f) * (32.0f / 68.0f)));
            for (int i = 1; i <= 5; ++i) {
                const float u = static_cast<float>(i) / 5.0f;
                const float sw = wag * std::pow(u, 1.4f);
                tpts[tidx++] = {r0.x - 4.0f * u + 2.0f * std::sin(u * 3.14159265f) + sw,
                                r0.y + (96.0f - r0.y) * u};
            }
            for (int i = 1; i <= 15; ++i) {
                const float a = 3.14159265f * i / 16.0f;
                tpts[tidx++] = {-3.0f + wag + 31.0f * std::cos(a), 96.0f + 31.0f * std::sin(a)};
            }
            const Pt l0 = tm(-30.0f, -15.0f * std::sqrt(1.0f - (30.0f / 68.0f) * (30.0f / 68.0f)));
            for (int i = 5; i >= 1; --i) {
                const float u = static_cast<float>(i) / 5.0f;
                const float sw = wag * std::pow(u, 1.4f);
                tpts[tidx++] = {l0.x - 4.0f * std::sin(u * 2.04f) + sw, l0.y + (96.0f - l0.y) * u};
            }
            p.Poly(tpts, tidx, LG);
            p.Bezier({3.0f, 55.0f}, {-3.0f + wag * 0.45f, 76.0f}, {-3.0f + wag, 102.0f}, 7.5f, K);

            const float rx = 6.5f * std::sin(t * 2.7f);
            const float ry = 5.0f * std::cos(t * 2.7f);
            p.Oval(-70.0f, -32.0f, 50.0f, 50.0f * bl, W);
            if (bl > 0.35f)
                p.Circle(-84.0f + rx + px * 0.6f, -14.0f + ry + py * 0.6f, 17.0f, K);
            p.Oval(70.0f, -42.0f, 50.0f, 50.0f * bl, W);
            if (bl > 0.35f)
                p.Circle(52.0f - rx + px * 0.6f, -58.0f - ry + py * 0.6f, 17.0f, K);
            break;
        }

        case Mood::Confused: {
            const float bl = QuickBlink(t, 3.9f, 0.3f);
            const float look = 6.5f * std::sin(t * 1.7f) + px * 0.6f;
            const float tilt = 2.5f * std::sin(t * 2.2f);
            p.Arc(-68.0f, -32.0f - tilt, 44.0f, 210.0f, 322.0f, 12.0f, W);
            p.Oval(-44.0f + look, -8.0f + py * 0.5f, 20.0f, 20.0f * bl, W);

            constexpr int N = 20;
            Pt pts[N];
            for (int i = 0; i < N; ++i) {
                const float a = 6.2831853f * i / N;
                const float x = 78.0f + look * 0.7f + 22.0f * std::cos(a);
                const float y = 4.0f + py * 0.4f + 22.0f * bl * std::sin(a);
                const float yb = -24.0f + tilt + (x - 26.0f) * (22.0f / 86.0f);
                pts[i] = {x, std::max(y, yb)};
            }
            p.Poly(pts, N, W);
            p.Line(26.0f, -26.0f + tilt, 112.0f, -4.0f + tilt, 12.0f, W);
            p.Bezier({-32.0f, 96.0f}, {-4.0f, 82.0f + tilt}, {24.0f, 80.0f}, 12.0f, W);

            const float qw = 13.0f * std::sin(t * 3.0f);
            const float qy = -4.5f * std::fabs(std::cos(t * 3.0f));
            p.QMark(84.0f, -88.0f + qy, 0.95f, qw, W);
            break;
        }

        default:
            break;
    }
}

}  // namespace zongzhu_faces
