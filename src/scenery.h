// Draws the plants and rocks into the game's picture, after its own solid objects and before its lighting, so they get
// the game's sun, lamps and water like everything else.
//
// The game's height function knows the seafloor only roughly, and not the hand-made ground around islands. So for each
// plant this looks straight down through the picture's depth and finds where the ground really is. Nothing is drawn
// before its ground was measured twice with the same result.
#pragma once
#include "field.h"
#include "live_patch.h"
#include "solid_rocks.h"
#include "vehicles.h"

#include <array>
#include <atomic>
#include <cstring>
#include <fstream>

namespace scenery {

#define SC_FUNCTIONS(X)                                                                                                \
    X(void, glGetIntegerv, (unsigned, int*))                                                                           \
    X(void, glGetFloatv, (unsigned, float*))                                                                           \
    X(unsigned char, glIsEnabled, (unsigned))                                                                          \
    X(void, glEnable, (unsigned))                                                                                      \
    X(void, glDisable, (unsigned))                                                                                     \
    X(void, glViewport, (int, int, int, int))                                                                          \
    X(void, glDepthMask, (unsigned char))                                                                              \
    X(void, glDepthFunc, (unsigned))                                                                                   \
    X(void, glColorMask, (unsigned char, unsigned char, unsigned char, unsigned char))                                 \
    X(void, glActiveTexture, (unsigned))                                                                               \
    X(void, glBindTexture, (unsigned, unsigned))                                                                       \
    X(void, glBindSampler, (unsigned, unsigned))                                                                       \
    X(void, glGenTextures, (int, unsigned*))                                                                           \
    X(void, glTexImage2D, (unsigned, int, int, int, int, int, unsigned, unsigned, const void*))                        \
    X(void, glTexParameteri, (unsigned, unsigned, int))                                                                \
    X(void, glGetTexLevelParameteriv, (unsigned, int, unsigned, int*))                                                 \
    X(void, glGenFramebuffers, (int, unsigned*))                                                                       \
    X(void, glBindFramebuffer, (unsigned, unsigned))                                                                   \
    X(void, glFramebufferTexture2D, (unsigned, unsigned, unsigned, unsigned, int))                                     \
    X(unsigned, glCheckFramebufferStatus, (unsigned))                                                                  \
    X(void, glGetFramebufferAttachmentParameteriv, (unsigned, unsigned, unsigned, int*))                               \
    X(void, glGenBuffers, (int, unsigned*))                                                                            \
    X(void, glBindBuffer, (unsigned, unsigned))                                                                        \
    X(void, glBufferData, (unsigned, ptrdiff_t, const void*, unsigned))                                                \
    X(void*, glMapBufferRange, (unsigned, ptrdiff_t, ptrdiff_t, unsigned))                                             \
    X(unsigned char, glUnmapBuffer, (unsigned))                                                                        \
    X(void, glReadPixels, (int, int, int, int, unsigned, unsigned, void*))                                             \
    X(void, glDrawBuffer, (unsigned))                                                                                  \
    X(void, glClear, (unsigned))                                                                                       \
    X(void, glClearDepth, (double))                                                                                    \
    X(void, glReadBuffer, (unsigned))                                                                                  \
    X(void, glPixelStorei, (unsigned, int))                                                                            \
    X(void, glGenVertexArrays, (int, unsigned*))                                                                       \
    X(void, glBindVertexArray, (unsigned))                                                                             \
    X(void, glEnableVertexAttribArray, (unsigned))                                                                     \
    X(void, glVertexAttribPointer, (unsigned, int, unsigned, unsigned char, int, const void*))                         \
    X(void, glVertexAttribDivisor, (unsigned, unsigned))                                                               \
    X(void, glDrawElementsInstanced, (unsigned, int, unsigned, const void*, int))                                      \
    X(void, glDrawArrays, (unsigned, int, int))                                                                        \
    X(void, glPointSize, (float))                                                                                      \
    X(unsigned, glCreateProgram, ())                                                                                   \
    X(void, glUniform1f, (int, float))                                                                                 \
    X(void, glUniform1i, (int, int))                                                                                   \
    X(void, glUniform2f, (int, float, float))                                                                          \
    X(void, glPolygonOffset, (float, float))

constexpr unsigned T2D = 0x0DE1, TEX0 = 0x84C0, DRAW_FB = 0x8CA9, READ_FB = 0x8CA8, ARRAY = 0x8892, ELEMENTS = 0x8893, PACK = 0x88EB,
                   FLOAT = 0x1406, RGBA = 0x1908, COLOR0 = 0x8CE0, DEPTH_ATTACHMENT = 0x8D00, DEPTH_TEST = 0x0B71, BLEND = 0x0BE2,
                   CULL = 0x0B44, SCISSOR = 0x0C11, STENCIL = 0x0B90, SRGB = 0x8DB9, PROGRAM_POINT_SIZE = 0x8642, POLYGON_OFFSET = 0x8037;

// Where the game's solid-object pass draws, and the matrices it uses.
struct View {
    unsigned framebuffer = 0;
    float now[16]{}, previous[16]{}, next[16]{}; // world to screen
    int normal_output = 0, color_output = 1, velocity_output = -1;
    double offset[3]{}; // add to a map position to get the position the matrices expect
    double camera[3]{}; // map position of the eye
    float time = 0;
    float sun[3] = {0, -1, 0}; // the way sunlight travels
    float distance = 130;      // how far plants are drawn
    bool shadows = true, main = true;
    float bend_height = 4;     // plants up to this tall (meters) are pushed over by vehicles
    const std::vector<vehicles::Body>* bodies = nullptr;
    bool bend = true; // plants are pushed over by vehicles
};

inline const char* const kDrawVertex = R"GLSL(#version 330 core
layout(location = 0) in vec3 position;
layout(location = 1) in vec3 color;
layout(location = 2) in vec3 normal;
layout(location = 3) in vec4 place; // position, scale
layout(location = 4) in vec4 turn;  // cos, sin, phase, how much it sways
layout(location = 5) in vec4 paint; // color, 1 = plant
layout(location = 6) in vec4 pushed; // leaning over: direction times angle; not drawn between these two heights

uniform mat4 now;
uniform mat4 previous;
uniform mat4 next;
uniform float time;

out vec3 v_color;
out vec3 v_normal;
out float v_plant;
out float log_z;
out vec4 v_previous;
out vec4 v_next;
out vec3 v_cut; // height, and the two heights between which a vehicle hides it

// Slow waves that travel through the whole forest, stronger towards the tip
vec3 sway(vec3 base, float height, float t)
{
    float bend = clamp(height / 7.0, 0.0, 1.6);
    bend *= bend * turn.w;
    float wave = t * 0.8 + base.x * 0.11 + base.z * 0.08 + turn.z * 0.35;
    return vec3(sin(wave) + 0.35 * sin(wave * 2.3 + height * 0.7), -0.25 * abs(sin(wave)), 0.7 * cos(wave * 0.83) + 0.3 * sin(wave * 1.9 + height * 0.6)) * bend * 0.75;
}

// Bends the plant over near its foot, like something heavy is pushing it down
void lean(inout vec3 v, float height)
{
    float angle = length(pushed.xy);
    if(angle < 0.01) { return; }
    vec2 along = pushed.xy / angle;
    angle *= clamp(height / 1.2, 0.0, 1.0);
    float ahead = dot(v.xz, along);
    vec2 side = v.xz - along * ahead;
    v = vec3(side.x, v.y * cos(angle) - ahead * sin(angle), side.y) + vec3(along.x, 0.0, along.y) * (ahead * cos(angle) + v.y * sin(angle));
}

void main()
{
    vec3 p = position * place.w;
    p.xz = vec2(p.x * turn.x + p.z * turn.y, p.z * turn.x - p.x * turn.y);
    vec3 n = vec3(normal.x * turn.x + normal.z * turn.y, normal.y, normal.z * turn.x - normal.x * turn.y);

    float height = max(p.y, 0.0);
    float calm = 1.0 - clamp(length(pushed.xy) * 0.9, 0.0, 0.85);
    vec3 now_at = p + sway(place.xyz, height, time) * calm;
    lean(now_at, height);
    lean(n, height);
    vec3 world = place.xyz + now_at;
#ifdef SHADOW
    gl_Position = now * vec4(world, 1.0);
#else
    vec3 before_at = p + sway(place.xyz, height, time - 0.016) * calm;
    lean(before_at, height);
    vec3 before = place.xyz + before_at;

    v_color = color * paint.rgb;
    v_normal = n;
    v_plant = paint.w;
    v_cut = vec3(height, pushed.zw);
    v_previous = previous * vec4(before, 1.0);
    v_next = next * vec4(world, 1.0);
    gl_Position = now * vec4(world, 1.0);
    log_z = gl_Position.w * 0.01 + 1.0;
#endif
}
)GLSL";

inline const char* const kDrawFragment = R"GLSL(#version 330 core
in vec3 v_color;
in vec3 v_normal;
in float v_plant;
in float log_z;
in vec4 v_previous;
in vec4 v_next;
in vec3 v_cut;

out vec4 uw_normal_out;
out vec4 uw_color_out;
#ifdef VELOCITY
out vec2 uw_velocity_out;
#endif

void main()
{
    if(v_cut.x > v_cut.y && v_cut.x < v_cut.z) { discard; }

    gl_FragDepth = log2(log_z) / log2(20100.0 * 0.01 + 1.0); // the game's depth (depth_utils.glslh)

    vec3 n = normalize(v_normal);
    if(v_plant > 0.5)
    {
        // Leaves are thin: lit from both sides, and light shines through them
        if(!gl_FrontFacing) { n = -n; }
        n = normalize(n + vec3(0.0, 0.9, 0.0));
    }

    uw_normal_out = vec4(n, v_plant > 0.5 ? 0.8 : 1.0);
    uw_color_out = vec4(pow(max(v_color, vec3(0.0)), vec3(2.2)), 1.0);
#ifdef VELOCITY
    uw_velocity_out = (v_next.xy / v_next.w - v_previous.xy / v_previous.w) * 0.5;
#endif
}
)GLSL";

inline const char* const kMeasureVertex = R"GLSL(#version 330 core
layout(location = 0) in vec3 position;
uniform vec2 size;
flat out vec3 place;
void main()
{
    place = position;
    vec2 pixel = vec2(float(gl_VertexID % int(size.x)), float(gl_VertexID / int(size.x))) + 0.5;
    gl_Position = vec4(pixel / size * 2.0 - 1.0, 0.0, 1.0);
}
)GLSL";

// Walks down a vertical line and finds where it goes from in front of the picture to behind it.
inline const char* const kMeasureFragment = R"GLSL(#version 330 core
flat in vec3 place;
out vec4 result; // ground height, 1 = found (-1 = nothing there but sky), how flat the ground is, distance
uniform sampler2D scene_depth;
uniform sampler2D scene_normal;
uniform mat4 now;

// Meters between the picture and a point at this height: above 0 the point is in front. False: not on the screen.
bool look(float y, out float gap, out float away, out ivec2 pixel)
{
    vec4 clip = now * vec4(place.x, y, place.z, 1.0);
    away = clip.w;
    gap = 0.0;
    pixel = ivec2(0);
    if(clip.w < 0.4) { return false; }
    vec2 at = clip.xy / clip.w * 0.5 + 0.5;
    if(at.x < 0.005 || at.y < 0.005 || at.x > 0.995 || at.y > 0.995) { return false; }
    pixel = ivec2(at * vec2(textureSize(scene_depth, 0)));
    float depth = texelFetch(scene_depth, pixel, 0).r;
    gap = (exp2(depth * log2(20100.0 * 0.01 + 1.0)) - 1.0) / 0.01 - clip.w;
    return true;
}

void main()
{
    result = vec4(0.0);
    const float reach = 7.0;
    const int steps = 40;
    bool had = false;
    float last = 0.0;
    ivec2 pixel;
    float gap, away;

    for(int i = 0; i <= steps; ++i)
    {
        float y = place.y + reach - 2.0 * reach * float(i) / float(steps);
        if(!look(y, gap, away, pixel)) { had = false; continue; }
        if(had && gap <= 0.0)
        {
            float high = last, low = y;
            for(int k = 0; k < 8; ++k)
            {
                float middle = (high + low) * 0.5;
                look(middle, gap, away, pixel);
                if(gap > 0.0) { high = middle; } else { low = middle; }
            }
            // On real ground the gap closes smoothly; at the edge of something in the way it jumps
            look(high, gap, away, pixel);
            if(gap < 0.4 + away * 0.012)
            {
                result = vec4(high, 1.0, texelFetch(scene_normal, pixel, 0).y, away);
            }
            return;
        }
        had = gap > 0.0;
        last = y;
    }

    // Looking straight at where the ground should be, and the picture is empty: this scene has no ground
    if(look(place.y, gap, away, pixel) && gap > 5000.0) { result.y = -1.0; }
}
)GLSL";

class Renderer {
public:
    field::Field things;
    std::atomic<int> drawn{0}, waiting{0}; // for the log and the status line
    std::atomic<bool> no_ground{false};    // the workbench without "view world": the game draws no seafloor, so nothing grows

    // The rocks near the player as drawn in the last frame, for solid_rocks.h (any thread)
    void rocks(std::vector<solid::Rock>& out)
    {
        std::lock_guard hold(rocks_lock_);
        out = rocks_;
    }

    unsigned bound_framebuffer() const
    {
        int bound = 0;
        glGetIntegerv(0x8CA6, &bound);
        return unsigned(bound);
    }

    // use: the driver's own glUseProgram. folder: the game's rom/meshes/undersea_assets with a separator at the end.
    bool start(live_patch::Find find, const live_patch::GL& shaders, void(LP_CALL* use)(unsigned), const std::string& folder)
    {
        shaders_ = &shaders;
        use_ = use;
#define SC_LOAD(ret, name, args)                                                                                       \
    name = reinterpret_cast<ret(LP_CALL*) args>(find(#name));                                                          \
    if (!name) {                                                                                                       \
        shaders.log("missing graphics function %s", #name);                                                            \
        return false;                                                                                                  \
    }
        SC_FUNCTIONS(SC_LOAD)
#undef SC_LOAD
        Saved saved;
        save(saved);
        const bool ok = make(folder);
        restore(saved);
        return ok;
    }

    void draw(const View& view, uint32_t frame)
    {
        // The game's textures for this pass
        Saved saved;
        save(saved);
        glBindFramebuffer(DRAW_FB, view.framebuffer);
        const unsigned depth = attached(DEPTH_ATTACHMENT), normal = attached(COLOR0 + unsigned(view.normal_output));
        int width = 0, height = 0;
        if (depth && normal) {
            glActiveTexture(TEX0);
            glBindTexture(T2D, depth);
            glGetTexLevelParameteriv(T2D, 0, 0x1000, &width);
            glGetTexLevelParameteriv(T2D, 0, 0x1001, &height);
        }
        if (width > 0 && height > 0) {
            const bool main_view = view.main && width >= 640;
            collect(view, frame, main_view);
            glDisable(BLEND);
            glDisable(CULL);
            glDisable(SCISSOR);
            glDisable(STENCIL);
            glDisable(SRGB);
            glDisable(POLYGON_OFFSET);
            glColorMask(1, 1, 1, 1);
            if (main_view) {
                read_results(frame, view.bodies);
                measure(view, depth, normal, frame);
                shadow_on = view.shadows && cast(view);
            }
            draw_things(view, width, height);
        } else if (!complained_) {
            complained_ = true;
            shaders_->log("the solid-object pass has no readable depth (framebuffer %u): nothing drawn", view.framebuffer);
        }
        restore(saved);
    }

    // For the sun light shader
    bool shadow_on = false;
    float shadow_near[16]{}, shadow_far[16]{};
    void bind_shadow(unsigned unit)
    {
        int active = 0;
        glGetIntegerv(0x84E0, &active);
        glActiveTexture(TEX0 + unit);
        glBindTexture(T2D, shadow_texture_);
        glBindSampler(unit, 0);
        glActiveTexture(unsigned(active));
    }

private:
    bool complained_ = false;
    std::mutex rocks_lock_;
    std::vector<solid::Rock> rocks_, new_rocks_;
    float seen_ground_ = 0, seen_nothing_ = 0; // how often plants were found on their ground lately, or over nothing

#define SC_DECLARE(ret, name, args) ret(LP_CALL* name) args = nullptr;
    SC_FUNCTIONS(SC_DECLARE)
#undef SC_DECLARE
    const live_patch::GL* shaders_ = nullptr;
    void(LP_CALL* use_)(unsigned) = nullptr;

    struct Vertex { float position[3]; uint8_t color[4]; float normal[3]; };
    struct Instance { float place[4], turn[4], paint[4], pushed[4]; };
    struct Mesh { unsigned vao = 0; int indices = 0; };
    std::array<Mesh, field::model_count> meshes_{};
    using Lists = std::array<std::vector<Instance>, field::model_count>;
    Lists instances_, near_, far_; // seen by the camera, and for the two shadow maps
    static constexpr int kShadow = 2048;
    static constexpr float kNearReach = 28;
    unsigned shadow_texture_ = 0, shadow_framebuffer_ = 0, shadow_program_ = 0;
    int shadow_now_ = -1, shadow_time_ = -1;
    unsigned instance_buffer_ = 0;
    struct DrawProgram { unsigned id = 0; int now = -1, previous = -1, next = -1, time = -1; };
    std::unordered_map<int, DrawProgram> draw_programs_; // by output layout

    // Measuring: a small texture with one pixel per question, read back a few frames later so nothing has to wait
    static constexpr int kWide = 64, kHigh = 12, kSlots = 4;
    struct Question { field::Key cell; uint32_t index; double x, z; };
    struct Slot { unsigned buffer = 0; uint32_t frame = 0; double offset_y = 0; std::vector<Question> questions; };
    std::array<Slot, kSlots> slots_;
    std::vector<Question> questions_;
    std::vector<float> question_points_;
    unsigned measure_program_ = 0, measure_texture_ = 0, measure_framebuffer_ = 0, measure_vao_ = 0, measure_buffer_ = 0;
    int measure_now_ = -1, measure_size_ = -1;

    struct Saved {
        int program, vao, array, draw_fb, read_fb, viewport[4], active, texture[2], sampler[2], pack, depth_func, read_buffer, color_mask[4], depth_mask, alignment, row_length;
        float offset_factor, offset_units, clear_depth;
        unsigned char depth, blend, cull, scissor, stencil, srgb, point_size, offset;
    };
    void save(Saved& s)
    {
        glGetIntegerv(0x8B8D, &s.program);
        glGetIntegerv(0x85B5, &s.vao);
        glGetIntegerv(0x8894, &s.array);
        glGetIntegerv(0x8CA6, &s.draw_fb);
        glGetIntegerv(0x8CAA, &s.read_fb);
        glGetIntegerv(0x0BA2, s.viewport);
        glGetIntegerv(0x84E0, &s.active);
        for (unsigned i = 0; i < 2; ++i) {
            glActiveTexture(TEX0 + i);
            glGetIntegerv(0x8069, &s.texture[i]);
            glGetIntegerv(0x8919, &s.sampler[i]);
        }
        glGetIntegerv(0x88ED, &s.pack);
        glGetIntegerv(0x0B74, &s.depth_func);
        glGetIntegerv(0x0C23, s.color_mask);
        glGetIntegerv(0x0B72, &s.depth_mask);
        glGetIntegerv(0x0D05, &s.alignment);
        glGetIntegerv(0x0D02, &s.row_length);
        s.depth = glIsEnabled(DEPTH_TEST);
        s.blend = glIsEnabled(BLEND);
        s.cull = glIsEnabled(CULL);
        s.scissor = glIsEnabled(SCISSOR);
        s.stencil = glIsEnabled(STENCIL);
        s.srgb = glIsEnabled(SRGB);
        s.point_size = glIsEnabled(PROGRAM_POINT_SIZE);
        s.offset = glIsEnabled(POLYGON_OFFSET);
        glGetFloatv(0x8038, &s.offset_factor);
        glGetFloatv(0x2A00, &s.offset_units);
        glGetFloatv(0x0B73, &s.clear_depth);
    }
    void set(unsigned what, unsigned char on) { on ? glEnable(what) : glDisable(what); }
    void restore(const Saved& s)
    {
        use_(unsigned(s.program));
        glBindVertexArray(unsigned(s.vao));
        glBindBuffer(ARRAY, unsigned(s.array));
        glBindBuffer(PACK, unsigned(s.pack));
        glBindFramebuffer(DRAW_FB, unsigned(s.draw_fb));
        glBindFramebuffer(READ_FB, unsigned(s.read_fb));
        glViewport(s.viewport[0], s.viewport[1], s.viewport[2], s.viewport[3]);
        for (unsigned i = 0; i < 2; ++i) {
            glActiveTexture(TEX0 + i);
            glBindTexture(T2D, unsigned(s.texture[i]));
            glBindSampler(i, unsigned(s.sampler[i]));
        }
        glActiveTexture(unsigned(s.active));
        glDepthFunc(unsigned(s.depth_func));
        glDepthMask(s.depth_mask != 0);
        glColorMask(s.color_mask[0] != 0, s.color_mask[1] != 0, s.color_mask[2] != 0, s.color_mask[3] != 0);
        glPixelStorei(0x0D05, s.alignment);
        glPixelStorei(0x0D02, s.row_length);
        set(DEPTH_TEST, s.depth);
        set(BLEND, s.blend);
        set(CULL, s.cull);
        set(SCISSOR, s.scissor);
        set(STENCIL, s.stencil);
        set(SRGB, s.srgb);
        set(PROGRAM_POINT_SIZE, s.point_size);
        set(POLYGON_OFFSET, s.offset);
        glPolygonOffset(s.offset_factor, s.offset_units);
        glClearDepth(s.clear_depth);
    }

    unsigned attached(unsigned attachment) // the texture there, or 0
    {
        int type = 0, name = 0;
        glGetFramebufferAttachmentParameteriv(DRAW_FB, attachment, 0x8CD0, &type);
        if (type != 0x1702) return 0;
        glGetFramebufferAttachmentParameteriv(DRAW_FB, attachment, 0x8CD1, &name);
        return unsigned(name);
    }

    unsigned link(const std::string& vertex, const std::string& fragment, const View* outputs)
    {
        const unsigned v = live_patch::compile(*shaders_, live_patch::kVertex, vertex);
        const unsigned f = v ? live_patch::compile(*shaders_, live_patch::kFragment, fragment) : 0;
        if (!f) return 0;
        const unsigned program = glCreateProgram();
        shaders_->glAttachShader(program, v);
        shaders_->glAttachShader(program, f);
        if (outputs) {
            shaders_->glBindFragDataLocation(program, unsigned(outputs->normal_output), "uw_normal_out");
            shaders_->glBindFragDataLocation(program, unsigned(outputs->color_output), "uw_color_out");
            if (outputs->velocity_output >= 0) shaders_->glBindFragDataLocation(program, unsigned(outputs->velocity_output), "uw_velocity_out");
        }
        shaders_->glLinkProgram(program);
        shaders_->glDeleteShader(v);
        shaders_->glDeleteShader(f);
        int ok = 0;
        shaders_->glGetProgramiv(program, live_patch::kLinked, &ok);
        if (!ok) shaders_->log("a scenery shader didn't link");
        return ok ? program : 0;
    }

    // The game's .mesh files: a small header, vertices of 28 bytes, then 16-bit indices.
    bool load(const std::string& path, float brightness, Mesh& mesh)
    {
        std::ifstream file(path, std::ios::binary);
        std::vector<char> bytes((std::istreambuf_iterator<char>(file)), {});
        const auto read16 = [&](size_t at) { uint16_t v; std::memcpy(&v, bytes.data() + at, 2); return v; };
        if (bytes.size() < 18 || std::memcmp(bytes.data(), "mesh", 4) != 0) return false;
        const size_t vertices = read16(8), end = 14 + vertices * sizeof(Vertex);
        static_assert(sizeof(Vertex) == 28);
        if (vertices == 0 || bytes.size() < end + 4) return false;
        uint32_t count = 0;
        std::memcpy(&count, bytes.data() + end, 4);
        if (count == 0 || count % 3 != 0 || count > 1000000 || bytes.size() < end + 4 + size_t(count) * 2) return false;
        for (size_t i = 0; i < count; ++i) if (read16(end + 4 + i * 2) >= vertices) return false;

        std::vector<Vertex> data(vertices);
        std::memcpy(data.data(), bytes.data() + 14, vertices * sizeof(Vertex));
        for (Vertex& v : data) // the models' own colors are very dark
            for (int c = 0; c < 3; ++c) v.color[c] = uint8_t(std::min(255.0f, std::pow(v.color[c] / 255.0f, 1.0f / brightness) * 255.0f));

        unsigned buffers[2]{};
        glGenVertexArrays(1, &mesh.vao);
        glGenBuffers(2, buffers);
        glBindVertexArray(mesh.vao);
        glBindBuffer(ARRAY, buffers[0]);
        glBufferData(ARRAY, ptrdiff_t(vertices * sizeof(Vertex)), data.data(), 0x88E4);
        glBindBuffer(ELEMENTS, buffers[1]);
        glBufferData(ELEMENTS, ptrdiff_t(count) * 2, bytes.data() + end + 4, 0x88E4);
        const auto at = [](size_t offset) { return reinterpret_cast<const void*>(offset); };
        glVertexAttribPointer(0, 3, FLOAT, 0, sizeof(Vertex), at(0));
        glVertexAttribPointer(1, 3, 0x1401, 1, sizeof(Vertex), at(12));
        glVertexAttribPointer(2, 3, FLOAT, 0, sizeof(Vertex), at(16));
        for (unsigned a = 0; a < 7; ++a) glEnableVertexAttribArray(a);
        for (unsigned a = 3; a < 7; ++a) glVertexAttribDivisor(a, 1);
        mesh.indices = int(count);
        return true;
    }

    bool make(const std::string& folder)
    {
        glGenBuffers(1, &instance_buffer_);
        int loaded = 0;
        for (int m = 0; m < field::model_count; ++m) {
            const auto& info = field::kModels[m];
            if (load(folder + info.file + ".mesh", info.plant ? 1.75f : 1.45f, meshes_[size_t(m)])) ++loaded;
            else shaders_->log("couldn't read the model %s", info.file);
        }
        shaders_->log("%d of %d plant and rock models loaded", loaded, int(field::model_count));
        if (!loaded) return false;

        measure_program_ = link(kMeasureVertex, kMeasureFragment, nullptr);
        if (!measure_program_) return false;
        measure_now_ = shaders_->glGetUniformLocation(measure_program_, "now");
        measure_size_ = shaders_->glGetUniformLocation(measure_program_, "size");
        use_(measure_program_);
        glUniform1i(shaders_->glGetUniformLocation(measure_program_, "scene_depth"), 0);
        glUniform1i(shaders_->glGetUniformLocation(measure_program_, "scene_normal"), 1);

        glActiveTexture(TEX0);
        glGenTextures(1, &measure_texture_);
        glBindTexture(T2D, measure_texture_);
        glTexImage2D(T2D, 0, 0x8814, kWide, kHigh, 0, RGBA, FLOAT, nullptr);
        glTexParameteri(T2D, 0x2801, 0x2600);
        glTexParameteri(T2D, 0x2800, 0x2600);
        glGenFramebuffers(1, &measure_framebuffer_);
        glBindFramebuffer(DRAW_FB, measure_framebuffer_);
        glFramebufferTexture2D(DRAW_FB, COLOR0, T2D, measure_texture_, 0);
        if (glCheckFramebufferStatus(DRAW_FB) != 0x8CD5) return false;
        glGenVertexArrays(1, &measure_vao_);
        glGenBuffers(1, &measure_buffer_);
        glBindVertexArray(measure_vao_);
        glBindBuffer(ARRAY, measure_buffer_);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, FLOAT, 0, 12, nullptr);
        std::string vertex = kDrawVertex;
        vertex.insert(vertex.find('\n') + 1, "#define SHADOW\n");
        shadow_program_ = link(vertex, "#version 330 core\nvoid main() {}\n", nullptr);
        if (!shadow_program_) return false;
        shadow_now_ = shaders_->glGetUniformLocation(shadow_program_, "now");
        shadow_time_ = shaders_->glGetUniformLocation(shadow_program_, "time");
        glGenTextures(1, &shadow_texture_);
        glBindTexture(T2D, shadow_texture_);
        glTexImage2D(T2D, 0, 0x81A6, kShadow * 2, kShadow, 0, 0x1902, FLOAT, nullptr);
        glTexParameteri(T2D, 0x2801, 0x2601);
        glTexParameteri(T2D, 0x2800, 0x2601);
        glTexParameteri(T2D, 0x2802, 0x812F);
        glTexParameteri(T2D, 0x2803, 0x812F);
        glTexParameteri(T2D, 0x884C, 0x884E); // compare
        glTexParameteri(T2D, 0x884D, 0x0203);
        glGenFramebuffers(1, &shadow_framebuffer_);
        glBindFramebuffer(DRAW_FB, shadow_framebuffer_);
        glFramebufferTexture2D(DRAW_FB, DEPTH_ATTACHMENT, T2D, shadow_texture_, 0);
        glDrawBuffer(0);
        if (glCheckFramebufferStatus(DRAW_FB) != 0x8CD5) return false;
        for (Slot& slot : slots_) {
            glGenBuffers(1, &slot.buffer);
            glBindBuffer(PACK, slot.buffer);
            glBufferData(PACK, kWide * kHigh * 16, nullptr, 0x88E1);
        }
        return true;
    }

    // Goes through everything nearby: what to draw, what casts shadows, what is pushed over, and whose ground to measure.
    void collect(const View& view, uint32_t frame, bool main_view)
    {
        for (auto* lists : {&instances_, &near_, &far_}) for (auto& list : *lists) list.clear();
        questions_.clear();
        question_points_.clear();
        int shown = 0, hidden = 0;

        const float passed = main_view ? std::clamp(view.time - last_time_, 0.0f, 0.1f) : 0.0f;
        if (main_view) last_time_ = view.time;
        const float push = 1 - std::exp(-passed * 7), rise = 1 - std::exp(-passed * 1.3f);

        const bool empty = no_ground;
        const auto low_plant = [&](const field::Thing& t) { return t.scale * field::kModels[t.model].height <= view.bend_height; };
        new_rocks_.clear();
        std::unique_lock hold(things.lock);
        for (auto& [key, cell] : things.cells) {
            for (size_t i = 0; i < cell.size(); ++i) {
                field::Thing& t = cell[i];
                const double dx = t.x - view.camera[0], dz = t.z - view.camera[2];
                const float away = float(std::sqrt(dx * dx + dz * dz));
                if (away > view.distance) {
                    if (main_view) t.grow = 0;
                    continue;
                }
                const auto& info = field::kModels[t.model];
                const float x = float(t.x + view.offset[0]), z = float(t.z + view.offset[2]);
                const float ground = t.measured ? t.ground : t.guess;
                const float y = float(ground + view.offset[1]);
                const bool in_front = view.now[3] * x + view.now[7] * y + view.now[11] * z + view.now[15] > -20;

                if (main_view && in_front && frame >= t.next_measure && questions_.size() < size_t(kWide * kHigh)) {
                    questions_.push_back({key, uint32_t(i), t.x, t.z});
                    question_points_.insert(question_points_.end(), {x, y, z});
                    t.next_measure = frame + (!t.measured ? 12 : empty ? 15 : away < 50 ? 60 : 200) + uint32_t(i % 7);
                }
                if (!t.measured) { hidden += in_front; continue; }
                if (t.too_steep) continue;
                if (main_view && field::is_rock(t.model) && t.grow > 0.99f) new_rocks_.push_back({t.x, double(ground - t.sink), t.z, t.scale, t.yaw, t.model});

                const float size = t.scale * t.grow * std::clamp((view.distance - away) / 15.0f, 0.0f, 1.0f);
                if (main_view) {
                    t.grow = std::min(1.0f, t.grow + 0.03f);
                    // Only plants up to the chosen height are pushed over
                    static const std::vector<vehicles::Body> nobody; // lets a plant stand up again when bending is turned off
                    const bool pushed = view.bend && view.bodies && low_plant(t), leaning = t.lean[0] != 0 || t.lean[1] != 0;
                    if (info.plant && ((pushed && away < 80) || leaning)) bend(t, pushed ? *view.bodies : nobody, size * info.height, push, rise);
                }
                if (size <= 0.01f || empty) continue;
                float cut[2] = {0, 0};
                if (info.plant && view.bodies && away < 80 && !low_plant(t) && !vehicles::cut_for(*view.bodies, t.x, ground - t.sink, t.z, size * info.height, cut)) cut[0] = cut[1] = 0;
                const Instance instance{{x, y - t.sink * t.grow, z, size},
                                        {std::cos(t.yaw), std::sin(t.yaw), t.phase, info.plant ? 1.0f : 0.0f},
                                        {t.tint[0], t.tint[1], t.tint[2], info.plant ? 1.0f : 0.0f},
                                        {t.lean[0], t.lean[1], cut[0], cut[1]}};
                if (in_front) {
                    instances_[t.model].push_back(instance);
                    ++shown;
                }
                if (main_view && view.shadows) {
                    if (away < kNearReach * 1.9f) near_[t.model].push_back(instance);
                    if (size * info.height > 0.9f) far_[t.model].push_back(instance); // small shadows don't show from afar
                }
            }
        }
        hold.unlock();
        if (main_view) {
            drawn = shown;
            waiting = hidden;
            std::lock_guard rocks_hold(rocks_lock_);
            rocks_.swap(new_rocks_);
        }
    }

    float last_time_ = 0;
    static void bend(field::Thing& t, const std::vector<vehicles::Body>& bodies, float height, float push, float rise)
    {
        float target[2]{}, direction[2]{};
        const float angle = height > 0.1f ? vehicles::lean_for(bodies, t.x, t.ground, t.z, height, direction) : 0.0f;
        const float now = std::sqrt(t.lean[0] * t.lean[0] + t.lean[1] * t.lean[1]);
        if (angle > 0) {
            if (now > 0.25f) { // already lying over: mostly keep the direction, so it drags along instead of flipping
                float mx = t.lean[0] / now * 3 + direction[0], mz = t.lean[1] / now * 3 + direction[1];
                const float length = std::max(std::sqrt(mx * mx + mz * mz), 0.001f);
                direction[0] = mx / length;
                direction[1] = mz / length;
            }
            target[0] = direction[0] * angle;
            target[1] = direction[1] * angle;
        } else if (now < 0.002f) {
            t.lean[0] = t.lean[1] = 0;
            return;
        }
        const float speed = angle > now * 0.98f ? push : rise;
        for (int i = 0; i < 2; ++i) t.lean[i] += (target[i] - t.lean[i]) * speed;
    }

    // The sun's view of the plants, as two square maps around the camera. False: nothing to cast.
    bool cast(const View& view)
    {
        double s[3] = {view.sun[0], view.sun[1], view.sun[2]};
        const double length = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
        if (!(length > 0.5) || s[1] / length > -0.08) return false; // the sun is down
        for (double& v : s) v /= length;
        double right[3] = {-s[2], 0, s[0]};
        double w = std::sqrt(right[0] * right[0] + right[2] * right[2]);
        if (w < 1e-3) { right[0] = 1; right[2] = 0; w = 1; }
        right[0] /= w;
        right[2] /= w;
        const double up[3] = {right[1] * s[2] - right[2] * s[1], right[2] * s[0] - right[0] * s[2], right[0] * s[1] - right[1] * s[0]};

        glBindFramebuffer(DRAW_FB, shadow_framebuffer_);
        glViewport(0, 0, kShadow * 2, kShadow);
        glEnable(DEPTH_TEST);
        glDepthMask(1);
        glDepthFunc(0x0201);
        glClearDepth(1);
        glClear(0x0100);
        glEnable(POLYGON_OFFSET);
        glPolygonOffset(1.5f, 3.0f);
        use_(shadow_program_);
        glUniform1f(shadow_time_, view.time);
        for (int which = 0; which < 2; ++which) {
            const double reach = which ? std::min(view.distance, 130.0f) : kNearReach, deep = reach + 45, texel = reach * 2 / kShadow;
            // Move in whole pixels on the map, or the edges shimmer when the camera moves
            const auto along = [&](const double* axis) { return axis[0] * view.camera[0] + axis[1] * view.camera[1] + axis[2] * view.camera[2]; };
            const double u = std::floor(along(right) / texel) * texel, v = std::floor(along(up) / texel) * texel, d = along(s);
            float* m = which ? shadow_far : shadow_near;
            const double* axes[3] = {right, up, s};
            const double middle[3] = {u, v, d}, size[3] = {reach, reach, deep};
            for (int row = 0; row < 3; ++row) {
                double shift = middle[row];
                for (int k = 0; k < 3; ++k) {
                    m[k * 4 + row] = float(axes[row][k] / size[row]);
                    shift += axes[row][k] * view.offset[k];
                }
                m[12 + row] = float(-shift / size[row]);
            }
            m[3] = m[7] = m[11] = 0;
            m[15] = 1;
            glViewport(which * kShadow, 0, kShadow, kShadow);
            shaders_->glUniformMatrix4fv(shadow_now_, 1, 0, m);
            draw_lists(which ? far_ : near_);
        }
        glDisable(POLYGON_OFFSET);
        return true;
    }

    void draw_lists(const Lists& lists)
    {
        for (size_t m = 0; m < lists.size(); ++m) {
            const auto& list = lists[m];
            if (list.empty() || !meshes_[m].vao) continue;
            glBindVertexArray(meshes_[m].vao);
            glBindBuffer(ARRAY, instance_buffer_);
            glBufferData(ARRAY, ptrdiff_t(list.size() * sizeof(Instance)), list.data(), 0x88E0);
            for (unsigned a = 0; a < 4; ++a)
                glVertexAttribPointer(3 + a, 4, FLOAT, 0, sizeof(Instance), reinterpret_cast<const void*>(size_t(a) * 16));
            glDrawElementsInstanced(4, meshes_[m].indices, 0x1403, nullptr, int(list.size()));
        }
    }

    void measure(const View& view, unsigned depth, unsigned normal, uint32_t frame)
    {
        if (questions_.empty()) return;
        Slot& slot = slots_[frame % kSlots];
        if (!slot.questions.empty()) return; // still being read
        glBindFramebuffer(DRAW_FB, measure_framebuffer_);
        glViewport(0, 0, kWide, kHigh);
        glDisable(DEPTH_TEST);
        glDisable(PROGRAM_POINT_SIZE);
        glPointSize(1);
        use_(measure_program_);
        shaders_->glUniformMatrix4fv(measure_now_, 1, 0, view.now);
        glUniform2f(measure_size_, float(kWide), float(kHigh));
        glActiveTexture(TEX0);
        glBindTexture(T2D, depth);
        glBindSampler(0, 0);
        glActiveTexture(TEX0 + 1);
        glBindTexture(T2D, normal);
        glBindSampler(1, 0);
        glBindVertexArray(measure_vao_);
        glBindBuffer(ARRAY, measure_buffer_);
        glBufferData(ARRAY, ptrdiff_t(question_points_.size() * 4), question_points_.data(), 0x88E0);
        glDrawArrays(0, 0, int(questions_.size()));

        glBindFramebuffer(READ_FB, measure_framebuffer_);
        glReadBuffer(COLOR0);
        glBindBuffer(PACK, slot.buffer);
        glPixelStorei(0x0D05, 4);
        glPixelStorei(0x0D02, 0);
        glReadPixels(0, 0, kWide, kHigh, RGBA, FLOAT, nullptr);
        slot.questions = questions_;
        slot.frame = frame;
        slot.offset_y = view.offset[1];
    }

    void read_results(uint32_t frame, const std::vector<vehicles::Body>* bodies)
    {
        for (Slot& slot : slots_) {
            if (slot.questions.empty() || frame - slot.frame < 3) continue;
            glBindBuffer(PACK, slot.buffer);
            const auto* answers = static_cast<const float*>(glMapBufferRange(PACK, 0, kWide * kHigh * 16, 1));
            if (answers) {
                seen_ground_ *= 0.95f;
                seen_nothing_ *= 0.95f;
                std::lock_guard hold(things.lock);
                for (size_t q = 0; q < slot.questions.size(); ++q) {
                    const float* a = answers + q * 4;
                    if (a[1] < -0.5f) seen_nothing_ += 1;
                    if (a[1] < 0.5f || !std::isfinite(a[0])) continue;
                    const Question& question = slot.questions[q];
                    const auto cell = things.cells.find(question.cell);
                    if (cell == things.cells.end() || question.index >= cell->second.size()) continue;
                    field::Thing& t = cell->second[question.index];
                    if (t.x != question.x || t.z != question.z) continue;
                    const float ground = float(a[0] - slot.offset_y);
                    if (bodies && vehicles::on_vehicle(*bodies, t.x, ground, t.z)) continue; // a hull, not the ground
                    const float same = 0.25f + a[3] * 0.006f; // far away a pixel covers more ground
                    if (t.measured && std::abs(ground - t.ground) < same) {
                        t.votes = 0; // still right
                        seen_ground_ += 1;
                        continue;
                    }
                    if (t.votes == 0 || std::abs(ground - t.pending) >= same) {
                        t.pending = ground;
                        t.votes = 0;
                    }
                    ++t.votes;
                    t.next_measure = frame + (t.measured ? 60 : 10);
                    // Two looks to start. After that it takes six in a row, so a passing hull can't move or hide a plant
                    if (t.votes < (t.measured ? 6 : 2)) continue;
                    if (!t.measured) t.too_steep = a[2] < 0.6f;
                    t.ground = ground;
                    // Now the real depth is known: small enough to stay under water, or not there at all
                    const float fits = field::fitting_scale(t.model, t.full, ground);
                    if (ground > -3.0f || fits < t.full * 0.3f) t.too_steep = true;
                    else {
                        t.sink *= fits / t.scale;
                        t.scale = fits;
                    }
                    if (!t.measured) seen_ground_ += 1;
                    t.measured = true;
                    t.votes = 0;
                }
                glUnmapBuffer(PACK);
                if (!no_ground && seen_nothing_ > 5 && seen_nothing_ > 3 * seen_ground_) no_ground = true;
                else if (no_ground && seen_ground_ > 2 && seen_ground_ > seen_nothing_) no_ground = false;
            }
            slot.questions.clear();
        }
    }

    void draw_things(const View& view, int width, int height)
    {
        const int layout = view.normal_output * 100 + view.color_output * 10 + view.velocity_output;
        auto [found, fresh] = draw_programs_.try_emplace(layout);
        DrawProgram& p = found->second;
        if (fresh) {
            std::string fragment = kDrawFragment;
            if (view.velocity_output >= 0) fragment.insert(fragment.find('\n') + 1, "#define VELOCITY\n");
            p.id = link(kDrawVertex, fragment, &view);
            p.now = shaders_->glGetUniformLocation(p.id, "now");
            p.previous = shaders_->glGetUniformLocation(p.id, "previous");
            p.next = shaders_->glGetUniformLocation(p.id, "next");
            p.time = shaders_->glGetUniformLocation(p.id, "time");
        }
        if (!p.id) return;

        glBindFramebuffer(DRAW_FB, view.framebuffer);
        glViewport(0, 0, width, height);
        glEnable(DEPTH_TEST);
        glDepthFunc(0x0201); // nearer wins
        glDepthMask(1);
        use_(p.id);
        shaders_->glUniformMatrix4fv(p.now, 1, 0, view.now);
        if (p.previous >= 0) shaders_->glUniformMatrix4fv(p.previous, 1, 0, view.previous);
        if (p.next >= 0) shaders_->glUniformMatrix4fv(p.next, 1, 0, view.next);
        glUniform1f(p.time, view.time);
        // Don't keep the game's textures bound while drawing into them
        for (unsigned i = 0; i < 2; ++i) {
            glActiveTexture(TEX0 + i);
            glBindTexture(T2D, 0);
        }
        draw_lists(instances_);
    }
};

} // namespace scenery
