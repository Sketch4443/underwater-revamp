// Where vehicles are, so plants can bend out of their way. Only reads the game's physics (the Bullet engine); nothing
// is changed. read() runs on the game's physics thread, right when the engine moves its bodies.
//
// Layout, from the game's v1.15.33 build (Bullet with double numbers): world +0x1c4 number of moving bodies, +0x1d0 the
// list; body +0x10 rotation (3 rows of 4), +0x70 position, +0x188 shape, +0x1a0 flags (1 fixed, 2 driven). A vehicle's
// shape is a list of parts: +0x24 how many, +0x30 the parts, each 0xa0 bytes with its place at 0 and its shape at 0x80.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace vehicles {

struct Box { float low[3], high[3]; };
struct Body {
    double position[3]{};
    double turn[9]{};       // rows; columns are the body's own axes
    float velocity[3]{};    // meters per second
    Box bounds{};           // around all boxes, in the body's own axes
    float reach = 0;        // nothing of it is further from `position` than this
    std::vector<Box> boxes; // in the body's own axes
};

// Groups boxes that sit close together until there are at most `most`.
inline std::vector<Box> simplify(const std::vector<Box>& in, size_t most)
{
    if (in.size() <= most) return in;
    for (float cell = 0.75f;; cell *= 1.5f) {
        std::unordered_map<uint64_t, Box> cells;
        for (const Box& b : in) {
            uint64_t key = 0;
            for (int i = 0; i < 3; ++i) key = key << 21 | (uint64_t(int64_t(std::floor((b.low[i] + b.high[i]) * 0.5f / cell)) + (1 << 20)) & 0x1fffff);
            auto [at, fresh] = cells.try_emplace(key, b);
            if (!fresh)
                for (int i = 0; i < 3; ++i) {
                    at->second.low[i] = std::min(at->second.low[i], b.low[i]);
                    at->second.high[i] = std::max(at->second.high[i], b.high[i]);
                }
        }
        if (cells.size() > most) continue;
        std::vector<Box> out;
        for (const auto& c : cells) out.push_back(c.second);
        return out;
    }
}

inline float reach_of(const Box& b)
{
    float sum = 0;
    for (int i = 0; i < 3; ++i) {
        const float most = std::max(std::abs(b.low[i]), std::abs(b.high[i]));
        sum += most * most;
    }
    return std::sqrt(sum);
}

// Quick no: the body is nowhere near the upright line at x, z.
inline bool far_away(const Body& b, double x, double z)
{
    const double dx = x - b.position[0], dz = z - b.position[2], reach = b.reach + 0.5;
    return dx * dx + dz * dz > reach * reach;
}

// Where an upright line of this height goes through a vehicle, as heights above the foot (x, y, z). Tall plants aren't
// pushed; this part of them is not drawn, so they don't stick out of the floor inside a vehicle. False: nowhere.
inline bool cut_for(const std::vector<Body>& bodies, double x, double y, double z, float height, float* cut)
{
    cut[0] = height;
    cut[1] = 0;
    for (const Body& b : bodies) {
        if (far_away(b, x, z)) continue;
        const double r[3] = {x - b.position[0], y - b.position[1], z - b.position[2]};
        float foot[3], up[3];
        for (int i = 0; i < 3; ++i) {
            foot[i] = float(b.turn[i] * r[0] + b.turn[3 + i] * r[1] + b.turn[6 + i] * r[2]);
            up[i] = float(b.turn[3 + i]);
        }
        for (const Box& box : b.boxes) {
            float from = 0, to = height;
            for (int i = 0; i < 3 && from < to; ++i) {
                const float low = box.low[i] - foot[i], high = box.high[i] - foot[i];
                if (std::abs(up[i]) < 1e-5f) {
                    if (low > 0 || high < 0) to = -1;
                } else {
                    from = std::max(from, std::min(low / up[i], high / up[i]));
                    to = std::min(to, std::max(low / up[i], high / up[i]));
                }
            }
            if (from >= to) continue;
            cut[0] = std::min(cut[0], from);
            cut[1] = std::max(cut[1], to);
        }
    }
    return cut[0] < cut[1];
}

// How far a plant has to lean so that nothing pokes through it. x, y, z: its foot; height: when it stands straight.
// Returns the angle (0 to about 1.45) and the direction to lean in.
inline float lean_for(const std::vector<Body>& bodies, double x, double y, double z, float height, float* direction)
{
    float worst = 0;
    for (const Body& b : bodies) {
        if (far_away(b, x, z)) continue;
        const double rx = x - b.position[0], ry = y - b.position[1], rz = z - b.position[2];
        // Foot and "up" seen from the body
        float foot[3], up[3];
        for (int i = 0; i < 3; ++i) {
            foot[i] = float(b.turn[i] * rx + b.turn[3 + i] * ry + b.turn[6 + i] * rz);
            up[i] = float(b.turn[3 + i]);
        }
        const float margin = 0.25f;
        // Where the line from the foot to the tip goes through a box; the lowest place counts
        const auto enter = [&](const Box& box, float& at) {
            float from = 0, to = height;
            for (int i = 0; i < 3; ++i) {
                const float low = box.low[i] - margin - foot[i], high = box.high[i] + margin - foot[i];
                if (std::abs(up[i]) < 1e-5f) {
                    if (low > 0 || high < 0) return false;
                } else {
                    const float a = low / up[i], c = high / up[i];
                    from = std::max(from, std::min(a, c));
                    to = std::min(to, std::max(a, c));
                }
            }
            at = from;
            return from < to;
        };
        float at = 0, lowest = height;
        if (!enter(b.bounds, at)) continue;
        for (const Box& box : b.boxes) if (enter(box, at)) lowest = std::min(lowest, at);
        if (lowest >= height) continue;

        const float angle = std::min(std::acos(std::clamp(lowest * 0.92f / height, 0.0f, 1.0f)), 1.45f);
        if (angle <= worst) continue;
        worst = angle;
        const float speed = std::sqrt(b.velocity[0] * b.velocity[0] + b.velocity[2] * b.velocity[2]);
        float dx = b.velocity[0], dz = b.velocity[2], length = speed;
        if (speed < 0.3f) { // hardly moving: lean away from its middle
            dx = float(rx);
            dz = float(rz);
            length = std::max(std::sqrt(dx * dx + dz * dz), 0.001f);
        }
        direction[0] = dx / length;
        direction[1] = dz / length;
    }
    return worst;
}

// True when a point is on or in a vehicle.
inline bool on_vehicle(const std::vector<Body>& bodies, double x, double y, double z)
{
    const float margin = 0.5f;
    for (const Body& b : bodies) {
        if (far_away(b, x, z)) continue;
        const double r[3] = {x - b.position[0], y - b.position[1], z - b.position[2]};
        float p[3];
        for (int i = 0; i < 3; ++i) p[i] = float(b.turn[i] * r[0] + b.turn[3 + i] * r[1] + b.turn[6 + i] * r[2]);
        const auto inside = [&](const Box& box) {
            for (int i = 0; i < 3; ++i) if (p[i] < box.low[i] - margin || p[i] > box.high[i] + margin) return false;
            return true;
        };
        if (!inside(b.bounds)) continue;
        for (const Box& box : b.boxes) if (inside(box)) return true;
    }
    return false;
}

#ifdef _WIN32
class Reader {
public:
    // Physics thread. x, y, z: the camera on the map.
    void read(const void* world, double x, double y, double z)
    {
        const uint64_t now = GetTickCount64();
        if (failed_ || now - last_read_ < 15) return;
        last_read_ = now;
        fresh_.clear();
        int count = 0;
        const void* const* list = nullptr;
        if (!list_of(world, list, count)) {
            failed_ = true;
            swlog("vehicles can't be read: plants won't bend");
            return;
        }
        near_.clear();
        for (int i = 0; i < count; ++i) {
            Near n;
            if (!body_of(list, i, n.raw) || n.raw.fixed) continue;
            const double dx = n.raw.position[0] - x, dy = n.raw.position[1] - y, dz = n.raw.position[2] - z;
            n.away = dx * dx + dy * dy + dz * dz;
            if (n.away < 150.0 * 150.0) near_.push_back(n);
        }
        // Nearest first: a world can have hundreds of loose things
        constexpr size_t kMost = 128;
        if (near_.size() > kMost) {
            std::nth_element(near_.begin(), near_.begin() + kMost, near_.end(), [](const Near& a, const Near& b) { return a.away < b.away; });
            near_.resize(kMost);
        }
        for (const Near& n : near_) {
            const Raw& raw = n.raw;
            Shape& shape = shapes_[raw.body];
            if (shape.shape != raw.shape || shape.parts != raw.parts || now - shape.time > 3000) {
                shape.shape = raw.shape;
                shape.parts = raw.parts;
                shape.time = now;
                std::vector<Box> all(size_t(std::clamp(raw.parts, 1, 6000)));
                all.resize(size_t(boxes_of(raw.shape, raw.parts, all.data(), int(all.size()))));
                shape.boxes = simplify(all, 120);
            }
            if (shape.boxes.empty()) continue;
            Body b;
            std::memcpy(b.position, raw.position, sizeof b.position);
            std::memcpy(b.turn, raw.turn, sizeof b.turn);
            b.boxes = shape.boxes;
            b.bounds = b.boxes[0];
            for (const Box& box : b.boxes)
                for (int k = 0; k < 3; ++k) {
                    b.bounds.low[k] = std::min(b.bounds.low[k], box.low[k]);
                    b.bounds.high[k] = std::max(b.bounds.high[k], box.high[k]);
                }
            b.reach = reach_of(b.bounds);
            // Speed from how far it moved, smoothed
            const double step = shape.seen ? double(now - shape.seen) / 1000.0 : 0;
            if (step > 0.001 && step < 0.5)
                for (int k = 0; k < 3; ++k) {
                    const float v = float((raw.position[k] - shape.position[k]) / step);
                    if (std::abs(v) < 200) shape.velocity[k] += (v - shape.velocity[k]) * 0.2f;
                }
            std::memcpy(shape.position, raw.position, sizeof shape.position);
            std::memcpy(b.velocity, shape.velocity, sizeof b.velocity);
            shape.seen = now;
            fresh_.push_back(std::move(b));
        }
        if (now - last_clean_ > 10000) {
            last_clean_ = now;
            std::erase_if(shapes_, [&](const auto& s) { return now - s.second.seen > 10000; });
            size_t boxes = 0;
            for (const Body& b : fresh_) boxes += b.boxes.size();
            swlog("vehicles: %d moving bodies, %zu near the camera with %zu boxes", count, fresh_.size(), boxes);
        }
        std::lock_guard hold(lock_);
        bodies_.swap(fresh_);
        time_ = now;
    }

    // Physics thread only: what read() found last
    const std::vector<Body>& latest() const { return bodies_; }
    bool working() const { return !failed_ && time_ != 0; }

    // Render thread
    void get(std::vector<Body>& out)
    {
        std::lock_guard hold(lock_);
        if (GetTickCount64() - time_ > 1000) out.clear();
        else out = bodies_;
    }

private:
    struct Raw { const void* body; const void* shape; int parts; bool fixed; double position[3], turn[9]; };
    struct Near { Raw raw; double away; };
    struct Shape {
        const void* shape = nullptr;
        int parts = 0;
        uint64_t time = 0, seen = 0;
        double position[3]{};
        float velocity[3]{};
        std::vector<Box> boxes;
    };
    std::mutex lock_;
    std::vector<Body> bodies_, fresh_;
    std::vector<Near> near_;
    std::unordered_map<const void*, Shape> shapes_;
    uint64_t last_read_ = 0, last_clean_ = 0, time_ = 0;
    bool failed_ = false;

    static uintptr_t compound_table()
    {
        static const uintptr_t table = native_find_vtable("btCompoundShape");
        return table;
    }
    template <typename T> static T at(const void* p, size_t offset) { return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + offset); }

    static bool list_of(const void* world, const void* const*& list, int& count)
    {
        __try {
            count = at<int>(world, 0x1c4);
            list = at<const void* const*>(world, 0x1d0);
            return count >= 0 && count < 100000 && (list || count == 0);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
    static bool body_of(const void* const* list, int i, Raw& out)
    {
        __try {
            const void* body = list[i];
            out.body = body;
            out.fixed = (at<uint32_t>(body, 0x1a0) & 3) != 0;
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c) out.turn[r * 3 + c] = at<double>(body, 0x10 + size_t(r) * 32 + size_t(c) * 8);
            for (int k = 0; k < 3; ++k) out.position[k] = at<double>(body, 0x70 + size_t(k) * 8);
            out.shape = at<const void*>(body, 0x188);
            if (!out.shape) return false;
            out.parts = at<uintptr_t>(out.shape, 0) == compound_table() ? at<int>(out.shape, 0x24) : -1;
            return std::isfinite(out.position[0] + out.position[1] + out.position[2] + out.turn[0] + out.turn[4] + out.turn[8]);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
    // Asks each part for its box, with the engine's own btCollisionShape::getAabb(place, low, high), which only reads.
    static int boxes_of(const void* shape, int parts, Box* out, int room)
    {
        using GetAabb = void(__fastcall*)(const void*, const double*, double*, double*);
        int n = 0;
        __try {
            alignas(32) double place[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0};
            alignas(32) double low[4]{}, high[4]{};
            const auto* list = parts >= 0 ? at<const uint8_t*>(shape, 0x30) : nullptr;
            const int count = parts >= 0 ? std::min(parts, room) : 1;
            for (int i = 0; i < count; ++i) {
                const void* part = shape;
                if (list) {
                    std::memcpy(place, list + size_t(i) * 0xa0, sizeof place);
                    part = at<const void*>(list + size_t(i) * 0xa0, 0x80);
                    if (!part) continue;
                }
                at<GetAabb*>(part, 0)[1](part, place, low, high);
                Box b;
                bool good = true;
                for (int k = 0; k < 3; ++k) {
                    b.low[k] = float(low[k]);
                    b.high[k] = float(high[k]);
                    good = good && std::isfinite(b.low[k]) && std::isfinite(b.high[k]) && b.high[k] - b.low[k] < 400;
                }
                if (good) out[n++] = b;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        return n;
    }
};
#endif

} // namespace vehicles
