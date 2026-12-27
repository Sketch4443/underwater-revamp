// Where plants and rocks grow. No graphics in here: only positions, worked out from the map coordinates, so the same
// place always looks the same, for every player.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace field {

// The game's models, in rom/meshes/undersea_assets.
enum Model { kelp, broadleaf, ribbon, red_fan, bush, plate1, plate2, plate3, coral1, coral2, coral3, rock1, rock2, rock3, rock4, rock5, model_count };
struct ModelInfo { const char* file; float height; bool plant; };
inline constexpr ModelInfo kModels[model_count] = {
    {"sea_weed01", 6.9f, true},  {"sea_weed02", 4.8f, true},  {"sea_weed03", 5.9f, true},  {"sea_weed04", 4.3f, true},
    {"sea_weed05", 2.7f, true},  {"coral_plate01", 0.3f, false}, {"coral_plate02", 0.4f, false}, {"coral_plate03", 0.4f, false},
    {"coral_rock01", 4.4f, false}, {"coral_rock02", 4.4f, false}, {"coral_rock03", 5.2f, false}, {"rock_seabed_med_01", 7.8f, false},
    {"rock_seabed_med_02", 5.4f, false}, {"rock_seabed_med_03", 3.4f, false}, {"rock_seabed_med_04", 6.2f, false}, {"rock_seabed_med_05", 4.4f, false}};

inline bool is_rock(int model) { return model >= coral1 && model <= rock5; }

// How big a thing may be on this ground, so its tip stays under water, also when it sways and in waves.
inline float fitting_scale(int model, float scale, float ground)
{
    return std::min(scale, std::max(-ground * 0.85f - 1.0f, 0.0f) / kModels[model].height);
}

struct Thing {
    double x = 0, z = 0;
    float guess = 0;        // ground height from the game's height function
    float ground = 0;       // ground height measured from the picture (valid when `measured`)
    float pending = 0;      // a measurement waiting to be confirmed by a second one
    bool measured = false, too_steep = false;
    uint8_t votes = 0;      // how often `pending` was measured
    float lean[2]{};        // pushed over by a vehicle: direction times angle
    uint32_t next_measure = 0; // frame number
    uint8_t model = 0;
    float full = 1;         // the scale it would have with enough water above it
    float scale = 1, yaw = 0, phase = 0, sink = 0, grow = 0;
    float tint[3] = {1, 1, 1};
};

inline constexpr double kCell = 12.0; // meters

struct Settings { float plants = 1, rocks = 1, distance = 130; };

inline uint32_t hash(int64_t a, int64_t b, uint32_t salt)
{
    uint64_t h = uint64_t(a) * 0x9E3779B97F4A7C15ull ^ uint64_t(b) * 0xC2B2AE3D27D4EB4Full ^ uint64_t(salt) * 0x165667B19E3779F9ull;
    h ^= h >> 29; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 32;
    return uint32_t(h);
}
struct Random {
    int64_t x, z;
    uint32_t n = 100;
    float next() { return float(hash(x, z, ++n) >> 8) / 16777216.0f; }
    float between(float a, float b) { return a + (b - a) * next(); }
};
// Smooth noise, 0 to 1, with patches about `size` meters wide.
inline float noise(double x, double z, double size, uint32_t salt)
{
    const double fx = std::floor(x / size), fz = std::floor(z / size);
    float u = float(x / size - fx), v = float(z / size - fz);
    u = u * u * (3 - 2 * u);
    v = v * v * (3 - 2 * v);
    const auto at = [&](int i, int k) { return float(hash(int64_t(fx) + i, int64_t(fz) + k, salt) >> 8) / 16777216.0f; };
    return (at(0, 0) * (1 - u) + at(1, 0) * u) * (1 - v) + (at(0, 1) * (1 - u) + at(1, 1) * u) * v;
}

// Everything that grows in one cell. height(x, z, out) asks the game; false when it can't answer.
template <typename Height>
bool grow_cell(int64_t cx, int64_t cz, const Settings& settings, Height&& height, std::vector<Thing>& out)
{
    const double mx = (double(cx) + 0.5) * kCell, mz = (double(cz) + 0.5) * kCell;
    float middle = 0;
    if (!height(mx, mz, middle)) return false;
    if (middle > -4.0f) return true; // land or very shallow

    Random random{cx, cz};
    const float deep = std::clamp((-middle - 45.0f) / 50.0f, 0.0f, 1.0f);
    const float forest = noise(mx, mz, 75, 1), meadow = noise(mx, mz, 50, 2), garden = noise(mx, mz, 60, 3);
    bool answered = true;

    const auto add = [&](Model model, double x, double z, float low, float high, float sink) {
        Thing t;
        t.x = x;
        t.z = z;
        if (!height(x, z, t.guess)) { answered = false; return; }
        t.model = uint8_t(model);
        t.full = random.between(low, high);
        t.scale = fitting_scale(model, t.full, t.guess);
        t.yaw = random.between(0, 6.2831853f);
        t.phase = random.between(0, 6.2831853f);
        t.sink = sink * t.scale;
        const float light = random.between(0.85f, 1.25f), warm = random.between(-0.18f, 0.18f);
        t.tint[0] = light * (1 + warm);
        t.tint[1] = light;
        t.tint[2] = light * (1 - warm);
        if (model == red_fan || model == bush) { // the red ones are almost black in the game's files
            const float hue = noise(x, z, 35, 9); // from coral red to purple, changing slowly across the map
            t.tint[0] *= 2.3f - 0.5f * hue;
            t.tint[1] *= 1.3f - 0.3f * hue;
            t.tint[2] *= 1.3f + 2.2f * hue;
        }
        if (model >= plate1 && model <= plate3) { // orange to pink coral plates
            const float hue = noise(x, z, 25, 11);
            t.tint[0] *= 1.9f;
            t.tint[1] *= 1.35f - 0.35f * hue;
            t.tint[2] *= 1.1f + 0.9f * hue;
        }
        if (t.scale > low * 0.5f) out.push_back(t);
    };
    const auto spot = [&](double& x, double& z) {
        x = (double(cx) + random.next()) * kCell;
        z = (double(cz) + random.next()) * kCell;
    };
    // `amount` things on average, whole numbers with the rest left to chance
    const auto count = [&](float amount) { return int(amount) + (random.next() < amount - std::floor(amount) ? 1 : 0); };
    double x, z;

    // Kelp forests: tall, close together, fewer in deep water
    if (forest > 0.52f)
        for (int i = count(settings.plants * (forest - 0.44f) * 26.0f * (1 - 0.75f * deep)); i > 0; --i) {
            spot(x, z);
            random.next() < 0.6f ? add(kelp, x, z, 0.8f, 1.9f, 0.10f) : add(ribbon, x, z, 0.7f, 1.6f, 0.10f);
        }
    // Meadows of low bushes
    if (meadow > 0.55f)
        for (int i = count(settings.plants * (meadow - 0.48f) * 24.0f); i > 0; --i) {
            spot(x, z);
            const float pick = random.next();
            pick < 0.5f ? add(broadleaf, x, z, 0.25f, 0.8f, 0.08f) : add(bush, x, z, 0.25f, 0.75f, 0.10f);
        }
    // Gardens: red fans and coral plates, more of them in deep water
    if (garden > 0.58f - 0.08f * deep)
        for (int i = count(settings.plants * (garden - 0.48f) * (18.0f + 8.0f * deep)); i > 0; --i) {
            spot(x, z);
            const float pick = random.next();
            if (pick < 0.62f) add(red_fan, x, z, 0.3f, 1.0f, 0.08f);
            else add(Model(plate1 + hash(cx, cz, uint32_t(i)) % 3), x, z, 0.25f, 0.7f, -0.12f);
        }
    // A few loners everywhere
    if (random.next() < 0.55f * settings.plants) {
        spot(x, z);
        const Model loners[] = {broadleaf, bush, red_fan, ribbon};
        add(loners[random.n % 4], x, z, 0.3f, 0.8f, 0.08f);
    }
    // Coral boulders, usually with something growing next to them
    if (random.next() < (0.09f + 0.20f * std::max(garden - 0.5f, 0.0f)) * settings.rocks) {
        spot(x, z);
        add(Model(coral1 + hash(cx, cz, 50) % 3), x, z, 0.15f, 0.5f, -1.6f);
        for (int i = count(3 * settings.plants); i > 0; --i) {
            const float angle = random.between(0, 6.2831853f), away = random.between(1.5f, 4.0f);
            add(random.next() < 0.5f ? bush : red_fan, x + std::cos(angle) * away, z + std::sin(angle) * away, 0.25f, 0.6f, 0.08f);
        }
    }
    // Big rocks on their own mound of sand
    if (random.next() < 0.016f * settings.rocks) {
        spot(x, z);
        add(Model(rock1 + hash(cx, cz, 60) % 5), x, z, 0.45f, 1.0f, 0.25f);
    }
    return answered;
}

struct Key {
    int64_t x, z;
    bool operator==(const Key&) const = default;
};
struct KeyHash {
    size_t operator()(const Key& k) const { return hash(k.x, k.z, 7); }
};

// The cells around the player. The game thread fills it, the render thread reads and measures.
struct Field {
    std::mutex lock;
    std::unordered_map<Key, std::vector<Thing>, KeyHash> cells;

    void clear()
    {
        std::lock_guard hold(lock);
        cells.clear();
    }

    // Game thread: adds missing cells, nearest first, until `enough()` says the time is up. False: no answer from the game.
    template <typename Height, typename Enough>
    bool update(double x, double z, const Settings& settings, Height&& height, Enough&& enough)
    {
        const int reach = int(std::ceil(settings.distance / kCell));
        const int64_t cx = int64_t(std::floor(x / kCell)), cz = int64_t(std::floor(z / kCell));
        if (reach != reach_) { // cells sorted by distance, once
            reach_ = reach;
            order_.clear();
            for (int i = -reach; i <= reach; ++i)
                for (int k = -reach; k <= reach; ++k)
                    if (i * i + k * k <= reach * reach) order_.push_back({i, k});
            std::sort(order_.begin(), order_.end(), [](const Key& a, const Key& b) { return a.x * a.x + a.z * a.z < b.x * b.x + b.z * b.z; });
            next_ = 0;
        }
        if (!(Key{cx, cz} == center_)) { // moved: start again from the nearest and drop what is far behind
            center_ = {cx, cz};
            next_ = 0;
            const int64_t keep = int64_t(reach + 3) * (reach + 3);
            std::lock_guard hold(lock);
            std::erase_if(cells, [&](const auto& c) {
                const int64_t dx = c.first.x - cx, dz = c.first.z - cz;
                return dx * dx + dz * dz > keep;
            });
        }
        while (next_ < order_.size() && !enough()) {
            const Key key{cx + order_[next_].x, cz + order_[next_].z};
            {
                std::lock_guard hold(lock);
                if (cells.contains(key)) { ++next_; continue; }
            }
            std::vector<Thing> things;
            if (!grow_cell(key.x, key.z, settings, height, things)) return false;
            std::lock_guard hold(lock);
            cells.emplace(key, std::move(things));
            ++next_;
        }
        return true;
    }

private:
    int reach_ = -1;
    size_t next_ = 0;
    std::vector<Key> order_;
    Key center_{INT64_MIN, 0};
};

} // namespace field
