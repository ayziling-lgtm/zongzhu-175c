#pragma once
// Zongzhu eye model: all 21 Xiaozhi emotions + Resting/Listening/Speaking/Dizzy,
// pure monochrome (Black & White), independent of LVGL. Units are screen pixels at full size.

#include <cmath>
#include <cstdint>

namespace eyes {

enum class Mood : uint8_t {
    Idle,         // 1. neutral (active alert gaze, 0..30s)
    Resting,      // 30s idle relaxed breathing gaze (30s..5min)
    Listening,    // internal listening
    Speaking,     // internal speaking (audio-reactive)
    Dizzy,        // shake swirl
    Happy,        // 2. happy
    Laughing,     // 3. laughing
    Funny,        // 4. funny
    Sad,          // 5. sad
    Angry,        // 6. angry
    Crying,       // 7. crying (with monochrome falling teardrops)
    Loving,       // 8. loving (with monochrome /// blush strokes)
    Embarrassed,  // 9. embarrassed (inward shy eyes + /// blush strokes)
    Surprised,    // 10. surprised
    Shocked,      // 11. shocked (hollow pupil ring + tremor)
    Thinking,     // 12. thinking
    Winking,      // 13. winking
    Cool,         // 14. cool (visor-flat eyes)
    Relaxed,      // 15. relaxed
    Delicious,    // 16. delicious (happy eyes + tongue lick)
    Kissy,        // 17. kissy (tight happy eyes + kissy '3' mouth)
    Confident,    // 18. confident
    Sleepy,       // 19. sleepy (with floating monochrome Z z)
    Silly,        // 20. silly (cross-eyed)
    Confused,     // 21. confused
    Count
};

// One eye, relative to its home position.
struct Shape {
    float dx = 0, dy = 0;  // offset from home
    float w = 76, h = 150; // body size
    float tilt = 0;        // degrees, clockwise
    float lid = 0;         // 0..1 of the body hidden from the top
    float lid_tilt = 0;    // degrees of the lid edge, clockwise
    float arc = 0;         // +1 happy cap, -1 sleepy slit, 0 plain body
    float spin = 0;        // 0..1 dizzy swirl
    float blush = 0;       // 0..1 monochrome '///' cheek strokes beneath the eye
    float tear = 0;        // 0..1 falling monochrome teardrop
    float ring = 0;        // 0..1 hollow inner pupil cutout (shocked)
};

struct Face {
    Shape left, right;  // screen left / right
};

constexpr float kHomeX = 100;      // half the distance between eye centres
constexpr float kMaxReach = 200;   // nothing may leave this radius from the face centre

inline float Wave(float t, float hz, float phase = 0) {
    return std::sin((t * hz + phase) * 6.2831853f);
}

// Mirror a left-eye shape to the right eye.
inline Shape Mirror(Shape s) {
    s.dx = -s.dx;
    s.tilt = -s.tilt;
    s.lid_tilt = -s.lid_tilt;
    return s;
}

inline Face FaceFor(Mood mood, float t) {
    Shape l;
    Face f;
    switch (mood) {
        case Mood::Resting:
            // Calm 30s-idle expression: half-lowered soft lids + slow deep breathing.
            l.w = 82;
            l.h = 128 + 6 * Wave(t, 0.22f);
            l.dy = 12 + 4 * Wave(t, 0.22f);
            l.lid = 0.24f;
            l.lid_tilt = -3;
            f = {l, Mirror(l)};
            break;
        case Mood::Listening:
            l.w = 82;
            l.h = 142 + 6 * Wave(t, 0.9f);
            l.tilt = -4;
            l.dy = -4;
            f = {l, Mirror(l)};
            f.right.h = 142 - 6 * Wave(t, 0.9f);
            break;
        case Mood::Thinking:
            l.w = 80;
            l.h = 126;
            l.dx = -18 + 6 * Wave(t, 0.28f);
            l.dy = -20;
            f = {l, l};
            f.right.h = 106;
            f.right.lid = 0.22f;
            f.right.lid_tilt = -9;
            break;
        case Mood::Speaking:
            l.w = 80 - 3 * Wave(t, 5.3f);
            l.h = 136 + 9 * Wave(t, 5.3f) + 5 * Wave(t, 3.1f, 0.3f);
            f = {l, l};
            break;
        case Mood::Happy:
            l.arc = 1.0f;
            l.w = 104;
            l.h = 104;
            l.dy = 8 + 4 * std::fabs(Wave(t, 1.5f));
            l.tilt = -6;
            f = {l, Mirror(l)};
            break;
        case Mood::Laughing:
            l.arc = 1.0f;
            l.w = 112;
            l.h = 112;
            l.dy = 2 - 12 * std::fabs(Wave(t, 3.4f));
            l.tilt = -10;
            f = {l, Mirror(l)};
            break;
        case Mood::Funny:
            l.w = 94;
            l.h = 152;
            l.dy = -8 + 5 * Wave(t, 1.8f);
            l.tilt = -8;
            f.left = l;
            f.right = Shape{};
            f.right.w = 78;
            f.right.h = 92;
            f.right.dy = 14 - 5 * Wave(t, 1.8f);
            f.right.lid = 0.25f;
            f.right.lid_tilt = 12;
            break;
        case Mood::Sad:
            l.w = 86;
            l.h = 108;
            l.dy = 20 + 3 * Wave(t, 0.4f);
            l.lid = 0.32f;
            l.lid_tilt = -15;  // outer edge lower
            f = {l, Mirror(l)};
            break;
        case Mood::Angry:
            l.w = 92;
            l.h = 118;
            l.dy = 4;
            l.lid = 0.38f;
            l.lid_tilt = 18;  // inner edge lower
            f = {l, Mirror(l)};
            break;
        case Mood::Crying:
            l.w = 88;
            l.h = 104;
            l.dy = 18 + 4 * std::fabs(Wave(t, 2.2f));
            l.lid = 0.34f;
            l.lid_tilt = -16;
            l.tear = 1.0f;
            f = {l, Mirror(l)};
            break;
        case Mood::Loving:
            l.arc = 1.0f;
            l.w = 110;
            l.h = 110;
            l.dy = 4 + 6 * std::fabs(Wave(t, 2.0f));
            l.tilt = -8;
            l.blush = 1.0f;
            f = {l, Mirror(l)};
            break;
        case Mood::Embarrassed:
            l.arc = 0.85f;
            l.w = 94;
            l.h = 94;
            l.dx = 10;
            l.dy = 14 + 3 * Wave(t, 1.2f);
            l.tilt = 10;
            l.blush = 1.0f;
            f = {l, Mirror(l)};
            break;
        case Mood::Surprised:
            l.w = l.h = 118 + 4 * Wave(t, 1.2f);
            l.dy = -10;
            f = {l, l};
            break;
        case Mood::Shocked:
            l.w = l.h = 128 + 3 * Wave(t, 9.0f);
            l.dx = 2.5f * Wave(t, 14.0f);
            l.dy = -12 + 2.5f * Wave(t, 11.0f, 0.2f);
            l.ring = 1.0f;
            f = {l, l};
            f.right.dx = -l.dx;
            break;
        case Mood::Winking:
            l.arc = 1.0f;
            l.w = 104;
            l.h = 104;
            l.dy = 8;
            l.tilt = -6;
            f.left = l;
            f.right = Shape{};
            f.right.w = 86;
            f.right.h = 154;
            f.right.dy = -4;
            break;
        case Mood::Cool:
            l.w = 106;
            l.h = 84;
            l.dy = -2;
            l.lid = 0.34f;
            l.lid_tilt = 3;
            f = {l, Mirror(l)};
            break;
        case Mood::Relaxed:
            l.arc = -0.92f;
            l.w = 106;
            l.h = 106;
            l.dy = 16 + 3 * Wave(t, 0.3f);
            l.tilt = -3;
            f = {l, Mirror(l)};
            break;
        case Mood::Delicious:
            l.arc = 1.0f;
            l.w = 106;
            l.h = 106;
            l.dy = 6 + 4 * Wave(t, 1.8f);
            l.tilt = -5;
            l.blush = 0.6f;
            f = {l, Mirror(l)};
            break;
        case Mood::Kissy:
            l.arc = 1.0f;
            l.w = 96;
            l.h = 96;
            l.dx = 8;
            l.dy = 8 + 3 * Wave(t, 1.5f);
            l.tilt = 6;
            l.blush = 0.8f;
            f = {l, Mirror(l)};
            break;
        case Mood::Confident:
            l.w = 88;
            l.h = 138;
            l.dy = -8;
            l.lid = 0.20f;
            l.lid_tilt = 8;
            f = {l, Mirror(l)};
            f.right.lid = 0.30f;
            f.right.lid_tilt = -10;
            break;
        case Mood::Sleepy:
            l.arc = -1.0f;
            l.w = 112;
            l.h = 112;
            l.dy = 26 + 4 * Wave(t, 0.22f);
            l.tilt = 4;
            f = {l, Mirror(l)};
            break;
        case Mood::Silly:
            // Cute cross-eyed look
            l.w = 96;
            l.h = 128;
            l.dx = 28 + 3 * Wave(t, 0.8f);
            l.dy = 4;
            l.tilt = 8;
            f = {l, Mirror(l)};
            break;
        case Mood::Confused:
            l.w = 80;
            l.h = 134 + 8 * Wave(t, 0.6f);
            l.tilt = 9;
            f = {l, l};
            f.right.h = 108 - 8 * Wave(t, 0.6f);
            f.right.tilt = -7;
            f.right.dy = -12;
            f.right.lid = 0.22f;
            break;
        case Mood::Dizzy:
            l.w = l.h = 108;
            l.spin = 1.0f;
            l.dx = 7 * Wave(t, 0.9f);
            l.dy = 7 * Wave(t, 0.9f, 0.25f);
            f = {l, l};
            f.right.dx = -l.dx;
            break;
        default:  // Idle (neutral)
            l.h = 150 + 3 * Wave(t, 0.3f);
            l.dy = 2 * Wave(t, 0.17f);
            f = {l, l};
            break;
    }
    return f;
}

inline float Lerp(float a, float b, float k) { return a + (b - a) * k; }

inline Shape Mix(const Shape& a, const Shape& b, float k) {
    Shape s;
    s.dx = Lerp(a.dx, b.dx, k);
    s.dy = Lerp(a.dy, b.dy, k);
    s.w = Lerp(a.w, b.w, k);
    s.h = Lerp(a.h, b.h, k);
    s.tilt = Lerp(a.tilt, b.tilt, k);
    s.lid = Lerp(a.lid, b.lid, k);
    s.lid_tilt = Lerp(a.lid_tilt, b.lid_tilt, k);
    s.arc = Lerp(a.arc, b.arc, k);
    s.spin = Lerp(a.spin, b.spin, k);
    s.blush = Lerp(a.blush, b.blush, k);
    s.tear = Lerp(a.tear, b.tear, k);
    s.ring = Lerp(a.ring, b.ring, k);
    return s;
}

// Frame-rate independent easing: fraction of the remaining distance to cover.
inline float Ease(float dt_ms, float rate_per_s = 11) {
    return 1.0f - std::exp(-dt_ms * 0.001f * rate_per_s);
}

}  // namespace eyes
