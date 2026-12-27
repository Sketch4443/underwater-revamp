// The underwater look, as edits to the text of the game's own shaders. Nothing here touches the game's files: main.cpp
// reads a shader back from the graphics driver, passes it through patch_water(), and gives the driver the result.
// Each edit looks for an exact line of the game's shader. If a game update changes that line, patch_water() returns an
// empty string and the shader is left as the game made it.
#pragma once
#include <string>

namespace water {

// Added to every shader that knows about water fog.
inline const char* const kCommon = R"GLSL(
uniform vec3 uw_color;  // color of open water, already adjusted for the game's brightness and the time of day
uniform vec4 uw_look;   // clarity, depth darkness, ripple strength, ripple size
uniform vec4 uw_light;  // ray strength, ray distance, sky visibility, time in seconds
uniform float uw_below; // 1 when the eye is below sea level, also when it is dry inside a submarine
uniform vec4 uw_above;  // seen from above the water: fog density, how much blue is mixed in, haze, daylight

uniform vec4 uw_shallow; // color of shallow water; how deep it is here, 0 = shallow look, 1 = deep look
uniform float uw_tint;   // how much of the shallow color is used; 0 = the same color everywhere
uniform vec4 uw_zones;  // shallow look down to, deep look from (meters), strength, fog density in shallow water

// The same for this pixel, where the shader works it out from the seafloor map
float uw_deep = -1.0;
float uw_deepness() { return uw_deep < 0.0 ? uw_shallow.w : uw_deep; }

// The game's own fog density counts below the surface; above it, the settings
#define underwater_fog_density mix(mix(uw_zones.w, uw_above.x, uw_deepness()), 0.035, uw_below)

vec3 uw_base(vec3 game_color) { return uw_color.g > 0.0 ? uw_color : game_color; }

// How much of each color is left after this many meters of water. Red goes first, like in real water.
vec3 uw_transmittance(float meters)
{
    return exp(-max(meters, 0.0) * vec3(0.040, 0.019, 0.016) / max(uw_look.x, 0.05));
}

// How much daylight is left this many meters below the surface.
vec3 uw_daylight(float meters_down)
{
    return exp(-max(meters_down, 0.0) * vec3(0.012, 0.0055, 0.0035) * uw_look.y);
}

// Open water: brighter looking up, darker looking down, darker the deeper you are.
vec3 uw_view_color(vec3 base, float eye_y, float camera_depth)
{
    float up = clamp(eye_y * 0.5 + 0.5, 0.0, 1.0);
    return base * uw_daylight(camera_depth) * mix(0.55, 1.45, up * up * (3.0 - 2.0 * up));
}

// Light ripples, 0 to 1: bright thin lines.
float uw_ripple(vec2 p, float t)
{
    p /= max(uw_look.w, 0.05);
    vec2 q = p + 0.9 * vec2(sin(p.y * 0.83 + t * 0.61), sin(p.x * 0.71 - t * 0.53));
    q += 0.45 * vec2(sin(q.y * 1.93 - t * 0.87), sin(q.x * 2.17 + t * 0.79));
    float a = abs(sin(q.x * 0.97 + q.y * 0.42 + t * 0.31));
    float b = abs(sin(q.y * 1.09 - q.x * 0.57 - t * 0.37));
    float c = abs(sin((q.x + q.y) * 0.63 + 1.7 + t * 0.23));
    float line = 1.0 - min(a, min(b, c));
    line *= line;
    line *= line;
    float patches = 0.6 + 0.4 * sin(p.x * 0.37 + t * 0.19) * sin(p.y * 0.31 - t * 0.17);
    return line * (0.35 + 0.65 * line) * patches;
}

// Where the sunlight reaching this underwater point came in through the surface.
vec2 uw_sun_entry(vec3 p, vec3 sun)
{
    return p.xz - sun.xz * (p.y / min(sun.y, -0.3));
}

// The light shafts have the same moving shape as the ripples on the seafloor, a bit larger.
float uw_beam(vec2 p, float t)
{
    float line = uw_ripple(p * 0.42, t);
    return line * line * 1.4;
}
)GLSL";

// The ray marcher. SHADOW is a piece of code: the sun light shader can check for ships in the way, the ocean can't.
inline std::string ray_function(const char* shadow)
{
    return std::string(R"GLSL(
// Where in each step to look: a pattern that looks much smoother than plain noise.
float uw_jitter(vec2 shift)
{
    return fract(52.9829189 * fract(dot(gl_FragCoord.xy + floor(fract(shift) * 64.0), vec2(0.06711056, 0.00583715))));
}

// Light added by the rays between the eye and ray_length meters away. camera: position in the world, surface at y = 0.
vec3 uw_rays(vec3 camera, vec3 eye, float ray_length, vec3 sun, vec3 base, float jitter)
{
    if(uw_light.x <= 0.0) { return vec3(0.0); }

    const int steps = 40;
    float step_size = min(ray_length, uw_light.y) / float(steps);
    float t = step_size * jitter;
    vec3 sum = vec3(0.0);

    for(int i = 0; i < steps; ++i)
    {
        vec3 p = camera + eye * t;

        if(p.y < 0.0)
        {
            float beam = uw_beam(uw_sun_entry(p, sun), uw_light.w);
            if(beam > 0.004)
            {
                )GLSL") + shadow + R"GLSL(
                sum += beam * (1.0 - exp(p.y * 0.6)) * exp(p.y * 0.022) * uw_transmittance(t * 0.7);
            }
        }

        t += step_size;
    }

    float toward_sun = max(dot(eye, -sun), 0.0);
    float glow = 0.65 + 1.5 * toward_sun * toward_sun * toward_sun * toward_sun;
    vec3 tint = mix(base, vec3(dot(base, vec3(0.3, 0.5, 0.2))), 0.35);

    return tint * sum * step_size * 0.115 * glow * uw_light.x;
}

)GLSL";
}

inline bool replace_all(std::string& s, const std::string& from, const std::string& to, int expected)
{
    int n = 0;
    for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += from.size()) ++n;
    if (n != expected) return false;
    for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
    return true;
}
inline bool has(const std::string& s, const char* text) { return s.find(text) != std::string::npos; }

enum class Kind { none, sun_light, ocean, other, old_files, foam };

// "const float underwater_fog_density = 0.035;", with any number: other mods change it
inline std::string density_line(const std::string& s)
{
    const std::string start = "const float underwater_fog_density = ";
    const size_t at = s.find(start), end = at == std::string::npos ? at : s.find(";\n", at);
    if (end == std::string::npos || end - at > start.size() + 12) return {};
    return s.substr(at, end - at + 2);
}

inline Kind kind_of(const std::string& f)
{
    if (has(f, "UNDERWATER REVAMP: SETTINGS")) return Kind::old_files; // the hand-installed v0.1 shader files
    if (has(f, "float sample_foam_factor()") && has(f, "const float threshold_offset = 0.4;")) return Kind::foam;
    if (density_line(f).empty()) return Kind::none;
    if (has(f, "sky_color_down")) return Kind::none; // glass: left to the game and to the Glass Reflections mod
    if (has(f, "uniform sampler2DShadow texture_shadow_main_light0;") && has(f, "uniform float sun_light_intensity_global;")) return Kind::sun_light;
    if (has(f, "uniform sampler2D texture_wave_height_scale;") && has(f, "refracted_color")) return Kind::ocean;
    if (has(f, "atmosphere_radius_inner_outer")) return Kind::none;
    return Kind::other;
}

inline bool patch_common(std::string& f)
{
    const std::string constant = density_line(f);
    if (constant.empty() || !replace_all(f, constant, kCommon, 1)) return false;
    // Underwater, the game treats everything as 50 m further away than it is.
    if (!replace_all(f, "        float water_distance = min(distance_to_fragment, distance_to_water) + water_fog_offset;\n",
                     "        float water_distance = min(distance_to_fragment, distance_to_water);\n", 2)) return false;
    const std::string factor = "        float water_depth_factor = 1.0 / exp(water_distance * underwater_fog_density * 0.5);\n"
                               "        water_depth_factor += random_value;\n"
                               "        water_depth_factor = clamp(water_depth_factor, 0.0, 1.0);\n";
    if (!replace_all(f, factor, "        float water_depth_factor = clamp(uw_transmittance(water_distance).g + random_value, 0.0, 1.0);\n", 2)) return false;
    // Dry, looking out of a window below sea level: the same clear water as when swimming
    if (!replace_all(f, "            water_distance += water_fog_offset;\n", "            water_distance += water_fog_offset * (1.0 - uw_below) * uw_deepness();\n", 2)) return false;
    if (!replace_all(f, "        float water_depth_factor = 1.0 / exp(water_distance * underwater_fog_density);\n",
                     "        float water_depth_factor = mix(1.0 / exp(water_distance * underwater_fog_density), uw_transmittance(water_distance).g, uw_below);\n", 2)) return false;
    if (!replace_all(f, "        return mix(fog_color, mix(water_fog_color, surface_color, water_depth_factor), depth_factor);\n",
                     "        return mix(fog_color, mix(mix(water_fog_color, uw_base(water_fog_color), uw_below), surface_color, water_depth_factor), depth_factor);\n", 1)) return false;
    return replace_all(f, "        return mix(water_fog_color, mix(fog_color, surface_color, depth_factor), water_depth_factor);\n",
                       "        return mix(uw_base(water_fog_color), mix(fog_color, surface_color, depth_factor), clamp(uw_transmittance(water_distance) + random_value, 0.0, 1.0));\n", 1);
}

inline bool patch_sun_light(std::string& f)
{
    // First of all: how deep the water is where this pixel is
    if (!replace_all(f, "    vec3 surface_color = vec3(0);\n", "    vec3 surface_color = vec3(0);\n    uw_deep = uw_deepness_at(position.xz - graphics_offset.xz, camera_position.xz - graphics_offset.xz);\n", 1)) return false;
    const std::string helpers = std::string(R"GLSL(
// One quick shadow lookup, so ships and cliffs block the light rays
float uw_ray_shadow(vec3 position, float view_depth)
{
    int index = 3;
    if(view_depth < far_distances.x) { index = 0; }
    else if(view_depth < far_distances.y) { index = 1; }
    else if(view_depth < far_distances.z) { index = 2; }
    else if(view_depth >= far_distances.w) { return 1.0; }

    vec4 coord = mat_world_to_shadow[index] * vec4(position, 1.0);
    coord = coord * 0.5 + 0.5;
    coord.xy = coord.xy * 0.5 + vec2(float(index % 2) * 0.5, index < 2 ? 0.0 : 0.5);

    return texture2DCompare(texture_shadow_main_light0, coord.xy, max(coord.z - 0.0002, 0.0));
}

// Meters of water above the ground around the player (seafloor.h)
uniform sampler2D uw_floor_near;
uniform sampler2D uw_floor_far;

float uw_deepness_at(vec2 place, vec2 eye)
{
    vec2 away = abs(place - eye);
    float far = max(away.x, away.y);
    float down = mix(textureLod(uw_floor_near, place / 1024.0, 0.0).r, textureLod(uw_floor_far, place / 8192.0, 0.0).r, smoothstep(380.0, 490.0, far));
    down = mix(down, 1000.0, smoothstep(3000.0, 3900.0, far));
    return mix(1.0, smoothstep(uw_zones.x, max(uw_zones.y, uw_zones.x + 0.5), down), uw_zones.z);
}

// Shadows of the plants and rocks this mod adds. Two maps side by side: sharp near the eye, coarse further away.
uniform sampler2DShadow uw_shadow_map;
uniform mat4 uw_shadow_near;
uniform mat4 uw_shadow_far;
uniform float uw_shadow_on;

float uw_shadow_sample(vec3 at, float side)
{
    vec2 texel = 1.0 / vec2(textureSize(uw_shadow_map, 0));
    vec2 middle = vec2((at.x * 0.5 + 0.5) * 0.5 + side * 0.5, at.y * 0.5 + 0.5);
    float sum = 0.0;
    for(int x = -1; x <= 1; ++x)
    {
        for(int y = -1; y <= 1; ++y)
        {
            sum += textureLod(uw_shadow_map, vec3(middle + vec2(float(x), float(y)) * texel * 1.3, at.z * 0.5 + 0.5), 0.0);
        }
    }
    return sum / 9.0;
}

float uw_plant_shadow(vec3 position, vec3 normal)
{
    if(uw_shadow_on <= 0.0) { return 1.0; }
    vec3 near_at = (uw_shadow_near * vec4(position + normal * 0.05, 1.0)).xyz;
    vec3 far_at = (uw_shadow_far * vec4(position + normal * 0.20, 1.0)).xyz;
    float near_edge = max(max(abs(near_at.x), abs(near_at.y)), abs(near_at.z));
    float far_edge = max(max(abs(far_at.x), abs(far_at.y)), abs(far_at.z));
    float use_far = smoothstep(0.80, 0.95, near_edge);
    float light = 1.0;
    if(use_far > 0.0 && far_edge < 0.97) { light = mix(uw_shadow_sample(far_at, 1.0), 1.0, smoothstep(0.80, 0.97, far_edge)); }
    if(use_far < 1.0) { light = mix(uw_shadow_sample(near_at, 0.0), light, use_far); }
    return mix(1.0, light, uw_shadow_on);
}
)GLSL") + ray_function("beam *= mix(1.0, uw_ray_shadow(p + graphics_offset, t), main_shadow_factor);");
    if (!replace_all(f, "void main()\n", helpers + "void main()\n", 1)) return false;

    if (!replace_all(f, "    shadow_value = mix(1.0, shadow_value, main_shadow_factor);\n",
                     "    shadow_value = mix(1.0, shadow_value, main_shadow_factor);\n    shadow_value *= uw_plant_shadow(position, normal);\n", 1)) return false;

    if (!replace_all(f, "    float roughness = 0.8;\n", R"GLSL(    float roughness = 0.8;

    // Underwater: daylight fades with depth, colors soften, and ripples dance on whatever the sun hits
    vec3 uw_position = position - graphics_offset;
    float uw_depth = max(-uw_position.y, 0.0);

    // The game marks where the water starts: at the surface, or at the windows of a dry room
    float uw_water_starts = textureSize(texture_water_depth, 0).x > 32 ? decode_depth_linear(texture(texture_water_depth, vertex_coord0_out).r) : 0.0;
    bool uw_dry = is_underwater == 0 && linear_depth < uw_water_starts;
    if(uw_dry) { uw_depth = 0.0; }
    float uw_distance = length(camera_to_fragment);
    float uw_wet = smoothstep(0.0, 1.5, uw_depth);

    if(uw_depth > 0.0)
    {
        color = mix(color, vec3(dot(color, vec3(0.35, 0.45, 0.2))) * vec3(1.0, 1.0, 0.92), 0.45 * uw_wet);
        light_filter = mix(light_filter, vec3(1.0), 0.6 * uw_wet);
        float ripple = uw_ripple(uw_sun_entry(uw_position, sun_light_direction) * 0.9, uw_light.w);
        float ripple_fade = uw_wet * exp(-uw_depth * 0.03) * (1.0 - smoothstep(50.0, 130.0, uw_distance));
        light_filter *= max(1.0 + (ripple * 2.0 - 0.32) * ripple_fade * uw_look.z * light_factor, 0.0);
    }
)GLSL", 1)) return false;

    if (!replace_all(f, "    surface_color = (color * ambient) + sun_contribution + moon_contribution;\n",
                     "    surface_color = ((color * ambient) + sun_contribution + moon_contribution) * uw_daylight(uw_depth) * mix(1.0, 1.35, uw_wet);\n", 1)) return false;

    return replace_all(f, "        surface_color = apply_fog(surface_color, fog_color, underwater_color, this_fog_density, linear_depth, water_depth_linear, water_depth, rand(gl_FragCoord.xy), is_underwater, 50.0);\n",
                       R"GLSL(        vec3 uw_vanilla = surface_color;
        if(is_underwater == 0)
        {
            uw_vanilla = apply_fog(surface_color, fog_color, mix(underwater_color, uw_shallow.rgb, (1.0 - uw_deep) * uw_tint), this_fog_density, linear_depth, water_depth_linear, water_depth, rand(gl_FragCoord.xy), is_underwater, 50.0);
            // Deep water gets a dark blue on top (from the Mountain View mod)
            if(linear_depth > water_depth_linear + 0.1) { uw_vanilla = mix(uw_vanilla, vec3(0.010, 0.070, 0.10) * mix(0.1, 1.0, uw_above.w), uw_above.y * uw_deep); }
        }

        if(is_underwater == 1 || uw_below > 0.0)
        {
            float uw_noise = rand(gl_FragCoord.xy);
            float uw_scale = uw_distance / max(linear_depth, 0.001); // meters along the view for each meter of depth
            float uw_first = min(linear_depth, water_depth_linear);
            float uw_rest = max(linear_depth - water_depth_linear, 0.0);
            float uw_air_length = is_underwater == 1 ? uw_rest : uw_first;
            float uw_wet_start = is_underwater == 1 ? 0.0 : uw_first * uw_scale;
            float uw_wet_length = (is_underwater == 1 ? uw_first : uw_rest) * uw_scale;
            float uw_air = clamp(1.0 / exp(uw_air_length * this_fog_density), 0.0, 1.0);
            vec3 uw_open = uw_base(underwater_color);
            vec3 uw_water = uw_view_color(uw_open, eye.y, max(graphics_offset.y - camera_position.y, 0.0));

            // A little haze even up close (4 m) keeps shadows soft instead of black
            float uw_haze = 4.0 * smoothstep(0.0, 1.0, uw_wet_length);
            surface_color = mix(uw_water, mix(fog_color, surface_color, uw_air), clamp(uw_transmittance(uw_wet_length + uw_haze) + uw_noise / 511.0, 0.0, 1.0));

            // Where the surface is in front, the ocean shader draws the rays
            if(uw_wet_length > 0.0 && (is_underwater == 0 || linear_depth <= water_depth_linear))
            {
                surface_color += uw_rays(camera_position - graphics_offset + eye * uw_wet_start, eye, uw_wet_length, sun_light_direction, uw_open, uw_jitter(rand_offset));
            }

            if(is_underwater == 0) { surface_color = mix(uw_vanilla, surface_color, uw_below); }
        }
        else
        {
            surface_color = uw_vanilla;
        }
)GLSL", 1);
}

inline bool patch_ocean(std::string& f)
{
    if (!replace_all(f, "void main()\n", ray_function("") + "void main()\n", 1)) return false;
    // Seen from above, the sun light shader makes the water blue, because it knows the depth. If the Mountain View mod's
    // own shader is in use, its blue has to go, or it would be there twice.
    const std::string blue = "    refracted_color = mix(refracted_color, deep_ocean_blue, ";
    if (const size_t at = f.find(blue); at != std::string::npos) f.erase(at, f.find('\n', at) + 1 - at);
    if (!replace_all(f, "        refracted_color = underwater_color;\n", "        refracted_color = mix(underwater_color, uw_shallow.rgb, (1.0 - uw_shallow.w) * (1.0 - uw_below) * uw_tint);\n", 1)) return false;
    // Less haze, unless that mod already did it
    if (!has(f, "deep_ocean_blue") &&
        !(replace_all(f, "        float water_depth_factor = clamp(1.0 / exp(camera_to_fragment_length * fog_density), 0.0, 1.0);\n",
                      "        float water_depth_factor = clamp(1.0 / exp(camera_to_fragment_length * fog_density * uw_above.z), 0.0, 1.0);\n", 1))) return false;
    // The game can read past the edge of the screen here, which gives the black slivers at the top and sides.
    if (!replace_all(f, "    water_offset = gl_FragCoord.xy + water_offset;\n",
                     "    water_offset = clamp(gl_FragCoord.xy + water_offset, vec2(0.0), screen_size - 1.0);\n", 1)) return false;
    return replace_all(f, "        color = mix(underwater_color, mix(refracted_color.rgb, reflected_color.rgb, fres), water_depth_factor);\n",
                       R"GLSL(        // Seen from below: a bright ceiling with a soft glow around the sun, and only a hint of the sky
        vec3 uw_eye = camera_to_fragment / max(camera_to_fragment_length, 0.001);
        vec3 uw_open = uw_base(underwater_color);
        vec3 uw_water = uw_view_color(uw_open, uw_eye.y, max(world_position_out.y - camera_position.y, 0.0));
        float uw_toward_sun = max(dot(uw_eye, -sun_light_direction), 0.0);
        vec3 uw_ceiling = uw_water * (1.12 + 0.8 * pow(uw_toward_sun, 10.0) + 2.2 * pow(uw_toward_sun, 160.0));
        vec3 uw_through = min(mix(refracted_color.rgb, reflected_color.rgb, fres), uw_open * 7.0);
        vec3 uw_surface = mix(uw_ceiling, uw_through, uw_light.z);

        color = mix(uw_water, uw_surface, uw_transmittance(camera_to_fragment_length));
        color += uw_rays(camera_position - world_offset, uw_eye, camera_to_fragment_length, sun_light_direction, uw_open, uw_jitter(rand_offset));
)GLSL", 1);
}

// Foam on the waves. uw_foam: 0 none, 1 calm (from Mountain View), 2 as the game makes it.
inline bool patch_foam(std::string& f)
{
    const std::string from = "        vec4 noise_color = noise_color0 * 0.3 + noise_color1 * 0.5;\n";
    return replace_all(f, "float sample_foam_factor()\n", "uniform float uw_foam;\n\nfloat sample_foam_factor()\n", 1) &&
           replace_all(f, from, "        float uw_wild = clamp(uw_foam - 1.0, 0.0, 1.0);\n        vec4 noise_color = noise_color0 * (0.3 * uw_wild) + noise_color1 * mix(0.35, 0.5, uw_wild);\n", 1) &&
           replace_all(f, "        threshold = foam_amount * 0.4;\n", "        threshold = foam_amount * mix(0.8, 0.4, uw_wild);\n", 1) &&
           replace_all(f, "        const float threshold_offset = 0.4;\n", "        float threshold_offset = mix(0.1, 0.4, uw_wild);\n", 1) &&
           replace_all(f, "        threshold = 1.0 - threshold;\n", "        threshold = 1.0 - threshold + 1.0 - min(uw_foam, 1.0);\n", 1);
}
// Its vertex shader: how much foam high waves make
inline std::string patch_foam_vertex(std::string v)
{
    if (!replace_all(v, "void main()\n", "uniform float uw_foam;\n\nvoid main()\n", 1) ||
        !replace_all(v, "foam_amount_out += gerstner_offset.y / 130.0;", "foam_amount_out += gerstner_offset.y / mix(390.0, 130.0, clamp(uw_foam - 1.0, 0.0, 1.0));", 1)) return {};
    return v;
}

// The patched shader, or empty when it isn't one of ours or doesn't look as expected.
inline std::string patch_water(std::string f, Kind kind)
{
    if (kind == Kind::none || kind == Kind::old_files) return {};
    if (kind == Kind::foam) return patch_foam(f) ? f : std::string();
    if (kind == Kind::sun_light && !patch_sun_light(f)) return {};
    if (kind == Kind::ocean && !patch_ocean(f)) return {};
    return patch_common(f) ? f : std::string();
}

} // namespace water
