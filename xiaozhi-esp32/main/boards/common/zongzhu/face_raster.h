#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "lvgl.h"

namespace zongzhu_faces {

struct Pt {
    float x;
    float y;
};

// Fill each closed outline in one pass so there are no antialiased internal edges.
class FaceRaster {
public:
    static constexpr int kMaxWidth = 466;
    static constexpr int kMaxPoints = 80;

    void Attach(uint16_t* pixels, int width, int height) {
        pixels_ = pixels;
        width_ = width;
        height_ = height;
        box_ = {0, 0, width - 1, height - 1};
        Clear();
    }

    void Clear() {
        for (int y = box_.y1; y <= box_.y2; ++y)
            std::memset(pixels_ + y * width_ + box_.x1, 0, (box_.x2 - box_.x1 + 1) * sizeof(uint16_t));
        box_ = {0, 0, -1, -1};
    }

    const lv_area_t& Bounds() const { return box_; }

    void Fill(const Pt* points, int n, uint8_t gray, uint8_t opacity) {
        if (n < 3 || n > kMaxPoints || !opacity)
            return;
        float min_x = points[0].x, max_x = min_x, min_y = points[0].y, max_y = min_y;
        for (int i = 1; i < n; ++i) {
            min_x = std::min(min_x, points[i].x);
            max_x = std::max(max_x, points[i].x);
            min_y = std::min(min_y, points[i].y);
            max_y = std::max(max_y, points[i].y);
        }
        const int left = std::max(0, static_cast<int>(std::floor(min_x)));
        const int right = std::min(width_, static_cast<int>(std::ceil(max_x)));
        const int first_row = std::max(0, static_cast<int>(std::floor(min_y)));
        const int end_row = std::min(height_, static_cast<int>(std::ceil(max_y)));
        if (left >= right || first_row >= end_row)
            return;
        if (box_.x2 < box_.x1) {
            box_ = {left, first_row, right - 1, end_row - 1};
        } else {
            box_ = {std::min<int32_t>(box_.x1, left), std::min<int32_t>(box_.y1, first_row),
                    std::max<int32_t>(box_.x2, right - 1), std::max<int32_t>(box_.y2, end_row - 1)};
        }

        struct Edge { float top, bottom, x, slope; };
        Edge edges[kMaxPoints];
        int edge_count = 0;
        for (int i = 0; i < n; ++i) {
            Pt a = points[i], b = points[(i + 1) % n];
            if (a.y == b.y)
                continue;
            if (a.y > b.y)
                std::swap(a, b);
            edges[edge_count++] = {a.y, b.y, a.x, (b.x - a.x) / (b.y - a.y)};
        }

        const uint16_t shade = Pack(gray);
        for (int y = first_row; y < end_row; ++y) {
            uint8_t coverage[kMaxWidth];
            std::memset(coverage + left, 0, right - left);
            for (const float offset : {0.25f, 0.75f}) {
                float intersections[kMaxPoints];
                int count = 0;
                const float sample_y = y + offset;
                for (int i = 0; i < edge_count; ++i) {
                    const auto& edge = edges[i];
                    if (edge.top <= sample_y && sample_y < edge.bottom)
                        intersections[count++] = edge.x + (sample_y - edge.top) * edge.slope;
                }
                std::sort(intersections, intersections + count);
                for (int i = 1; i < count; i += 2) {
                    const int begin = std::max(left * 16, static_cast<int>(std::lround(intersections[i - 1] * 16)));
                    const int end = std::min(right * 16, static_cast<int>(std::lround(intersections[i] * 16)));
                    if (begin >= end)
                        continue;
                    const int first = begin / 16;
                    const int last = (end - 1) / 16;
                    coverage[first] += std::min(end, (first + 1) * 16) - begin;
                    for (int x = first + 1; x < last; ++x)
                        coverage[x] += 16;
                    if (last != first)
                        coverage[last] += end - last * 16;
                }
            }
            auto* row = pixels_ + y * width_;
            for (int x = left; x < right; ++x) {
                const unsigned cover = std::min<unsigned>(32, coverage[x]);
                if (cover == 32 && opacity == 255) {
                    row[x] = shade;
                } else if (cover) {
                    const unsigned a = (cover * opacity + 127) / 255;
                    const unsigned background = (row[x] >> 5) & 63;
                    const unsigned bg = (background << 2) | (background >> 4);
                    row[x] = Pack((gray * a + bg * (32 - a) + 16) >> 5);
                }
            }
        }
    }

private:
    static uint16_t Pack(unsigned gray) {
        const unsigned five = gray >> 3;
        return (five << 11) | ((gray >> 2) << 5) | five;
    }

    uint16_t* pixels_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    lv_area_t box_{0, 0, -1, -1};
};

}  // namespace zongzhu_faces
