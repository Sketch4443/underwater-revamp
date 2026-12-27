// Swaps the text of a shader program while the game runs, keeping the same program id.
//
// The game looks up where each uniform lives once and remembers it, so the new program must keep every uniform and
// attribute in the same place and with the same value. If anything doesn't line up, the original is put back.
//
// The method and parts of this code come from Glass Reflections by davidnendza (MIT licence, see LICENSE.txt).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#define LP_CALL WINAPI
#else
#define LP_CALL
#endif

namespace live_patch {

using Log = void (*)(const char* format, ...);
using Find = void* (*)(const char* name);

#define LP_FUNCTIONS(X)                                                                                                \
    X(void, glGetProgramiv, (unsigned, unsigned, int*))                                                                \
    X(void, glGetProgramInfoLog, (unsigned, int, int*, char*))                                                         \
    X(void, glGetAttachedShaders, (unsigned, int, int*, unsigned*))                                                    \
    X(void, glGetShaderiv, (unsigned, unsigned, int*))                                                                 \
    X(void, glGetShaderInfoLog, (unsigned, int, int*, char*))                                                          \
    X(void, glGetShaderSource, (unsigned, int, int*, char*))                                                           \
    X(unsigned, glCreateShader, (unsigned))                                                                            \
    X(void, glShaderSource, (unsigned, int, const char* const*, const int*))                                           \
    X(void, glCompileShader, (unsigned))                                                                               \
    X(void, glDeleteShader, (unsigned))                                                                                \
    X(void, glAttachShader, (unsigned, unsigned))                                                                      \
    X(void, glDetachShader, (unsigned, unsigned))                                                                      \
    X(void, glLinkProgram, (unsigned))                                                                                 \
    X(void, glGetActiveUniform, (unsigned, unsigned, int, int*, int*, unsigned*, char*))                               \
    X(void, glGetActiveAttrib, (unsigned, unsigned, int, int*, int*, unsigned*, char*))                                \
    X(int, glGetUniformLocation, (unsigned, const char*))                                                              \
    X(int, glGetAttribLocation, (unsigned, const char*))                                                               \
    X(void, glBindAttribLocation, (unsigned, unsigned, const char*))                                                   \
    X(int, glGetFragDataLocation, (unsigned, const char*))                                                             \
    X(void, glBindFragDataLocation, (unsigned, unsigned, const char*))                                                 \
    X(void, glGetUniformfv, (unsigned, int, float*))                                                                   \
    X(void, glGetUniformiv, (unsigned, int, int*))                                                                     \
    X(void, glUniform1fv, (int, int, const float*))                                                                    \
    X(void, glUniform2fv, (int, int, const float*))                                                                    \
    X(void, glUniform3fv, (int, int, const float*))                                                                    \
    X(void, glUniform4fv, (int, int, const float*))                                                                    \
    X(void, glUniform1iv, (int, int, const int*))                                                                      \
    X(void, glUniform2iv, (int, int, const int*))                                                                      \
    X(void, glUniform3iv, (int, int, const int*))                                                                      \
    X(void, glUniform4iv, (int, int, const int*))                                                                      \
    X(void, glUniformMatrix2fv, (int, int, unsigned char, const float*))                                               \
    X(void, glUniformMatrix3fv, (int, int, unsigned char, const float*))                                               \
    X(void, glUniformMatrix4fv, (int, int, unsigned char, const float*))

struct GL {
#define LP_DECLARE(ret, name, args) ret(LP_CALL* name) args = nullptr;
    LP_FUNCTIONS(LP_DECLARE)
#undef LP_DECLARE
    Log log = nullptr;

    bool load(Find find, Log logger)
    {
        log = logger;
#define LP_LOAD(ret, name, args)                                                                                       \
    name = reinterpret_cast<ret(LP_CALL*) args>(find(#name));                                                          \
    if (!name) {                                                                                                       \
        log("missing graphics function %s", #name);                                                                    \
        return false;                                                                                                  \
    }
        LP_FUNCTIONS(LP_LOAD)
#undef LP_LOAD
        return true;
    }
};

constexpr unsigned kFragment = 0x8B30, kVertex = 0x8B31, kShaderType = 0x8B4F, kCompiled = 0x8B81, kLinked = 0x8B82,
                   kAttached = 0x8B85, kUniforms = 0x8B86, kSourceLength = 0x8B88, kAttributes = 0x8B89,
                   kUniformBlocks = 0x8A36;

struct Value {
    std::string name; // "a[2]" for array elements
    unsigned type;
    int location;
    float f[16];
    int i[4];
};
struct Attribute {
    std::string name;
    int location;
};
struct Shaders {
    unsigned vertex = 0, fragment = 0;
    explicit operator bool() const { return vertex && fragment; }
};

// How many numbers a uniform type holds; 0 for types this can't carry over.
inline int components(unsigned t, bool& is_float, bool& is_matrix)
{
    is_float = is_matrix = false;
    switch (t) {
    case 0x1406: is_float = true; return 1;
    case 0x8B50: is_float = true; return 2;
    case 0x8B51: is_float = true; return 3;
    case 0x8B52: is_float = true; return 4;
    case 0x8B5A: is_float = is_matrix = true; return 4;
    case 0x8B5B: is_float = is_matrix = true; return 9;
    case 0x8B5C: is_float = is_matrix = true; return 16;
    case 0x1404: case 0x8B56: return 1;
    case 0x8B53: case 0x8B57: return 2;
    case 0x8B54: case 0x8B58: return 3;
    case 0x8B55: case 0x8B59: return 4;
    default: // every kind of texture sampler is one int
        return (t >= 0x8B5D && t <= 0x8B64) || (t >= 0x8DC0 && t <= 0x8DD8) || (t >= 0x9108 && t <= 0x910D) ? 1 : 0;
    }
}

inline Shaders shaders_of(const GL& gl, unsigned program)
{
    int count = 0;
    gl.glGetProgramiv(program, kAttached, &count);
    if (count != 2) return {};
    unsigned found[2]{};
    gl.glGetAttachedShaders(program, 2, &count, found);
    Shaders out;
    for (unsigned s : found) {
        int type = 0;
        gl.glGetShaderiv(s, kShaderType, &type);
        if (type == int(kVertex)) out.vertex = s;
        else if (type == int(kFragment)) out.fragment = s;
    }
    return out;
}

inline std::string source_of(const GL& gl, unsigned shader)
{
    int length = 0;
    gl.glGetShaderiv(shader, kSourceLength, &length);
    if (length <= 1) return {};
    std::string text(size_t(length), '\0');
    int got = 0;
    gl.glGetShaderSource(shader, length, &got, text.data());
    text.resize(size_t(got));
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    return text;
}

inline bool save_values(const GL& gl, unsigned program, std::vector<Value>& out)
{
    int count = 0;
    gl.glGetProgramiv(program, kUniforms, &count);
    for (int u = 0; u < count; ++u) {
        char name[256]{};
        int length = 0, size = 0;
        unsigned type = 0;
        gl.glGetActiveUniform(program, unsigned(u), sizeof name, &length, &size, &type, name);
        std::string base(name, size_t(length));
        if (base.rfind("gl_", 0) == 0) continue;
        bool is_float, is_matrix;
        if (!components(type, is_float, is_matrix)) {
            gl.log("uniform %s has a type that can't be carried over (0x%x)", base.c_str(), type);
            return false;
        }
        const bool array = base.size() > 3 && base.compare(base.size() - 3, 3, "[0]") == 0;
        if (array) base.resize(base.size() - 3);
        for (int e = 0; e < size; ++e) {
            Value v{};
            v.name = array || size > 1 ? base + "[" + std::to_string(e) + "]" : base;
            v.type = type;
            v.location = gl.glGetUniformLocation(program, v.name.c_str());
            if (v.location < 0) continue;
            if (is_float) gl.glGetUniformfv(program, v.location, v.f);
            else gl.glGetUniformiv(program, v.location, v.i);
            out.push_back(v);
        }
    }
    return true;
}

inline void restore_values(const GL& gl, const std::vector<Value>& values) // the program must be in use
{
    for (const Value& v : values) {
        bool is_float, is_matrix;
        const int n = components(v.type, is_float, is_matrix);
        if (is_matrix) (n == 4 ? gl.glUniformMatrix2fv : n == 9 ? gl.glUniformMatrix3fv : gl.glUniformMatrix4fv)(v.location, 1, 0, v.f);
        else if (is_float) (n == 1 ? gl.glUniform1fv : n == 2 ? gl.glUniform2fv : n == 3 ? gl.glUniform3fv : gl.glUniform4fv)(v.location, 1, v.f);
        else (n == 1 ? gl.glUniform1iv : n == 2 ? gl.glUniform2iv : n == 3 ? gl.glUniform3iv : gl.glUniform4iv)(v.location, 1, v.i);
    }
}

// "uniform vec3 name;" -> "layout(location = N) uniform vec3 name;" for every name with a known place.
inline std::string pin_locations(const std::string& text, const std::unordered_map<std::string, int>& places)
{
    const std::string extension = "#extension GL_ARB_explicit_uniform_location : require\n";
    std::string out;
    bool extended = false;
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        std::string line = text.substr(at, end - at);
        at = end + 1;
        const size_t first = line.find_first_not_of(" \t");
        const std::string body = first == std::string::npos ? std::string() : line.substr(first);
        const size_t semicolon = body.find(';');
        if (body.rfind("uniform ", 0) == 0 && semicolon != std::string::npos && body.find(',') > semicolon && body.find('{') > semicolon) {
            std::string declaration = body.substr(0, std::min(semicolon, body.find('[')));
            declaration.erase(declaration.find_last_not_of(" \t") + 1);
            const auto place = places.find(declaration.substr(declaration.find_last_of(" \t") + 1));
            if (place != places.end()) line = "layout(location = " + std::to_string(place->second) + ") " + body;
        }
        out += line + "\n";
        if (!extended && body.rfind("#version", 0) == 0) {
            out += extension;
            extended = true;
        }
    }
    return extended ? out : extension + out;
}

inline unsigned compile(const GL& gl, unsigned type, const std::string& text)
{
    const unsigned shader = gl.glCreateShader(type);
    const char* pointer = text.c_str();
    gl.glShaderSource(shader, 1, &pointer, nullptr);
    gl.glCompileShader(shader);
    int ok = 0;
    gl.glGetShaderiv(shader, kCompiled, &ok);
    if (ok) return shader;
    char message[2048]{};
    gl.glGetShaderInfoLog(shader, sizeof message - 1, nullptr, message);
    gl.log("the changed shader didn't compile: %s", message);
    gl.glDeleteShader(shader);
    return 0;
}

// Names declared as "out vec4 name;" in a fragment shader.
inline std::vector<std::string> outputs_of(const std::string& text)
{
    std::vector<std::string> names;
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        const size_t semicolon = line.find(';');
        if (line.rfind("out ", 0) != 0 || semicolon == std::string::npos) continue;
        const std::string declaration = line.substr(0, semicolon);
        names.push_back(declaration.substr(declaration.find_last_of(" \t") + 1));
    }
    return names;
}

// Puts new fragment text into `program`, which must be in use. False: it still has (or got back) its original shaders.
// extra: names of uniforms the new text adds; they get places the game never writes to. new_vertex: also changes the
// vertex shader.
inline bool replace_fragment(const GL& gl, unsigned program, const Shaders& old, const std::string& old_text,
                             const std::string& new_text, const std::vector<std::string>& extra, const std::string& new_vertex = {})
{
    int blocks = 0;
    gl.glGetProgramiv(program, kUniformBlocks, &blocks);
    std::vector<Value> values;
    if (blocks != 0 || !save_values(gl, program, values)) return false;

    std::unordered_map<std::string, int> places;
    int last = -1;
    for (const Value& v : values) {
        last = std::max(last, v.location);
        const size_t bracket = v.name.find('[');
        if (bracket == std::string::npos) places[v.name] = v.location;
        else if (v.name.compare(bracket, 3, "[0]") == 0) places[v.name.substr(0, bracket)] = v.location;
    }
    for (const std::string& name : extra) places[name] = ++last;

    std::vector<Attribute> attributes, outputs;
    int count = 0;
    gl.glGetProgramiv(program, kAttributes, &count);
    for (int a = 0; a < count; ++a) {
        char name[256]{};
        int length = 0, size = 0;
        unsigned type = 0;
        gl.glGetActiveAttrib(program, unsigned(a), sizeof name, &length, &size, &type, name);
        if (std::string(name).rfind("gl_", 0) != 0) attributes.push_back({name, gl.glGetAttribLocation(program, name)});
    }
    for (const std::string& name : outputs_of(old_text)) outputs.push_back({name, gl.glGetFragDataLocation(program, name.c_str())});

    Shaders fresh;
    fresh.vertex = compile(gl, kVertex, pin_locations(new_vertex.empty() ? source_of(gl, old.vertex) : new_vertex, places));
    if (fresh.vertex) fresh.fragment = compile(gl, kFragment, pin_locations(new_text, places));
    if (!fresh) {
        if (fresh.vertex) gl.glDeleteShader(fresh.vertex);
        return false;
    }

    const auto link = [&](const Shaders& in, const Shaders& out) {
        gl.glDetachShader(program, out.vertex);
        gl.glDetachShader(program, out.fragment);
        gl.glAttachShader(program, in.vertex);
        gl.glAttachShader(program, in.fragment);
        for (const Attribute& a : attributes) if (a.location >= 0) gl.glBindAttribLocation(program, unsigned(a.location), a.name.c_str());
        for (const Attribute& o : outputs) if (o.location >= 0) gl.glBindFragDataLocation(program, unsigned(o.location), o.name.c_str());
        gl.glLinkProgram(program);
        int ok = 0;
        gl.glGetProgramiv(program, kLinked, &ok);
        return ok != 0;
    };

    bool good = link(fresh, old);
    std::vector<Value> kept;
    if (!good) {
        char message[2048]{};
        gl.glGetProgramInfoLog(program, sizeof message - 1, nullptr, message);
        gl.log("program %u: the changed shader didn't link: %s", program, message);
    }
    for (size_t k = 0; good && k < values.size(); ++k) {
        const int now = gl.glGetUniformLocation(program, values[k].name.c_str());
        if (now == values[k].location) kept.push_back(values[k]);
        else if (now != -1) { // -1: the new shader doesn't use it, and nothing else sits in its place
            gl.log("program %u: uniform %s moved (%d to %d)", program, values[k].name.c_str(), values[k].location, now);
            good = false;
        }
    }
    for (const Attribute& a : attributes) {
        const int now = good ? gl.glGetAttribLocation(program, a.name.c_str()) : a.location;
        if (now != a.location && now != -1) good = false;
    }
    if (!good && !link(old, fresh)) gl.log("program %u: putting the original shader back failed too", program);
    restore_values(gl, good ? kept : values);
    gl.glDeleteShader(fresh.vertex); // the program keeps them alive while it uses them
    gl.glDeleteShader(fresh.fragment);
    return good;
}

} // namespace live_patch
