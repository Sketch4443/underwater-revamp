// Makes the rocks solid. The big rocks use the collision shapes that come with the game (rock_seabed_med_01_phys.phys and
// so on); the coral boulders have none, so theirs is made from the visible model.
//
// Each solid is a normal "triangle mesh" object of the game, built, added and removed with the game's own functions,
// the same way it makes its ground. To the rest of the game a rock looks like a piece of terrain. Everything in Rocks
// runs on the game's physics thread. Only rocks near the player are solid.
#pragma once
#include "field.h"
#include "vehicles.h"

#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace solid {

// A rock as it is drawn right now.
struct Rock {
    double x = 0, y = 0, z = 0; // y: the model's zero point
    float scale = 1, yaw = 0;
    uint8_t model = 0;
};

struct Shape { std::vector<float> points; float reach = 0; }; // 3 numbers for each corner, 3 corners for each triangle

inline std::vector<char> read_file(const std::string& path)
{
    std::ifstream file(path, std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(file)), {});
}

inline void measure_reach(Shape& s)
{
    s.reach = 0;
    for (size_t i = 0; i + 2 < s.points.size(); i += 3)
        s.reach = std::max(s.reach, std::sqrt(s.points[i] * s.points[i] + s.points[i + 1] * s.points[i + 1] + s.points[i + 2] * s.points[i + 2]));
}

// .phys: "phys", 2 numbers of 2 bytes, how many corners (2 bytes), then the corners
inline bool load_phys(const std::string& path, Shape& out)
{
    const std::vector<char> bytes = read_file(path);
    if (bytes.size() < 10 || std::memcmp(bytes.data(), "phys", 4) != 0) return false;
    uint16_t count = 0;
    std::memcpy(&count, bytes.data() + 8, 2);
    if (count < 3 || count % 3 != 0 || bytes.size() < 10 + size_t(count) * 12) return false;
    out.points.resize(size_t(count) * 3);
    std::memcpy(out.points.data(), bytes.data() + 10, size_t(count) * 12);
    for (float f : out.points) if (!(std::abs(f) < 1000)) return false;
    measure_reach(out);
    return true;
}

// The same from a visible model (.mesh)
inline bool load_mesh(const std::string& path, Shape& out)
{
    const std::vector<char> bytes = read_file(path);
    if (bytes.size() < 18 || std::memcmp(bytes.data(), "mesh", 4) != 0) return false;
    uint16_t vertices = 0;
    uint32_t count = 0;
    std::memcpy(&vertices, bytes.data() + 8, 2);
    const size_t end = 14 + size_t(vertices) * 28;
    if (bytes.size() < end + 4) return false;
    std::memcpy(&count, bytes.data() + end, 4);
    if (count < 3 || count % 3 != 0 || count > 30000 || bytes.size() < end + 4 + size_t(count) * 2) return false;
    out.points.clear();
    for (size_t i = 0; i < count; ++i) {
        uint16_t index = 0;
        float p[3];
        std::memcpy(&index, bytes.data() + end + 4 + i * 2, 2);
        if (index >= vertices) return false;
        std::memcpy(p, bytes.data() + 14 + size_t(index) * 28, 12);
        for (float f : p) {
            if (!(std::abs(f) < 1000)) return false;
            out.points.push_back(f);
        }
    }
    measure_reach(out);
    return true;
}

// The rock's corners, turned and scaled exactly like the vertex shader in scenery.h does it, around the rock's place.
inline std::vector<float> placed(const Shape& shape, const Rock& rock)
{
    std::vector<float> out(shape.points.size());
    const float c = std::cos(rock.yaw), s = std::sin(rock.yaw);
    for (size_t i = 0; i + 2 < out.size(); i += 3) {
        const float x = shape.points[i] * rock.scale, z = shape.points[i + 2] * rock.scale;
        out[i] = x * c + z * s;
        out[i + 1] = shape.points[i + 1] * rock.scale;
        out[i + 2] = z * c - x * s;
    }
    return out;
}

// True when something that moves is touching or inside the rock. Making it solid now would throw that thing away.
inline bool occupied(const std::vector<vehicles::Body>& bodies, const Rock& rock, const std::vector<float>& points, float reach)
{
    const double at[3] = {rock.x, rock.y, rock.z};
    for (const vehicles::Body& b : bodies) {
        double away = 0;
        for (int k = 0; k < 3; ++k) away += (b.position[k] - at[k]) * (b.position[k] - at[k]);
        if (away > double(reach + b.reach + 1) * (reach + b.reach + 1)) continue;
        for (const vehicles::Box& box : b.boxes) {
            // The box, upright, around the rock's place
            float low[3], high[3], middle[3];
            for (int k = 0; k < 3; ++k) {
                double center = b.position[k] - at[k], half = 0.3;
                for (int i = 0; i < 3; ++i) {
                    center += b.turn[k * 3 + i] * (box.low[i] + box.high[i]) * 0.5;
                    half += std::abs(b.turn[k * 3 + i]) * (box.high[i] - box.low[i]) * 0.5;
                }
                middle[k] = float(center);
                low[k] = float(center - half);
                high[k] = float(center + half);
            }
            for (size_t t = 0; t + 8 < points.size(); t += 9) {
                const float* p = &points[t];
                bool touching = true;
                for (int k = 0; k < 3 && touching; ++k)
                    touching = std::min({p[k], p[3 + k], p[6 + k]}) <= high[k] && std::max({p[k], p[3 + k], p[6 + k]}) >= low[k];
                if (touching) return true;
                // Is this triangle straight above the box's middle? Then the box is under the rock's skin.
                const auto side = [&](int i, int j) { return (p[j] - p[i]) * (middle[2] - p[i + 2]) - (p[j + 2] - p[i + 2]) * (middle[0] - p[i]); };
                const float d0 = side(0, 3), d1 = side(3, 6), d2 = side(6, 0);
                const bool covers = (d0 >= 0 && d1 >= 0 && d2 >= 0) || (d0 <= 0 && d1 <= 0 && d2 <= 0);
                if (covers && std::min({p[1], p[4], p[7]}) > middle[1]) return true;
            }
        }
    }
    return false;
}

// Which rocks should be solid: close enough, and not so far that it flickers at the edge.
inline bool near_enough(const Rock& rock, float reach, double x, double y, double z, bool already)
{
    const double limit = (already ? 85.0 : 65.0) + reach;
    const double dx = rock.x - x, dy = rock.y - y, dz = rock.z - z;
    return dx * dx + dy * dy + dz * dz < limit * limit;
}
inline bool same_rock(const Rock& a, const Rock& b) { return a.x == b.x && a.z == b.z && a.model == b.model; }
inline bool moved(const Rock& a, const Rock& b) { return std::abs(a.y - b.y) > 0.15 || std::abs(a.scale - b.scale) > 0.01f; }

#ifdef _WIN32
// The game's functions, checked on v1.15.33. mm_physics_scene_object_triangle_mesh is 0x198 bytes: +0x148 the engine's
// triangle list, +0x150 its shape, +0x158 edge data, +0x190 the corners to build from; +0xb8 the body in the world.
struct Calls {
    using New = void*(__fastcall*)(size_t);
    using Construct = void*(__fastcall*)(void* object, const double* position, float mass, const int* group, const int* mask);
    using Build = void(__fastcall*)(void* object);
    using Add = void(__fastcall*)(void* object, void* world, void* shape, uint8_t driven, uint8_t awake);
    New make = nullptr;
    Construct construct = nullptr;
    Build build = nullptr;
    Add add = nullptr;
    uintptr_t table = 0;

    bool find()
    {
        const auto at = [](uintptr_t address) { return address - kGhidraImageBase + game_base(); };
        // The first bytes of each, so a changed game can never get a wrong call
        const auto same = [](uintptr_t address, std::initializer_list<uint8_t> bytes) {
            return std::memcmp(reinterpret_cast<const void*>(address), bytes.begin(), bytes.size()) == 0;
        };
        table = native_find_vtable("mm_physics_scene_object_triangle_mesh");
        if (!table || !same(at(0x1409bd998), {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20}) || !same(at(0x1401a2c20), {0x48, 0x89, 0x4C, 0x24, 0x08, 0x4C, 0x8B, 0xC1}) ||
            !same(at(0x1401a4fb0), {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10}) || !same(at(0x1401a2f50), {0x48, 0x89, 0x5C, 0x24, 0x20, 0x55, 0x56, 0x57})) return false;
        make = reinterpret_cast<New>(at(0x1409bd998));
        construct = reinterpret_cast<Construct>(at(0x1401a2c20));
        build = reinterpret_cast<Build>(at(0x1401a4fb0));
        add = reinterpret_cast<Add>(at(0x1401a2f50));
        return true;
    }
};

class Rocks {
public:
    // Any thread, before the hook is on
    bool start(const std::string& folder)
    {
        if (!calls_.find()) return false;
        int phys = 0, mesh = 0;
        for (int m = 0; m < field::model_count; ++m) {
            if (!field::is_rock(m)) continue;
            const std::string name = folder + field::kModels[m].file;
            if (load_phys(name + "_phys.phys", shapes_[m])) ++phys;
            else if (load_mesh(name + ".mesh", shapes_[m])) ++mesh;
        }
        swlog("solid rocks: %d shapes from .phys files, %d from the models", phys, mesh);
        return phys + mesh > 0;
    }

    // Physics thread, once per step. wanted: the rocks as they are drawn now; empty turns everything back to soft.
    void step(void* world, const std::vector<Rock>& wanted, double x, double y, double z, const std::vector<vehicles::Body>& bodies)
    {
        if (failed_) return;
        const uint64_t now = GetTickCount64();
        if (world != world_) { // another world, or the game's old one is gone: never touch the old solids again
            if (!built_.empty() && now - last_step_ < 2000) return;
            built_.clear();
            world_ = world;
        }
        last_step_ = now;

        // Taken out of the world a while ago: nothing can still be using them
        for (size_t i = 0; i < removed_.size();) {
            if (now - removed_[i].time < 3000) { ++i; continue; }
            if (!destroy(removed_[i].object)) return fail("a rock couldn't be deleted");
            removed_.erase(removed_.begin() + ptrdiff_t(i));
        }

        // Loading another save can put a new world in the same place: forget what isn't in it
        if (!built_.empty()) {
            const int count = present(world, built_.data(), int(built_.size()));
            if (count < 0) return fail("the world's list can't be read");
            std::erase_if(built_, [](const Built& b) { return !b.present; });
        }

        for (size_t i = 0; i < built_.size(); ++i) {
            const Rock* match = nullptr;
            for (const Rock& r : wanted) if (same_rock(r, built_[i].rock)) { match = &r; break; }
            const bool keep = match && near_enough(*match, shapes_[match->model].reach * match->scale, x, y, z, true) && !moved(*match, built_[i].rock);
            if (keep) continue;
            if (!take_out(world, built_[i].body)) return fail("a rock couldn't be taken out");
            removed_.push_back({built_[i].object, now});
            built_.erase(built_.begin() + ptrdiff_t(i));
            return; // one change per step
        }

        if (built_.size() < 96)
            for (size_t n = 0; n < wanted.size(); ++n) {
                const Rock& r = wanted[(next_ + n) % wanted.size()];
                const Shape& shape = shapes_[r.model];
                if (shape.points.empty() || !near_enough(r, shape.reach * r.scale, x, y, z, false)) continue;
                bool have = false;
                for (const Built& b : built_) have = have || same_rock(r, b.rock);
                if (have) continue;
                next_ = (next_ + n + 1) % wanted.size(); // the next one gets its turn when this one is occupied
                const std::vector<float> points = placed(shape, r);
                if (occupied(bodies, r, points, shape.reach * r.scale)) break;
                Built b;
                b.rock = r;
                const double position[3] = {r.x, r.y, r.z};
                const List list{points.data(), uint32_t(points.size() / 3), 0};
                if (!create(calls_, world, position, &list, b.object, b.body)) return fail("a rock couldn't be made solid");
                built_.push_back(b);
                ++made_;
                break;
            }

        if (now - last_log_ > 15000 && (made_ || !built_.empty())) {
            last_log_ = now;
            swlog("solid rocks: %zu now, %d made so far", built_.size(), made_);
        }
    }

    // Physics thread: the bodies of our rocks in the world
    void bodies(std::vector<const void*>& out) const
    {
        out.clear();
        for (const Built& b : built_) out.push_back(b.body);
    }

private:
    struct List { const float* corners; uint32_t count; uint32_t unused; };
    struct Built { Rock rock; void* object = nullptr; void* body = nullptr; bool present = false; };
    struct Removed { void* object; uint64_t time; };
    Calls calls_;
    Shape shapes_[field::model_count];
    std::vector<Built> built_;
    std::vector<Removed> removed_;
    void* world_ = nullptr;
    uint64_t last_step_ = 0, last_log_ = 0;
    size_t next_ = 0;
    int made_ = 0;
    bool failed_ = false;

    void fail(const char* what)
    {
        failed_ = true;
        swlog("solid rocks are off: %s", what);
    }
    template <typename T> static T& at(void* p, size_t offset) { return *reinterpret_cast<T*>(static_cast<uint8_t*>(p) + offset); }

    // The same steps as the game's event_create_triangle_mesh_prebuilt
    static bool create(const Calls& calls, void* world, const double* position, const List* list, void*& object, void*& body)
    {
        __try {
            object = calls.make(0x198);
            if (!object) return false;
            std::memset(object, 0, 0x198);
            const int group = 2, mask = -1; // like the ground
            calls.construct(object, position, 0.0f, &group, &mask);
            at<uintptr_t>(object, 0) = calls.table;
            at<const List*>(object, 0x190) = list;
            calls.build(object);
            void* shape = at<void*>(object, 0x150);
            if (!shape) return false;
            calls.add(object, world, shape, 0, 0);
            at<const List*>(object, 0x190) = nullptr; // only needed for building
            body = at<void*>(object, 0xb8);
            if (!body) return false;
            at<uint32_t>(body, 0x1a0) |= 0x28;
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
    // Marks which of ours are in the world's list
    static int present(void* world, Built* built, int count)
    {
        __try {
            const int n = at<int>(world, 0x0c);
            void* const* list = at<void* const*>(world, 0x18);
            if (n < 0 || n > 200000 || (n && !list)) return -1;
            int found = 0;
            for (int i = 0; i < count; ++i) built[i].present = false;
            for (int k = 0; k < n; ++k)
                for (int i = 0; i < count; ++i)
                    if (built[i].body == list[k] && !built[i].present) {
                        built[i].present = true;
                        ++found;
                    }
            return found;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return -1;
        }
    }
    // world->removeRigidBody(body)
    static bool take_out(void* world, void* body)
    {
        using Remove = void(__fastcall*)(void*, void*);
        __try {
            at<Remove*>(world, 0)[22](world, body);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
    // The object's own destructor frees its body, shape and triangles too
    static bool destroy(void* object)
    {
        using Destroy = void*(__fastcall*)(void*, unsigned);
        __try {
            at<Destroy*>(object, 0)[0](object, 1);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
};
#endif

} // namespace solid
