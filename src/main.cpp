// Underwater Revamp 1.0: an SWML mod for Stormworks.
//
// 1. The water look: when the game first uses one of its water or light shaders, the shader's text is changed in the
//    graphics driver (water_shaders.h has the changes, live_patch.h swaps them in). No game files are changed.
// 2. Every frame: works out how much light gives the wanted water color with the game's current brightness, contrast
//    and time of day, and moves the ripples and rays along.
// 3. Plants and rocks: field.h decides what grows where around the player, asking the game how high the terrain is.
//    scenery.h draws them with the game's own models, in the same pass as the game's solid objects.
//
// 4. Vehicles: vehicles.h reads where they are from the game's physics, so small plants bend under them.
// 5. Solid rocks: solid_rocks.h adds collision for the rocks near the player.
//
// 6. Shallow and deep water: seafloor.h keeps a map of how deep the water is around the player.
//
// The save is never changed. The first four only change what this player sees; solid rocks are part of the physics.
#include "game.h"
#include "hooks.h"
#include "log.h"
#include "present.h"
#include "resolve.h"
#include "sdk.h"
#include "sdk_v2.hpp"
#include "status_line.h"
#include "live_patch.h"
#include "scenery.h"
#include "seafloor.h"
#include "solid_rocks.h"
#include "water_shaders.h"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>

namespace {

constexpr uint32_t kCheckedBuild = 0x6b21ad68; // Stormworks v1.15.33: the version everything below was checked on

std::atomic<bool> g_show_seafloor{false};

// ---- the camera's place in the world, passed from the render thread to the game thread ----------------------------
struct Camera {
    double x = 0, y = 0, z = 0;
    uint64_t time_ms = 0; // when it was read; 0 = never
};
std::mutex g_camera_lock;
Camera g_camera;

// ---- settings (read on the game thread, used on the render thread) -------------------------------------------------
struct Settings {
    float color[3] = {46, 108, 132}; // the water color as it should look on screen, 0 to 255
    float clarity = 1, darkness = 1, sky = 0.12f, rays = 1, ray_distance = 70, ripples = 1, ripple_size = 1, speed = 0.7f;
    field::Settings field;
    bool shadows = true, bend = true, solid = true;
    float murky = 0.1f, blue = 0.38f, haze = 0.8f, foam = 1; // seen from above the water
    float shallow_color[3] = {64, 178, 186}, shallow_until = 3, deep_from = 30, depth_change = 1, shallow_murky = 0.12f, shallow_tint = 0;
    float bend_height = 4;
};
std::mutex g_settings_lock;
Settings g_settings;
std::atomic<bool> g_replant{false}; // forget everything that grows and start again

void read_settings()
{
    const auto number = [](const wchar_t* section, const wchar_t* key, double fallback, double low, double high) {
        return static_cast<float>(swml2::number(section, key, fallback, low, high));
    };
    Settings s;
    s.color[0] = number(L"water", L"water_red", 46, 0, 255);
    s.color[1] = number(L"water", L"water_green", 108, 0, 255);
    s.color[2] = number(L"water", L"water_blue", 132, 0, 255);
    s.clarity = number(L"water", L"clarity", 1, 0.1, 5);
    s.darkness = number(L"water", L"depth_darkness", 1, 0, 3);
    s.sky = number(L"water", L"sky_visibility", 0.12, 0, 1);
    s.rays = number(L"rays", L"ray_strength", 1, 0, 5);
    s.ray_distance = number(L"rays", L"ray_distance", 70, 10, 200);
    s.ripples = number(L"ripples", L"ripple_strength", 1, 0, 5);
    s.ripple_size = number(L"ripples", L"ripple_size", 1, 0.1, 5);
    s.speed = number(L"ripples", L"speed", 0.7, 0, 5);
    s.field.plants = number(L"plants", L"plant_amount", 1, 0, 3);
    s.field.rocks = number(L"plants", L"rock_amount", 1, 0, 3);
    s.field.distance = number(L"plants", L"distance", 130, 40, 250);
    s.shadows = swml2::boolean(L"plants", L"shadows", true);
    s.bend = swml2::boolean(L"plants", L"bend", true);
    s.bend_height = number(L"plants", L"bend_height", 4, 0, 15);
    s.shallow_color[0] = number(L"depth", L"shallow_red", 64, 0, 255);
    s.shallow_color[1] = number(L"depth", L"shallow_green", 178, 0, 255);
    s.shallow_color[2] = number(L"depth", L"shallow_blue", 186, 0, 255);
    s.shallow_tint = number(L"depth", L"shallow_tint", 0, 0, 1);
    s.shallow_until = number(L"depth", L"shallow_until", 3, 0, 100);
    s.deep_from = number(L"depth", L"deep_from", 30, 1, 300);
    s.shallow_murky = number(L"depth", L"shallow_murkiness", 0.12, 0, 1);
    s.depth_change = number(L"depth", L"depth_change", 1, 0, 1);
    s.solid = swml2::boolean(L"plants", L"solid_rocks", true);
    s.murky = number(L"surface", L"murkiness", 0.1, 0, 1);
    s.blue = number(L"surface", L"blue_tint", 0.38, 0, 1);
    s.haze = number(L"surface", L"haze", 0.8, 0, 2);
    s.foam = number(L"surface", L"foam_amount", 1, 0, 2);
    g_show_seafloor = swml2::boolean(L"test", L"show_seafloor", false);
    std::lock_guard lock(g_settings_lock);
    if (s.field.plants != g_settings.field.plants || s.field.rocks != g_settings.field.rocks) g_replant = true;
    g_settings = s;
}

// ---- graphics (render thread) -------------------------------------------------------------------------------------
using UseProgram = void(WINAPI*)(unsigned);
UseProgram g_original_use = nullptr, g_original_delete = nullptr;
live_patch::GL g_gl;

// The game's sun light shader and its last step (tonemap), which tell us about the sun and the picture settings.
struct SunLight { unsigned program = 0; int camera = -1, offset = -1, direction = -1, intensity = -1; };
struct Tonemap { unsigned program = 0; int exposure = -1, contrast = -1; };
SunLight g_lighting; // in use right now
Tonemap g_tonemap;

// The shaders of the game's solid objects: they tell where that pass draws and with which matrices.
struct Solid { int now = -1, previous = -1, next = -1, normal_output = 0, color_output = 1, velocity_output = -1; };

struct Program {
    int color = -1, look = -1, light = -1, below = -1, above = -1, foam = -1, shallow = -1, zones = -1, tint = -1, floor_near = -1, floor_far = -1; // the uniforms our shader text adds
    int shadow_map = -1, shadow_near = -1, shadow_far = -1, shadow_on = -1;
    uint64_t frame = 0;                    // the last frame they were filled in
    SunLight sun;
    Tonemap tonemap;
    bool solid = false, after_solid = false; // draws solid objects / the first step after them
    Solid view;
};
std::unordered_map<unsigned, Program> g_programs;
DWORD g_render_thread = 0;
uint64_t g_frame = 1;
bool g_graphics_ready = false, g_graphics_failed = false;
std::atomic<int> g_patched{0}, g_refused{0};
std::atomic<bool> g_old_files{false};

// What the shaders get this frame.
float g_color[3]{}, g_look[4]{1, 1, 1, 1}, g_light[4]{1, 70, 0.12f, 0}, g_below = 0, g_above[4]{0.1f, 0.38f, 0.8f, 1}, g_foam = 1, g_shallow[4]{0, 0, 0, 1}, g_zones[4]{3, 30, 0, 0.12f}, g_tint = 0;
unsigned g_shadow_unit = 0; // a texture place nobody else uses; the two before it are for the seafloor maps
seafloor::Map g_floor;
seafloor::Textures g_floor_textures;
bool g_floor_on = false;

void* gl_function(const char* name)
{
    using GetProc = PROC(WINAPI*)(LPCSTR);
    static const HMODULE gl = GetModuleHandleW(L"opengl32.dll");
    if (!gl) return nullptr;
    static const auto get = reinterpret_cast<GetProc>(reinterpret_cast<void*>(GetProcAddress(gl, "wglGetProcAddress")));
    void* found = get ? reinterpret_cast<void*>(get(name)) : nullptr;
    const auto value = reinterpret_cast<intptr_t>(found);
    if (value >= -1 && value <= 3) found = reinterpret_cast<void*>(GetProcAddress(gl, name));
    return found;
}

// First time a program is used: change its shader if it is one of the water shaders. The program is in use.
Program look_at(unsigned program)
{
    Program result;
    const live_patch::Shaders shaders = live_patch::shaders_of(g_gl, program);
    if (!shaders) return result;
    const std::string text = live_patch::source_of(g_gl, shaders.fragment);

    if (text.find("uniform float exposure;") != std::string::npos && text.find("uncharted_2_tonemap") != std::string::npos)
        result.tonemap = {program, g_gl.glGetUniformLocation(program, "exposure"), g_gl.glGetUniformLocation(program, "contrast")};

    if (text.find("out vec4 gnormal_light_factor_out;") != std::string::npos) {
        if (water::kind_of(text) == water::Kind::foam) { // the foam is drawn like a solid object
            const std::string changed = water::patch_water(text, water::Kind::foam), vertex = water::patch_foam_vertex(live_patch::source_of(g_gl, shaders.vertex));
            if (!changed.empty() && !vertex.empty() && live_patch::replace_fragment(g_gl, program, shaders, text, changed, {"uw_foam"}, vertex)) {
                result.foam = g_gl.glGetUniformLocation(program, "uw_foam");
                swlog("program %u: calmer foam on", program);
            } else swlog("program %u: the foam isn't as expected, left alone", program);
        }
        result.solid = true;
        result.view = {g_gl.glGetUniformLocation(program, "mat_view_proj"), g_gl.glGetUniformLocation(program, "mat_view_proj_prev"),
                       g_gl.glGetUniformLocation(program, "mat_view_proj_next"), g_gl.glGetFragDataLocation(program, "gnormal_light_factor_out"),
                       g_gl.glGetFragDataLocation(program, "gcolor_out"), g_gl.glGetFragDataLocation(program, "gvelocity_out")};
        return result;
    }
    // The depth copy comes first (ambient occlusion and the ocean read it), then ambient occlusion, then the sun
    result.after_solid = text.find("uniform int previous_mip_level;") != std::string::npos || text.find("uniform vec3 sample_kernel") != std::string::npos ||
                         text.find("uniform sampler2DShadow texture_shadow_main_light0;") != std::string::npos;

    const water::Kind kind = water::kind_of(text);
    if (kind == water::Kind::none) return result;
    if (kind == water::Kind::old_files) {
        if (!g_old_files.exchange(true)) swlog("the v0.1 shader files are still in the game folder: put the originals back");
        return result;
    }
    const std::string changed = water::patch_water(text, kind);
    if (changed.empty() || !live_patch::replace_fragment(g_gl, program, shaders, text, changed, {"uw_color", "uw_look", "uw_light", "uw_below", "uw_shadow_map", "uw_shadow_near", "uw_shadow_far", "uw_shadow_on", "uw_above", "uw_shallow", "uw_zones", "uw_tint", "uw_floor_near", "uw_floor_far"})) {
        ++g_refused;
        swlog("program %u (kind %d): not changed, it isn't as expected (game update?)", program, int(kind));
        return result;
    }
    ++g_patched;
    swlog("program %u (kind %d): water look on", program, int(kind));
    result.color = g_gl.glGetUniformLocation(program, "uw_color");
    result.look = g_gl.glGetUniformLocation(program, "uw_look");
    result.light = g_gl.glGetUniformLocation(program, "uw_light");
    result.below = g_gl.glGetUniformLocation(program, "uw_below");
    result.above = g_gl.glGetUniformLocation(program, "uw_above");
    result.shallow = g_gl.glGetUniformLocation(program, "uw_shallow");
    result.zones = g_gl.glGetUniformLocation(program, "uw_zones");
    result.tint = g_gl.glGetUniformLocation(program, "uw_tint");
    result.floor_near = g_gl.glGetUniformLocation(program, "uw_floor_near");
    result.floor_far = g_gl.glGetUniformLocation(program, "uw_floor_far");
    if (g_shadow_unit > 1) {
        const int near_unit = int(g_shadow_unit) - 1, far_unit = int(g_shadow_unit) - 2;
        if (result.floor_near >= 0) g_gl.glUniform1iv(result.floor_near, 1, &near_unit);
        if (result.floor_far >= 0) g_gl.glUniform1iv(result.floor_far, 1, &far_unit);
    }
    result.shadow_map = g_gl.glGetUniformLocation(program, "uw_shadow_map");
    result.shadow_near = g_gl.glGetUniformLocation(program, "uw_shadow_near");
    result.shadow_far = g_gl.glGetUniformLocation(program, "uw_shadow_far");
    result.shadow_on = g_gl.glGetUniformLocation(program, "uw_shadow_on");
    if (result.shadow_map >= 0) { // from the start: two kinds of texture must never share a place
        const int unit = int(g_shadow_unit);
        g_gl.glUniform1iv(result.shadow_map, 1, &unit);
    }
    if (kind == water::Kind::sun_light)
        result.sun = {program, g_gl.glGetUniformLocation(program, "camera_position"), g_gl.glGetUniformLocation(program, "graphics_offset"),
                      g_gl.glGetUniformLocation(program, "sun_light_direction"), g_gl.glGetUniformLocation(program, "sun_light_intensity_global")};
    return result;
}

// ---- plants and rocks (render thread) -----------------------------------------------------------------------------
scenery::Renderer g_scenery;
enum class Scenery { not_started, on, failed };
std::atomic<Scenery> g_scenery_state{Scenery::not_started};

// The solid-object pass going on now. The game also draws other scenes (previews, cameras), and some shaders keep old
// matrices from earlier, so this collects several candidates and lets the majority decide.
struct Candidate { unsigned id = 0; Solid view; };
struct Vote { unsigned id = 0; int votes = 0; };
struct SolidPass {
    int uses = 0; // how many shaders it used; 0 when there is no pass
    Candidate programs[16];
    int program_count = 0;
    Vote framebuffers[4];
} g_solid;

void note_solid(unsigned program, const Program& p)
{
    if (g_scenery_state != Scenery::on) return;
    ++g_solid.uses;
    // Early in the pass the game may still be switching to it. Asking the driver isn't free, so only a few times.
    if (g_solid.uses >= 2 && (g_solid.uses <= 8 || (g_solid.uses <= 80 && g_solid.uses % 12 == 0))) {
        const unsigned bound = g_scenery.bound_framebuffer();
        for (Vote& f : g_solid.framebuffers) {
            if (f.votes && f.id != bound) continue;
            f.id = bound;
            ++f.votes;
            break;
        }
    }
    // Not every player has the matrices of the last and next frame: the game leaves them out when neither motion blur nor
    // TAA is on
    if (p.view.now < 0 || p.view.normal_output < 0 || p.view.color_output < 0 || g_solid.program_count >= 16) return;
    for (int i = 0; i < g_solid.program_count; ++i) if (g_solid.programs[i].id == program) return;
    g_solid.programs[g_solid.program_count++] = {program, p.view};
}

// What the sun light shader said about each scene it lit lately. The game keeps its picture near zero by adding a
// whole number of kilometers to map positions; different scenes can have different offsets.
struct Lit { uint64_t frame = 0; double eye[3]{}, offset[3]{}; float sun[3]{0, -1, 0}, intensity = 1; };
Lit g_lit[6];
int g_main_lit = -1; // the scene the player sees

void note_light(const SunLight& sun) // right after it was used
{
    if (sun.camera < 0 || sun.offset < 0) return;
    float camera[3]{}, offset[3]{};
    Lit lit;
    lit.frame = g_frame;
    g_gl.glGetUniformfv(sun.program, sun.camera, camera);
    g_gl.glGetUniformfv(sun.program, sun.offset, offset);
    if (sun.direction >= 0) g_gl.glGetUniformfv(sun.program, sun.direction, lit.sun);
    if (sun.intensity >= 0) g_gl.glGetUniformfv(sun.program, sun.intensity, &lit.intensity);
    for (int i = 0; i < 3; ++i) {
        lit.eye[i] = camera[i];
        lit.offset[i] = offset[i];
    }
    int place = 0;
    for (int i = 0; i < 6; ++i) { // the same scene as before, or else the oldest
        double away = 0;
        for (int k = 0; k < 3; ++k) away += std::abs((g_lit[i].eye[k] - g_lit[i].offset[k]) - (lit.eye[k] - lit.offset[k]));
        if (g_lit[i].frame && away < 40) { place = i; break; }
        if (g_lit[i].frame < g_lit[place].frame) place = i;
    }
    g_lit[place] = lit;
}

// The scene seen from this eye. When the game just moved its zero point, the eye jumped by whole kilometers.
int find_lit(const double* eye, double* offset)
{
    int best = -1;
    for (int pass = 0; pass < 2 && best < 0; ++pass)
        for (int i = 0; i < 6; ++i) {
            if (!g_lit[i].frame || g_frame - g_lit[i].frame > 10) continue;
            double jump[3], away = 0;
            for (int k = 0; k < 3; ++k) {
                const double d = eye[k] - g_lit[i].eye[k];
                jump[k] = pass ? std::round(d / 1000) * 1000 : 0;
                away += std::abs(d - jump[k]);
            }
            if (away > 40 || (best >= 0 && g_lit[best].frame >= g_lit[i].frame)) continue;
            best = i;
            for (int k = 0; k < 3; ++k) offset[k] = g_lit[i].offset[k] + jump[k];
        }
    return best;
}

// The point all view lines go through: where screen x, screen y and distance are all zero.
bool eye_of(const float* m, double* eye)
{
    double a[3][4];
    for (int c = 0; c < 4; ++c) {
        a[0][c] = m[c * 4];
        a[1][c] = m[c * 4 + 1];
        a[2][c] = m[c * 4 + 3];
    }
    const auto det = [&](int i, int j, int k) {
        return a[0][i] * (a[1][j] * a[2][k] - a[1][k] * a[2][j]) - a[0][j] * (a[1][i] * a[2][k] - a[1][k] * a[2][i]) +
               a[0][k] * (a[1][i] * a[2][j] - a[1][j] * a[2][i]);
    };
    const double d = det(0, 1, 2);
    if (std::abs(d) < 1e-12) return false;
    eye[0] = -det(3, 1, 2) / d;
    eye[1] = -det(0, 3, 2) / d;
    eye[2] = -det(0, 1, 3) / d;
    return std::isfinite(eye[0]) && std::isfinite(eye[1]) && std::isfinite(eye[2]);
}

std::string models_folder()
{
    wchar_t exe[2048]{};
    const DWORD n = GetModuleFileNameW(nullptr, exe, 2048);
    std::wstring path(exe, n);
    path = path.substr(0, path.find_last_of(L'\\') + 1) + L"rom\\meshes\\undersea_assets\\";
    const int size = WideCharToMultiByte(CP_ACP, 0, path.c_str(), int(path.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(std::max(size, 0)), '\0');
    WideCharToMultiByte(CP_ACP, 0, path.c_str(), int(path.size()), out.data(), size, nullptr, nullptr);
    return out;
}

int texture_places()
{
    using GetIntegerv = void(WINAPI*)(unsigned, int*);
    int count = 0;
    if (const auto get = reinterpret_cast<GetIntegerv>(gl_function("glGetIntegerv"))) get(0x8B4D, &count);
    return count;
}

// glUseProgram without going through this mod again
UseProgram g_driver_use = nullptr;
void WINAPI plain_use(unsigned program) { (g_original_use ? g_original_use : g_driver_use)(program); }

vehicles::Reader g_vehicles;
int g_trouble = 0;  // passes where no known scene fitted, for the log
int g_unusable = 0; // passes without any shader this mod can work with

// Between the game's solid objects and the step that uses them.
void draw_scenery()
{
    const SolidPass pass = g_solid;
    g_solid = {};
    if (g_scenery_state != Scenery::on) return;
    if (!pass.program_count) {
        ++g_unusable;
        return;
    }
    Settings settings;
    {
        std::lock_guard lock(g_settings_lock);
        settings = g_settings;
    }
    if (settings.field.plants <= 0 && settings.field.rocks <= 0) {
        g_scenery.shadow_on = false;
        return;
    }

    unsigned framebuffer = 0;
    int votes = 0;
    for (const Vote& f : pass.framebuffers) if (f.votes > votes) { votes = f.votes; framebuffer = f.id; }
    if (!framebuffer) return;

    // The matrix most shaders agree on, if its eye fits a scene that was lit just now
    float matrices[16][16]{};
    for (int i = 0; i < pass.program_count; ++i) g_gl.glGetUniformfv(pass.programs[i].id, pass.programs[i].view.now, matrices[i]);
    int best = -1, best_score = -1, best_lit = -1;
    double best_offset[3]{}, best_eye[3]{};
    for (int i = 0; i < pass.program_count; ++i) {
        double eye[3], offset[3]{};
        if (!eye_of(matrices[i], eye)) continue;
        const int lit = find_lit(eye, offset);
        if (lit < 0) continue;
        int score = lit == g_main_lit ? 1 : 0;
        if (pass.programs[i].view.previous >= 0 && pass.programs[i].view.next >= 0) score += 100; // knows about motion: best
        for (int k = 0; k < pass.program_count; ++k) if (memcmp(matrices[i], matrices[k], sizeof matrices[i]) == 0) score += 2;
        if (score <= best_score) continue;
        best = i;
        best_score = score;
        best_lit = lit;
        for (int k = 0; k < 3; ++k) {
            best_offset[k] = offset[k];
            best_eye[k] = eye[k];
        }
    }
    if (best < 0) { // a preview, or the first frames
        ++g_trouble;
        return;
    }

    scenery::View view;
    const Candidate& chosen = pass.programs[best];
    view.framebuffer = framebuffer;
    view.normal_output = chosen.view.normal_output;
    view.color_output = chosen.view.color_output;
    view.velocity_output = chosen.view.velocity_output;
    memcpy(view.now, matrices[best], sizeof view.now);
    memcpy(view.previous, view.now, sizeof view.previous); // without motion data: as if standing still
    memcpy(view.next, view.now, sizeof view.next);
    if (chosen.view.previous >= 0) g_gl.glGetUniformfv(chosen.id, chosen.view.previous, view.previous);
    if (chosen.view.next >= 0) g_gl.glGetUniformfv(chosen.id, chosen.view.next, view.next);
    static int motion = -1;
    if (motion != (chosen.view.velocity_output >= 0)) {
        motion = chosen.view.velocity_output >= 0;
        swlog("the game's motion data (motion blur, TAA) is %s", motion ? "on" : "off");
    }
    for (int i = 0; i < 3; ++i) {
        view.offset[i] = best_offset[i];
        view.camera[i] = best_eye[i] - best_offset[i];
        view.sun[i] = g_lit[best_lit].sun[i];
    }
    if (view.camera[1] > 40) return; // too high above the water to see any of it
    static float last_water = 0, plant_time = 0; // steady, also when the water's clock starts over
    plant_time += std::clamp(g_light[3] - last_water, 0.0f, 0.2f) * 1.4f;
    last_water = g_light[3];
    view.time = plant_time;
    view.distance = settings.field.distance;
    view.shadows = settings.shadows && g_shadow_unit > 0;
    view.bend_height = settings.bend_height;
    view.main = best_lit == g_main_lit;
    static std::vector<vehicles::Body> bodies;
    g_vehicles.get(bodies);
    view.bodies = &bodies; // always: they also keep the seafloor measuring and tall plants out of vehicles
    view.bend = settings.bend;
    g_scenery.draw(view, uint32_t(g_frame));
}

void WINAPI on_use_program(unsigned program)
{
    g_original_use(program);
    if (GetCurrentThreadId() != g_render_thread) return;
    if (g_lighting.program && g_lighting.program != program) {
        note_light(g_lighting);
        g_lighting = {};
    }
    if (!program) return;
    auto it = g_programs.find(program);
    if (it == g_programs.end()) it = g_programs.emplace(program, look_at(program)).first;
    Program& p = it->second;
    if (p.solid) {
        if (p.foam >= 0) g_gl.glUniform1fv(p.foam, 1, &g_foam);
        note_solid(program, p);
        return;
    }
    if (p.after_solid && g_solid.uses) draw_scenery();
    if (p.sun.program) {
        g_lighting = p.sun;
        if (p.floor_near >= 0 && g_floor_on && g_floor_textures.ready()) g_floor_textures.bind();
        if (p.shadow_map >= 0 && g_scenery_state == Scenery::on) g_scenery.bind_shadow(g_shadow_unit);
    }
    if (p.frame == g_frame) return;
    p.frame = g_frame;
    if (p.tonemap.program) g_tonemap = p.tonemap;
    if (p.color >= 0) g_gl.glUniform3fv(p.color, 1, g_color);
    if (p.look >= 0) g_gl.glUniform4fv(p.look, 1, g_look);
    if (p.light >= 0) g_gl.glUniform4fv(p.light, 1, g_light);
    if (p.shallow >= 0) g_gl.glUniform4fv(p.shallow, 1, g_shallow);
    if (p.tint >= 0) g_gl.glUniform1fv(p.tint, 1, &g_tint);
    if (p.zones >= 0) g_gl.glUniform4fv(p.zones, 1, g_zones);
    if (p.above >= 0) g_gl.glUniform4fv(p.above, 1, g_above);
    if (p.below >= 0) g_gl.glUniform1fv(p.below, 1, &g_below);
    if (p.shadow_on >= 0) {
        // Fade out as the sun gets low, where shadows would become endlessly long
        const float high = g_main_lit >= 0 ? std::clamp((-g_lit[g_main_lit].sun[1] - 0.10f) / 0.20f, 0.0f, 1.0f) : 0.0f;
        const float on = g_scenery_state == Scenery::on && g_scenery.shadow_on ? high * 0.92f : 0.0f;
        g_gl.glUniform1fv(p.shadow_on, 1, &on);
        g_gl.glUniformMatrix4fv(p.shadow_near, 1, 0, g_scenery.shadow_near);
        g_gl.glUniformMatrix4fv(p.shadow_far, 1, 0, g_scenery.shadow_far);
    }
}

void WINAPI on_delete_program(unsigned program)
{
    if (GetCurrentThreadId() == g_render_thread) {
        g_programs.erase(program);
        if (g_lighting.program == program) g_lighting = {};
        if (g_tonemap.program == program) g_tonemap = {};
    }
    g_original_delete(program);
}

// The game's tonemap.glslf turns light into screen colors. This goes the other way: how much light gives this color?
float light_for(float screen, float exposure, float contrast)
{
    const auto curve = [exposure](float x) {
        x *= exposure;
        return (x * (0.22f * x + 0.01f) + 0.005f) / (x * (0.22f * x + 0.10f) + 0.15f) - 0.01f / 0.30f;
    };
    const float wanted = std::pow(std::max((screen / 255.0f - 0.5f) / contrast + 0.5f, 0.0f), 2.2f) * curve(11.2f);
    float low = 0, high = 100;
    for (int i = 0; i < 40; ++i) {
        const float middle = (low + high) / 2;
        (curve(middle) < wanted ? low : high) = middle;
    }
    return low;
}

void prepare_frame()
{
    Settings s;
    {
        std::lock_guard lock(g_settings_lock);
        s = g_settings;
    }

    float exposure = 2.0f, contrast = 1.0f;
    if (g_tonemap.program && g_tonemap.exposure >= 0) g_gl.glGetUniformfv(g_tonemap.program, g_tonemap.exposure, &exposure);
    if (g_tonemap.program && g_tonemap.contrast >= 0) g_gl.glGetUniformfv(g_tonemap.program, g_tonemap.contrast, &contrast);
    if (!(exposure > 0.01f && exposure < 1000.0f)) exposure = 2.0f;
    if (!(contrast > 0.2f && contrast < 5.0f)) contrast = 1.0f;

    // The scene the player sees: of those lit in the last frame, the one closest to where the player just was
    static double last_place[3]{};
    static bool placed = false;
    static int lost = 0;
    int seen = -1;
    double nearest = 60;
    const auto fresh = [](const Lit& l) { return l.frame && g_frame - l.frame <= 2; };
    for (int i = 0; placed && i < 6; ++i) {
        if (!fresh(g_lit[i])) continue;
        double away = 0;
        for (int k = 0; k < 3; ++k) away += std::abs(g_lit[i].eye[k] - g_lit[i].offset[k] - last_place[k]);
        if (away < nearest) { nearest = away; seen = i; }
    }
    lost = seen >= 0 ? 0 : lost + 1;
    if (seen < 0 && (!placed || lost > 20)) // teleported, or a new world: take the newest
        for (int i = 0; i < 6; ++i)
            if (fresh(g_lit[i]) && (seen < 0 || g_lit[i].frame > g_lit[seen].frame)) seen = i;
    if (seen >= 0) {
        g_main_lit = seen;
        placed = true;
        for (int k = 0; k < 3; ++k) last_place[k] = g_lit[seen].eye[k] - g_lit[seen].offset[k];
        g_below = std::clamp(float(-last_place[1] - 0.3) / 1.5f, 0.0f, 1.0f);
        std::lock_guard lock(g_camera_lock);
        g_camera = {last_place[0], last_place[1], last_place[2], GetTickCount64()};
    }

    // Daylight: 1 while the sun is up, close to 0 at night.
    float direction[3] = {0, -1, 0}, intensity = 1;
    if (g_main_lit >= 0) {
        std::copy(g_lit[g_main_lit].sun, g_lit[g_main_lit].sun + 3, direction);
        intensity = g_lit[g_main_lit].intensity;
    }
    const float height = std::clamp((-direction[1] + 0.02f) / 0.27f, 0.0f, 1.0f);
    const float day = std::max(std::clamp(intensity * 5.0f, 0.0f, 1.0f) * height * height * (3 - 2 * height), 0.03f);

    // How deep the water is where the player is: shallow water is lighter and clearer
    static float here = 1; // 0 shallow, 1 deep
    static uint64_t next_map = 0;
    const uint64_t ms = GetTickCount64();
    if (g_floor_on && placed && ms >= next_map) {
        next_map = ms + 100;
        static std::vector<float> fine, coarse;
        g_floor.pictures(last_place[0], last_place[2], fine, coarse);
        g_floor_textures.upload(fine, coarse);
        const float at = std::clamp((g_floor.down_at(last_place[0], last_place[2]) - s.shallow_until) / std::max(s.deep_from - s.shallow_until, 0.5f), 0.0f, 1.0f);
        here += (1 + (at * at * (3 - 2 * at) - 1) * s.depth_change - here) * 0.08f;
    }
    if (!g_floor_on) here = 1;
    for (int i = 0; i < 3; ++i) {
        g_color[i] = light_for(s.color[i] + (s.shallow_color[i] - s.color[i]) * (1 - here) * s.shallow_tint, exposure, contrast) * day;
        g_shallow[i] = light_for(s.shallow_color[i], exposure, contrast) * day;
    }
    g_shallow[3] = here;
    g_tint = s.shallow_tint;
    const float zones[4] = {s.shallow_until, s.deep_from, g_floor_on && g_floor_textures.ready() ? s.depth_change : 0.0f, s.shallow_murky};
    std::copy(zones, zones + 4, g_zones);

    using Clock = std::chrono::steady_clock;
    static auto last = Clock::now();
    static double water_time = 0; // adds up, so changing the speed doesn't make the water jump
    const auto now = Clock::now();
    water_time = std::fmod(water_time + std::min(std::chrono::duration<double>(now - last).count(), 0.25) * s.speed, 7200.0);
    last = now;

    const float look[4] = {s.clarity * (1.25f - 0.25f * here), s.darkness, s.ripples, s.ripple_size};
    const float light[4] = {s.rays, s.ray_distance, s.sky, static_cast<float>(water_time)};
    const float above[4] = {s.murky, s.blue, s.haze, day};
    std::copy(above, above + 4, g_above);
    g_foam = s.foam;
    std::copy(look, look + 4, g_look);
    std::copy(light, light + 4, g_light);

    static uint64_t next_log = 0;
    if (g_main_lit >= 0 && GetTickCount64() >= next_log) { // helps to tune the look from a player's log
        next_log = GetTickCount64() + 15000;
        if (g_floor_on) swlog("water under the player: %.1f m deep, look %.2f (0 shallow, 1 deep)", g_floor.down_at(last_place[0], last_place[2]), here);
        swlog("exposure %.3f contrast %.3f sun %.3f (%.2f %.2f %.2f) day %.2f water %.3f %.3f %.3f", exposure, contrast, intensity,
              direction[0], direction[1], direction[2], day, g_color[0], g_color[1], g_color[2]);
    }
}

bool start_graphics()
{
    g_render_thread = GetCurrentThreadId();
    if (!g_gl.load(&gl_function, &swlog)) return false;
    void* use = gl_function("glUseProgram");
    void* remove = gl_function("glDeleteProgram");
    if (!use || !remove) return false;
    g_driver_use = reinterpret_cast<UseProgram>(use);
    using GetString = const char*(WINAPI*)(unsigned);
    if (const auto get = reinterpret_cast<GetString>(gl_function("glGetString"))) {
        const char *card = get(0x1F01), *driver = get(0x1F02);
        swlog("graphics card: %s, driver %s, %d texture places", card ? card : "?", driver ? driver : "?", texture_places());
    }
    if (const int places = texture_places(); places >= 32) g_shadow_unit = unsigned(places) - 10; // Glass Reflections uses the last 7
    g_floor_on = g_shadow_unit > 1 && g_floor_textures.start(&gl_function, g_shadow_unit - 1, g_shadow_unit - 2);
    // Without plants the water look still works
    g_scenery_state = g_scenery.start(&gl_function, g_gl, &plain_use, models_folder()) ? Scenery::on : Scenery::failed;
    if (g_scenery_state == Scenery::failed) swlog("plants and rocks are off");
    // glDeleteProgram first: if the second hook fails, the first one alone does no harm.
    return
           hook_address(reinterpret_cast<uintptr_t>(remove), reinterpret_cast<void*>(&on_delete_program), reinterpret_cast<void**>(&g_original_delete)) &&
           hook_address(reinterpret_cast<uintptr_t>(use), reinterpret_cast<void*>(&on_use_program), reinterpret_cast<void**>(&g_original_use));
}

void on_frame(HDC)
{
    if (g_graphics_failed) return;
    if (!g_graphics_ready) {
        prepare_frame();
        g_graphics_ready = start_graphics();
        g_graphics_failed = !g_graphics_ready;
        swlog(g_graphics_ready ? "graphics hooks on" : "graphics hooks FAILED: the water stays as the game makes it");
        return;
    }
    ++g_frame;
    prepare_frame();

    g_solid = {};

    if (g_scenery_state != Scenery::on) return;
    // For the log: a line now and then, and right away when most plants vanish from one moment to the next
    static uint64_t next_log = 0, next_alarm = 0;
    static int before = 0;
    static bool ground = true;
    if (ground == g_scenery.no_ground) {
        ground = !ground;
        swlog(ground ? "the seafloor is back: plants on" : "no seafloor in this picture (workbench): plants hidden");
    }
    const int drawn = g_scenery.drawn, waiting = g_scenery.waiting;
    const uint64_t now = GetTickCount64();
    const bool alarm = before > 200 && drawn < before / 4 && now >= next_alarm;
    if (alarm) next_alarm = now + 2000;
    if (alarm || now >= next_log) {
        if (!alarm) next_log = now + 15000;
        const Lit none, &lit = g_main_lit >= 0 ? g_lit[g_main_lit] : none;
        swlog("%sscenery: %d drawn (was %d), %d waiting; eye %.1f %.1f %.1f offset %.0f %.0f %.0f, scene %d lit %llu frames ago, %d misfits, %d unusable",
              alarm ? "DROP " : "", drawn, before, waiting, lit.eye[0], lit.eye[1], lit.eye[2], lit.offset[0], lit.offset[1], lit.offset[2],
              g_main_lit, static_cast<unsigned long long>(g_frame - lit.frame), g_trouble, g_unusable);
        g_trouble = g_unusable = 0;
    }
    before = drawn;
}

// ---- seafloor height (game thread) --------------------------------------------------------------------------------
// float height(world, {x, y, z}). It is 140655a40 in v1.15.33; the byte pattern finds it again after game updates and
// also covers the fields checked in ask_height(), so if the game changes them the pattern no longer matches.
constexpr char kHeightPattern[] =
    "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 70 0F 10 02 48 8B F2 48 8B F9 0F 29 7C 24 60 F2 0F 59 05 "
    "?? ?? ?? ?? 44 0F 29 44 24 50 F2 44 0F 10 05 ?? ?? ?? ?? 44 0F 29 4C 24 40 F2 44 0F 10 4A 10 F2 41 0F 58 C0 E8 ?? "
    "?? ?? ?? F2 0F 10 3D ?? ?? ?? ?? F2 0F 59 C7 F2 0F 5E C7 F2 41 0F 58 C0 E8 ?? ?? ?? ?? F2 44 0F 59 0D ?? ?? ?? ?? "
    "F2 0F 2C D8 F2 45 0F 58 C8 89 9C 24 80 00 00 00 41 0F 28 C1 E8 ?? ?? ?? ?? F2 0F 59 C7 F2 0F 5E C7 F2 41 0F 58 C0 "
    "E8 ?? ?? ?? ?? 8B AF 58 65 00 00 33 C9 F2 0F 2C C0 89 84 24 84 00 00 00 69 C3 E8 03 00 00 8B 9F 5C 65 00 00 48 8B "
    "BF 50 65 00 00";
constexpr size_t kMaps = 0x6550, kMapSlots = 0x6558; // the world's list of maps, and how many slots it has

using HeightFn = float(__fastcall*)(void* world, const double* position);
HeightFn g_height = nullptr;

// False when there is no world to ask, or the game code faulted.
bool ask_height(void* world, const double* position, float& height)
{
    __try {
        const auto* w = static_cast<const uint8_t*>(world);
        const auto slots = *reinterpret_cast<const uint32_t*>(w + kMapSlots);
        if (!*reinterpret_cast<void* const*>(w + kMaps) || slots == 0 || slots > 64) return false;
        height = g_height(world, position);
        return std::isfinite(height);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Every game tick, on the game's own thread: grow what is missing around the camera.
void tend(void* world)
{
    static void* last_world = nullptr;
    static uint64_t quiet_until = 0;
    static int fails = 0;
    const uint64_t now = GetTickCount64();
    if (now < quiet_until) return;

    Camera camera;
    {
        std::lock_guard lock(g_camera_lock);
        camera = g_camera;
    }
    const bool replant = g_replant.exchange(false), new_world = world != last_world;
    if (new_world || replant) {
        last_world = world;
        fails = 0;
        g_scenery.things.clear();
        if (new_world) g_floor.clear();
    }
    if (!camera.time_ms || now - camera.time_ms > 3000) return; // nothing drawn lately (menu, loading)
    if (fails >= 20) return;

    field::Settings settings;
    {
        std::lock_guard lock(g_settings_lock);
        settings = g_settings.field;
    }
    LARGE_INTEGER frequency, start;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    const auto enough = [&] { // at most 0.4 ms of each tick
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return (t.QuadPart - start.QuadPart) * 2500 > frequency.QuadPart;
    };
    const auto height = [&](double x, double z, float& out) {
        const double position[3] = {x, camera.y, z};
        return ask_height(world, position, out);
    };
    if (camera.y < 60 && !g_scenery.things.update(camera.x, camera.z, settings, height, enough)) {
        quiet_until = now + 1000;
        if (++fails == 20) swlog("the height function doesn't answer: no plants in this world");
    }

    if (camera.y < 3000) g_floor.fill_coarse(camera.x, camera.z, now, height, enough);

    static uint64_t next_line = 0;
    if (!g_show_seafloor || now < next_line) return;
    next_line = now + 500;
    float ground = 0;
    if (!height(camera.x, camera.z, ground)) return;
    char text[SWML_STATUS_LINE_MAX + 1];
    snprintf(text, sizeof text, "Seafloor %.1f m | you %.1f m", ground, camera.y);
    status_line(text, SWML_STATUS_GREEN);
}

// The world's tick, 1405e8fb0 in the SDK's address list. 11 arguments, none in floating-point registers; they are
// passed on untouched. The plants are tended right after it.
using Arg = uintptr_t;
using WorldTick = Arg(__fastcall*)(void*, Arg, Arg, Arg, Arg, Arg, Arg, Arg, Arg, Arg, Arg);
WorldTick g_world_tick = nullptr;
Arg __fastcall on_world_tick(void* world, Arg a2, Arg a3, Arg a4, Arg a5, Arg a6, Arg a7, Arg a8, Arg a9, Arg a10, Arg a11)
{
    const Arg result = g_world_tick(world, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11);
    tend(world);
    return result;
}

// ---- vehicles (physics thread) ------------------------------------------------------------------------------------
// btDiscreteDynamicsWorld::integrateTransforms(double seconds): the engine calls it for every step, to move the bodies.
using Integrate = void(__fastcall*)(void* world, double seconds);
Integrate g_integrate = nullptr;
solid::Rocks g_rocks;
bool g_rocks_ready = false;
void __fastcall on_integrate(void* world, double seconds)
{
    g_integrate(world, seconds);
    Camera camera;
    {
        std::lock_guard lock(g_camera_lock);
        camera = g_camera;
    }
    if (!camera.time_ms) return;
    const bool low = camera.y < 150; // from high up nothing below the water can be seen or touched
    if (low) g_vehicles.read(world, camera.x, camera.y, camera.z);

    static bool rays_failed = false;
    if (!rays_failed && camera.y < 1000) {
        static std::vector<const void*> ours;
        g_rocks.bodies(ours);
        g_floor.fill_fine(camera.x, camera.z, GetTickCount64(), 32, [&](double x, double z, double from, double to, double& y) {
            return !rays_failed && seafloor::cast_down(world, x, z, from, to, &ours, &y, &rays_failed);
        });
        if (rays_failed) swlog("the seafloor can't be measured with rays: using the rough heights");
    }

    if (!g_rocks_ready || !g_vehicles.working()) return;
    static std::vector<solid::Rock> rocks;
    bool on = false;
    {
        std::lock_guard lock(g_settings_lock);
        on = g_settings.solid && g_settings.field.rocks > 0;
    }
    if (on && low) g_scenery.rocks(rocks);
    else rocks.clear();
    g_rocks.step(world, rocks, camera.x, camera.y, camera.z, g_vehicles.latest());
}

bool watch_vehicles()
{
    constexpr uintptr_t kIntegrate = 0x14013e4d0; // on the checked build
    const uintptr_t table = native_find_vtable("btDiscreteDynamicsWorld");
    if (game_build() != kCheckedBuild || !table || !native_find_vtable("btCompoundShape")) return false;
    const uintptr_t target = reinterpret_cast<const uintptr_t*>(table)[35];
    if (target != kIntegrate - kGhidraImageBase + game_base()) return false;
    return hook_address(target, reinterpret_cast<void*>(&on_integrate), reinterpret_cast<void**>(&g_integrate));
}

// ---- start --------------------------------------------------------------------------------------------------------
swml_handle g_status_timer = 0;
bool g_plants_ready = false;
void report(const swml_event*, void*) // every 2 seconds, on the game thread
{
    read_settings();
    if (g_graphics_failed) mod_status("Off: couldn't reach the graphics driver (see log)");
    else if (g_old_files) mod_status("Put your 3 original shader files back in the game folder, then restart");
    else if (g_refused) mod_status("Partly on: %d water shaders changed, %d not (see log)", g_patched.load(), g_refused.load());
    else if (g_patched && (!g_plants_ready || g_scenery_state == Scenery::failed)) mod_status("Water look on, plants off (see log)");
    else if (g_patched) mod_status("OK - water look on, %d plants and rocks in view", g_scenery.drawn.load());
    else mod_status("Waiting for a world to load");
}

swml_handle g_settings_listener = 0;
void on_settings_changed(const swml_event*, void*) { read_settings(); }

bool setup()
{
    if (!swml2::require(SWML_CAP_GAME_LOOP, "Underwater Revamp")) return false;
    read_settings();
    // A change in SWML's in-game menu counts right away. Without that event, report() sees it within 2 seconds.
    swml2::on("underwater_revamp.settings.changed", &on_settings_changed, nullptr, g_settings_listener);
    present_add_callback(&on_frame);
    swml2::task(SWML_LANE_GAME, report, nullptr, g_status_timer, 2000, 2000);

    mod_ported_to(kCheckedBuild); // without this SWML refuses the world tick hook

    // The plants need these two; the water look works without them
    g_height = reinterpret_cast<HeightFn>(native_find_pattern(kHeightPattern));
    if (!g_height) swlog("height function not found (game update?): no plants");
    else if (!hook_game(0x1405e8fb0, reinterpret_cast<void*>(&on_world_tick), reinterpret_cast<void**>(&g_world_tick)))
        swlog("world tick not found (game update?): no plants");
    else g_plants_ready = true;
    g_rocks_ready = game_build() == kCheckedBuild && g_rocks.start(models_folder());
    if (!g_rocks_ready) swlog("rocks can't be made solid on this game version");
    if (!watch_vehicles()) swlog("vehicles can't be watched on this game version: plants won't bend");
    return true;
}
ModSetup registration{setup};

} // namespace
