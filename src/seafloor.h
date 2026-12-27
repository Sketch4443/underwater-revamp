// How deep the water is around the player: two square maps, one fine and one coarse, that the sun light shader reads so
// shallow water can look different from deep water.
//
// The fine map (8 m steps, 1 km wide) comes from rays sent straight down through the game's physics, so it knows the
// hand-made beaches of the islands and ignores ships. The coarse one (64 m steps, 8 km wide) comes from the game's own
// terrain heights, and also fills in where no ground is loaded.
#pragma once
#include "live_patch.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <type_traits>
#include <vector>

namespace seafloor {

constexpr int kSide = 128; // cells along each side of both maps
constexpr double kFine = 8.0, kCoarse = 64.0; // meters

struct Cell {
    int64_t x = INT64_MIN, z = 0; // which cell of the world this is; the map wraps around as the player moves
    uint64_t again = 0;           // when to look again
    float down = 0;               // meters from sea level to the ground; 0 on land
    bool hit = false;             // found by a ray, not guessed
};

inline int place_of(int64_t x, int64_t z) { return int(z & (kSide - 1)) * kSide + int(x & (kSide - 1)); }

class Map {
public:
    void clear()
    {
        std::lock_guard hold(lock_);
        for (Cell& c : fine_) c = {};
        for (Cell& c : coarse_) c = {};
    }

    // Game thread. height(x, z, out) asks the game; stops when enough() says so.
    template <typename Height, typename Enough>
    void fill_coarse(double x, double z, uint64_t now, Height&& height, Enough&& enough)
    {
        for (int n = 0; n < 400; ++n) {
            if (n % 8 == 0 && enough()) return;
            const Offset o = order()[next_coarse_];
            next_coarse_ = (next_coarse_ + 1) % order().size();
            const int64_t cx = int64_t(std::floor(x / kCoarse)) + o.x, cz = int64_t(std::floor(z / kCoarse)) + o.z;
            Cell& c = coarse_[size_t(place_of(cx, cz))]; // only this thread writes these
            if (c.x == cx && c.z == cz && now < c.again) continue;
            float h = 0;
            if (!height((double(cx) + 0.5) * kCoarse, (double(cz) + 0.5) * kCoarse, h)) return;
            std::lock_guard hold(lock_);
            c = {cx, cz, now + 60000, std::max(-h, 0.0f), true};
        }
    }

    // Physics thread. cast(x, z, from, to, y) sends a ray straight down and tells where it hit the ground.
    template <typename Cast>
    void fill_fine(double x, double z, uint64_t now, int rays, Cast&& cast)
    {
        const Offset center{int64_t(std::floor(x / kFine)), int64_t(std::floor(z / kFine))};
        if (center.x != center_.x || center.z != center_.z) { // moved: start again with the nearest
            center_ = center;
            next_fine_ = 0;
        }
        for (int n = 0; n < 1500 && rays > 0; ++n) {
            const Offset o = order()[next_fine_];
            next_fine_ = (next_fine_ + 1) % order().size();
            const int64_t cx = int64_t(std::floor(x / kFine)) + o.x, cz = int64_t(std::floor(z / kFine)) + o.z;
            Cell& c = fine_[size_t(place_of(cx, cz))]; // only this thread writes these
            if (c.x == cx && c.z == cz && now < c.again) continue;
            const double at_x = (double(cx) + 0.5) * kFine, at_z = (double(cz) + 0.5) * kFine;
            Cell found{cx, cz, now + 60000, 0, true};
            double y = 0;
            --rays;
            if (cast(at_x, at_z, -0.3, -500.0, y)) found.down = float(-y);
            else {
                --rays;
                if (!cast(at_x, at_z, 150.0, -0.3, y)) { // no land either: nothing is loaded here yet
                    found.hit = false;
                    found.again = now + (o.x * o.x + o.z * o.z < 40 * 40 ? 1000 : 6000);
                }
            }
            std::lock_guard hold(lock_);
            c = found;
        }
    }

    // Any thread: meters down to the ground at a place on the map. Far away where nothing is known.
    float down_at(double x, double z)
    {
        std::lock_guard hold(lock_);
        const int64_t cx = int64_t(std::floor(x / kFine)), cz = int64_t(std::floor(z / kFine));
        const Cell& c = fine_[size_t(place_of(cx, cz))];
        return c.x == cx && c.z == cz && c.hit ? c.down : guess(x, z);
    }

    // Render thread: the two pictures for the shader. New ground fades in, so nothing jumps in view.
    void pictures(double x, double z, std::vector<float>& fine, std::vector<float>& coarse)
    {
        const bool fresh = fine.size() != size_t(kSide * kSide);
        fine.resize(size_t(kSide * kSide));
        coarse.resize(size_t(kSide * kSide));
        shown_.resize(size_t(kSide * kSide));
        std::lock_guard hold(lock_);
        const int64_t mx = int64_t(std::floor(x / kFine)) - kSide / 2, mz = int64_t(std::floor(z / kFine)) - kSide / 2;
        const int64_t nx = int64_t(std::floor(x / kCoarse)) - kSide / 2, nz = int64_t(std::floor(z / kCoarse)) - kSide / 2;
        for (int k = 0; k < kSide; ++k)
            for (int i = 0; i < kSide; ++i) {
                const int64_t cx = mx + i, cz = mz + k;
                const size_t place = size_t(place_of(cx, cz));
                const Cell& c = fine_[place];
                const float want = c.x == cx && c.z == cz && c.hit ? c.down : guess((double(cx) + 0.5) * kFine, (double(cz) + 0.5) * kFine);
                Offset& last = shown_[place];
                if (fresh || last.x != cx || last.z != cz) fine[place] = want;
                else fine[place] += (want - fine[place]) * 0.25f;
                last = {cx, cz};

                const int64_t gx = nx + i, gz = nz + k;
                const Cell& g = coarse_[size_t(place_of(gx, gz))];
                coarse[size_t(place_of(gx, gz))] = g.x == gx && g.z == gz ? g.down : kUnknown;
            }
    }

private:
    struct Offset { int64_t x = INT64_MIN, z = 0; };
    static constexpr float kUnknown = 1000;
    std::mutex lock_;
    std::vector<Cell> fine_ = std::vector<Cell>(size_t(kSide * kSide)), coarse_ = std::vector<Cell>(size_t(kSide * kSide));
    std::vector<Offset> shown_;
    size_t next_fine_ = 0, next_coarse_ = 0;
    Offset center_;

    // From the coarse map, smoothly
    float guess(double x, double z) const
    {
        const double fx = x / kCoarse - 0.5, fz = z / kCoarse - 0.5;
        const int64_t cx = int64_t(std::floor(fx)), cz = int64_t(std::floor(fz));
        const float u = float(fx - double(cx)), v = float(fz - double(cz));
        const auto at = [&](int64_t i, int64_t k) {
            const Cell& c = coarse_[size_t(place_of(cx + i, cz + k))];
            return c.x == cx + i && c.z == cz + k ? c.down : kUnknown;
        };
        return (at(0, 0) * (1 - u) + at(1, 0) * u) * (1 - v) + (at(0, 1) * (1 - u) + at(1, 1) * u) * v;
    }

    // All cells, nearest to the player first
    static const std::vector<Offset>& order()
    {
        static const std::vector<Offset> list = [] {
            std::vector<Offset> l;
            for (int k = -kSide / 2; k < kSide / 2; ++k)
                for (int i = -kSide / 2; i < kSide / 2; ++i) l.push_back({i, k});
            std::sort(l.begin(), l.end(), [](const Offset& a, const Offset& b) { return a.x * a.x + a.z * a.z < b.x * b.x + b.z * b.z; });
            return l;
        }();
        return list;
    }
};

// Puts the maps into two textures, in texture places nobody else uses.
class Textures {
public:
    bool start(live_patch::Find find, unsigned fine_unit, unsigned coarse_unit)
    {
        const auto get = [&](auto& function, const char* name) {
            function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(find(name));
            return function != nullptr;
        };
        if (!get(integer_, "glGetIntegerv") || !get(active_, "glActiveTexture") || !get(bind_, "glBindTexture") || !get(sampler_, "glBindSampler") ||
            !get(make_, "glGenTextures") || !get(image_, "glTexImage2D") || !get(parameter_, "glTexParameteri") || !get(buffer_, "glBindBuffer") || !get(store_, "glPixelStorei")) return false;
        units_[0] = fine_unit;
        units_[1] = coarse_unit;
        make_(2, textures_);
        return true;
    }

    void upload(const std::vector<float>& fine, const std::vector<float>& coarse)
    {
        int active = 0, buffer = 0, row = 0, skip_rows = 0, skip_pixels = 0, alignment = 4, swap = 0;
        integer_(0x84E0, &active);
        integer_(0x88EF, &buffer);
        integer_(0x0CF0, &swap);
        integer_(0x0CF2, &row);
        integer_(0x0CF3, &skip_rows);
        integer_(0x0CF4, &skip_pixels);
        integer_(0x0CF5, &alignment);
        buffer_(0x88EC, 0);
        store_(0x0CF0, 0);
        store_(0x0CF2, 0);
        store_(0x0CF3, 0);
        store_(0x0CF4, 0);
        store_(0x0CF5, 4);
        for (int i = 0; i < 2; ++i) {
            active_(0x84C0 + units_[i]);
            bind_(0x0DE1, textures_[i]);
            image_(0x0DE1, 0, 0x822E, kSide, kSide, 0, 0x1903, 0x1406, (i ? coarse : fine).data()); // R32F
            if (ready_) continue;
            parameter_(0x0DE1, 0x2801, 0x2601); // smooth
            parameter_(0x0DE1, 0x2800, 0x2601);
            parameter_(0x0DE1, 0x2802, 0x2901); // wraps around
            parameter_(0x0DE1, 0x2803, 0x2901);
            parameter_(0x0DE1, 0x813D, 0); // one level
        }
        ready_ = true;
        store_(0x0CF0, swap);
        store_(0x0CF2, row);
        store_(0x0CF3, skip_rows);
        store_(0x0CF4, skip_pixels);
        store_(0x0CF5, alignment);
        buffer_(0x88EC, unsigned(buffer));
        active_(unsigned(active));
    }

    void bind()
    {
        int active = 0;
        integer_(0x84E0, &active);
        for (int i = 0; i < 2; ++i) {
            active_(0x84C0 + units_[i]);
            bind_(0x0DE1, textures_[i]);
            sampler_(units_[i], 0);
        }
        active_(unsigned(active));
    }
    bool ready() const { return ready_; }

private:
    void(LP_CALL* integer_)(unsigned, int*) = nullptr;
    void(LP_CALL* active_)(unsigned) = nullptr;
    void(LP_CALL* bind_)(unsigned, unsigned) = nullptr;
    void(LP_CALL* sampler_)(unsigned, unsigned) = nullptr;
    void(LP_CALL* make_)(int, unsigned*) = nullptr;
    void(LP_CALL* image_)(unsigned, int, int, int, int, int, unsigned, unsigned, const void*) = nullptr;
    void(LP_CALL* parameter_)(unsigned, unsigned, int) = nullptr;
    void(LP_CALL* buffer_)(unsigned, unsigned) = nullptr;
    void(LP_CALL* store_)(unsigned, int) = nullptr;
    unsigned textures_[2]{}, units_[2]{};
    bool ready_ = false;
};

#ifdef _WIN32
// One ray through the game's physics with the engine's own btCollisionWorld::rayTest. The callback is an engine object:
// a table of functions, then the nearest hit so far (0 to 1), what was hit, groups and flags.
struct Ray {
    const void* const* table;
    double nearest = 1;
    const void* object = nullptr;
    int group = 2, mask = -1;
    unsigned flags = 0, unused = 0;
    const std::vector<const void*>* ignore = nullptr;
};

inline void __fastcall ray_end(Ray*, unsigned) {}
// Only fixed things that belong to the ground group; not this mod's own rocks
inline bool __fastcall ray_wants(const Ray* ray, const uint8_t* proxy)
{
    const auto* object = *reinterpret_cast<const uint8_t* const*>(proxy);
    if (!(*reinterpret_cast<const int*>(proxy + 8) & 2) || !object || !(*reinterpret_cast<const uint32_t*>(object + 0x1a0) & 1)) return false;
    for (const void* skip : *ray->ignore) if (skip == object) return false;
    return true;
}
inline double __fastcall ray_hit(Ray* ray, const uint8_t* result, bool)
{
    ray->nearest = *reinterpret_cast<const double*>(result + 0x30);
    ray->object = *reinterpret_cast<const void* const*>(result);
    return ray->nearest;
}

inline const void* const ray_table[3] = {reinterpret_cast<const void*>(&ray_end), reinterpret_cast<const void*>(&ray_wants), reinterpret_cast<const void*>(&ray_hit)};

// False when nothing was hit. failed is set when the game code faulted.
inline bool cast_down(void* world, double x, double z, double from, double to, const std::vector<const void*>* ignore, double* y, bool* failed)
{
    using RayTest = void(__fastcall*)(const void* world, const double* from, const double* to, Ray* callback);
    alignas(16) const double start[4] = {x, from, z, 0}, end[4] = {x, to, z, 0};
    alignas(16) Ray ray{};
    ray.table = ray_table;
    ray.ignore = ignore;
    __try {
        (*reinterpret_cast<RayTest* const*>(world))[7](world, start, end, &ray);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *failed = true;
        return false;
    }
    *y = from + (to - from) * ray.nearest;
    return ray.object != nullptr;
}
#endif

} // namespace seafloor
