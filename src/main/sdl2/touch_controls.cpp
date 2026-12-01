// iPhone / iPad touch controls (touch_controls.hpp).
//
// Positions are in "screen heights": y runs 0..1 down the screen and x 0..aspect,
// so the controls keep their size and shape on every screen. The art is drawn
// here from distance functions into textures at the size it is shown, once per
// screen size (no image files), and drawn with OpenGL ES over the game image.

#include "touch_controls.hpp"

#if CB_IOS

#include "sdl2/input.hpp"
#include "sdl2/gl_platform.hpp"
#include <SDL.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <mutex>
#include <vector>

namespace cb_touch {
namespace {

enum Id : int { SteerL, SteerR, Gas, Brake, View, ShiftDown, ShiftUp, Pause, MenuBtn,
                BCross, BCircle, BSquare, BTriangle, BGear, Stick, Knob, IdCount };
enum class Target { None, Steer, Pedals, Button, Gesture, Stick };
struct Widget { float cx{}, cy{}, w{}, h{}; bool round{}, shown{}; };
struct Finger
{
    SDL_TouchID device{}; SDL_FingerID id{};
    float x0{}, y0{}, x{}, y{}, ax{}, ay{};   // start, now, swipe anchor
    Uint32 t0{}; Target target{Target::None}; int button{-1}; bool moved{}, seen{};
    bool gear_pulse{};                        // toggle gearbox: this press changes gear
};

// Tuning, in screen heights.
constexpr float  TapSlop = 0.035f;      // a tap moves less than this
constexpr Uint32 TapMs = 400;           // and is shorter than this
constexpr float  SwipeStep = 0.08f;     // a swipe (and each repeat of a long drag)
constexpr float  RaceAlphaCountdown = 0.9f, RaceAlphaRacing = 0.35f, MenuAlpha = 0.45f;
constexpr unsigned FadeTicks = 30;      // countdown -> racing opacity, after GO (game ticks)
// Menu joystick: a direction once the knob is this far out (of the base's radius), then
// repeats while held, like a held D-pad (first repeat after StickDelay ticks).
constexpr float  StickDeadzone = 0.35f, StickTravel = 0.55f;
constexpr unsigned StickDelay = 12, StickRepeat = 4, PressTicks = 2;
// Taps and swipes: on for PulseOn ticks, then off for PulseOff.
constexpr unsigned PulseOn = 2, PulseOff = 1;

constexpr int GEAR_PRESS = 1, GEAR_SEPARATE = 2, GEAR_AUTO = 3;   // config_base.hpp

constexpr std::uint32_t bit(Input::presses p) { return 1u << p; }
constexpr std::uint32_t DirLeft = bit(Input::LEFT), DirRight = bit(Input::RIGHT),
                        DirUp = bit(Input::UP), DirDown = bit(Input::DOWN);
constexpr std::uint32_t Confirm = bit(Input::ACCEPT) | bit(Input::START);

// Main-thread state (sample()).
struct State
{
    bool controller{};
    Layout layout{Layout::None};
    unsigned since_go{};
    int gear_mode{};
    bool low_latched{};                     // GEAR_PRESS: the shifter held in low
    bool menu_low{};                        // the menu pad's gear button: low after its last press
    Insets insets; unsigned insets_age{~0u};
    std::array<Widget, IdCount> w{};
    float steer_split{}, steer_right{}, pedal_split{}, pedal_left{}, zone_top{};
    std::vector<Finger> fingers;
    std::array<bool, IdCount> pressed{};
    std::deque<std::uint32_t> queue; unsigned phase{};
    float knob_dx{}, knob_dy{};
    std::uint32_t stick_dir{}; unsigned stick_ticks{};
} s;

// What draw() needs, copied under a lock: the frame may be drawn on another thread.
struct DrawState
{
    Layout layout{Layout::None};
    std::array<Widget, IdCount> w{};
    std::array<bool, IdCount> pressed{};
    float alpha{};
};
std::mutex draw_mutex;
DrawState shared;
std::atomic<float> drawable_aspect{0.f};

bool trace() { static const bool on = std::getenv("CB_TOUCH_TRACE") != nullptr; return on; }
#define TLOG(...) do { if (trace()) std::fprintf(stderr, __VA_ARGS__); } while (0)

float screen_aspect()
{
    if (const float a = drawable_aspect.load(); a > 0) return a;
    SDL_DisplayMode m{};
    if (SDL_GetCurrentDisplayMode(0, &m) == 0 && m.w > 0 && m.h > 0)
        return float(std::max(m.w, m.h)) / float(std::min(m.w, m.h));
    return 16.f / 9.f;
}

void build_layout()
{
    for (auto& w : s.w) w = Widget{};
    const float A = screen_aspect();
    if (s.insets_age >= 60u) { s.insets = safe_area(); s.insets_age = 0; }   // about every 2 s
    ++s.insets_age;
    const float left = s.insets.left * A + 0.03f, right = A - s.insets.right * A - 0.03f;
    const float top = s.insets.top + 0.03f, bottom = 1.f - s.insets.bottom - 0.02f;
    auto put = [](Id id, float cx, float cy, float w, float h, bool round) { s.w[id] = {cx, cy, w, h, round, true}; };
    if (s.layout == Layout::Race)
    {
        put(SteerL, left + 0.13f, 0.64f, 0.17f, 0.25f, false);
        put(SteerR, left + 0.40f, 0.64f, 0.17f, 0.25f, false);
        put(View, left + 0.07f, bottom - 0.07f, 0.11f, 0.11f, true);
        put(Gas, right - 0.08f, bottom - 0.05f - 0.19f, 0.14f, 0.38f, false);
        put(Brake, right - 0.30f, bottom - 0.05f - 0.11f, 0.22f, 0.22f, false);
        if (s.gear_mode != GEAR_AUTO)
        {
            put(ShiftDown, right - 0.30f - 0.065f, bottom - 0.27f - 0.09f, 0.11f, 0.11f, true);
            put(ShiftUp, right - 0.30f + 0.065f, bottom - 0.27f - 0.09f, 0.11f, 0.11f, true);
        }
        put(Pause, right - 0.06f, top + 0.06f, 0.10f, 0.10f, true);
        put(MenuBtn, right - 0.19f, top + 0.06f, 0.10f, 0.10f, true);
        s.steer_split = (s.w[SteerL].cx + s.w[SteerR].cx) * 0.5f;
        s.steer_right = left + 0.62f;
        s.pedal_split = right - 0.17f;
        s.pedal_left = right - 0.30f - 0.17f;
        s.zone_top = 0.30f;
    }
    else if (s.layout == Layout::Menu)
    {
        // Joystick (left) for the D-pad; face buttons as a diamond (right), as on the pad.
        put(Stick, left + 0.17f, bottom - 0.17f, 0.30f, 0.30f, true);
        put(Knob, s.w[Stick].cx + s.knob_dx, s.w[Stick].cy + s.knob_dy, 0.13f, 0.13f, true);
        const float cx = right - 0.17f, cy = bottom - 0.17f, d = 0.11f, size = 0.105f;
        put(BTriangle, cx, cy - d, size, size, true);
        put(BCircle, cx + d, cy, size, size, true);
        put(BSquare, cx - d, cy, size, size, true);
        put(BCross, cx, cy + d, size, size, true);
        // Small, above the diamond to its right (OutRun 2006's R2): low / high gear,
        // which the music select uses to change the car's colour.
        put(BGear, cx + 0.07f, cy - d - 0.14f, 0.08f, 0.08f, true);
    }
}

constexpr int ButtonIds[] = {View, ShiftDown, ShiftUp, Pause, MenuBtn, BCross, BCircle, BSquare, BTriangle, BGear};

int hit_button(float x, float y)
{
    // Buttons only (the steering arrows and pedals are zones).
    for (int id : ButtonIds)
    {
        const auto& w = s.w[id];
        if (w.shown && std::hypot(x - w.cx, y - w.cy) <= w.w * 0.62f) return id;
    }
    return -1;
}

void classify(Finger& f, bool gear_high)
{
    f.target = Target::None; f.button = -1; f.gear_pulse = false;
    if (s.layout == Layout::None) return;
    if (const int b = hit_button(f.x, f.y); b >= 0)
    {
        f.target = Target::Button; f.button = b;
        // A toggling gearbox changes gear only when the press asks for the other one.
        if (b == ShiftDown) f.gear_pulse = gear_high;
        if (b == ShiftUp) f.gear_pulse = !gear_high;
        if (b == BGear) { s.menu_low = !s.menu_low; f.gear_pulse = true; }
        return;
    }
    if (const auto& st = s.w[Stick]; st.shown && std::hypot(f.x - st.cx, f.y - st.cy) <= st.w * 0.75f)
    {
        f.target = Target::Stick; return;
    }
    if (s.layout == Layout::Race)
    {
        if (f.y >= s.zone_top && f.x <= s.steer_right) f.target = Target::Steer;
        else if (f.y >= s.zone_top && f.x >= s.pedal_left) f.target = Target::Pedals;
    }
    else f.target = Target::Gesture;
}

void press(std::uint32_t bits) { if (s.queue.size() < 3u) s.queue.push_back(bits); }

bool g_haptics = true;
void tick() { if (g_haptics) haptics_tick(); }

void gesture_move(Finger& f)
{
    if (std::hypot(f.x - f.x0, f.y - f.y0) > TapSlop) f.moved = true;
    const float dx = f.x - f.ax, dy = f.y - f.ay;
    if (std::max(std::fabs(dx), std::fabs(dy)) < SwipeStep) return;
    const std::uint32_t dir = std::fabs(dx) >= std::fabs(dy) ? (dx < 0 ? DirLeft : DirRight) : (dy < 0 ? DirUp : DirDown);
    press(dir); tick(); f.ax = f.x; f.ay = f.y;
    TLOG("[touch] swipe %s\n", dir == DirLeft ? "left" : dir == DirRight ? "right" : dir == DirUp ? "up" : "down");
}

// ---- art ----------------------------------------------------------------
float clamp01(float v) { return std::clamp(v, 0.f, 1.f); }
float seg(float px, float py, float ax, float ay, float bx, float by)
{
    const float pax = px - ax, pay = py - ay, bax = bx - ax, bay = by - ay;
    const float h = clamp01((pax * bax + pay * bay) / (bax * bax + bay * bay));
    return std::hypot(pax - bax * h, pay - bay * h);
}
float circle(float px, float py, float cx, float cy, float r) { return std::hypot(px - cx, py - cy) - r; }
float box(float px, float py, float cx, float cy, float hx, float hy, float rad)
{
    const float qx = std::fabs(px - cx) - hx + rad, qy = std::fabs(py - cy) - hy + rad;
    return std::hypot(std::max(qx, 0.f), std::max(qy, 0.f)) + std::min(std::max(qx, qy), 0.f) - rad;
}
struct P { float x, y; };
float poly(float px, float py, std::initializer_list<P> pts)
{
    const std::vector<P> v(pts); const std::size_t n = v.size();
    float d = (px - v[0].x) * (px - v[0].x) + (py - v[0].y) * (py - v[0].y), sign = 1;
    for (std::size_t i = 0, j = n - 1; i < n; j = i, ++i)
    {
        const float ex = v[j].x - v[i].x, ey = v[j].y - v[i].y, wx = px - v[i].x, wy = py - v[i].y;
        const float h = clamp01((wx * ex + wy * ey) / (ex * ex + ey * ey));
        const float bx = wx - ex * h, by = wy - ey * h; d = std::min(d, bx * bx + by * by);
        const bool c1 = py >= v[i].y, c2 = py < v[j].y, c3 = ex * wy > ey * wx;
        if ((c1 && c2 && c3) || (!c1 && !c2 && !c3)) sign = -sign;
    }
    return sign * std::sqrt(d);
}
using Sdf = std::function<float(float, float)>;

// White glyph with a dark edge, over an optional dark fill: readable on the
// sky and on the road. Coordinates: y -1..1 over the height, x scaled alike.
std::vector<std::uint8_t> render(int tw, int th, const Sdf& fill, const Sdf& glyph)
{
    std::vector<std::uint8_t> px(std::size_t(tw) * th * 4);
    const float a = float(tw) / float(th), pixel = 2.f / float(th);
    auto cov = [&](float d) { return clamp01(0.5f - d / pixel); };
    for (int y = 0; y < th; ++y)
        for (int x = 0; x < tw; ++x)
        {
            const float fx = ((x + 0.5f) / tw * 2.f - 1.f) * a, fy = (y + 0.5f) / th * 2.f - 1.f;
            const float g = glyph(fx, fy);
            const float cg = cov(g), cs = cov(g - 0.07f) * 0.55f, cf = fill ? cov(fill(fx, fy)) * 0.38f : 0.f;
            const float dark = cs + cf * (1.f - cs);
            const float alpha = cg + dark * (1.f - cg);
            const float white = alpha > 0 ? cg / alpha : 0.f;
            auto* o = &px[(std::size_t(y) * tw + x) * 4];
            o[0] = o[1] = o[2] = std::uint8_t(white * 255.f + 0.5f); o[3] = std::uint8_t(alpha * 255.f + 0.5f);
        }
    return px;
}

Sdf ring_with(Sdf symbol)
{
    return [symbol](float x, float y) { return std::min(std::fabs(circle(x, y, 0, 0, 0.86f)) - 0.04f, symbol(x, y)); };
}
const Sdf disc = [](float x, float y) { return circle(x, y, 0, 0, 0.92f); };

std::vector<std::uint8_t> make_art(Id id, int tw, int th)
{
    auto chevron = [](float dir) {
        return [dir](float x, float y) {
            x *= dir;
            return std::min(seg(x, y, 0.32f, -0.72f, -0.30f, 0.f), seg(x, y, -0.30f, 0.f, 0.32f, 0.72f)) - 0.15f;
        };
    };
    switch (id)
    {
    case SteerL: return render(tw, th, nullptr, chevron(1.f));
    case SteerR: return render(tw, th, nullptr, chevron(-1.f));
    case Gas: return render(tw, th, [](float x, float y) { return box(x, y, 0, 0, 0.30f, 0.92f, 0.14f); }, [](float x, float y) {
        float d = std::fabs(box(x, y, 0, 0, 0.27f, 0.88f, 0.12f)) - 0.035f;
        for (int i = 0; i < 7; ++i) { const float sy = -0.66f + 0.22f * i; d = std::min(d, seg(x, y, -0.14f, sy, 0.14f, sy) - 0.05f); }
        return d; });
    case Brake: return render(tw, th, [](float x, float y) { return box(x, y, 0, 0, 0.90f, 0.90f, 0.18f); }, [](float x, float y) {
        float d = std::fabs(box(x, y, 0, 0, 0.86f, 0.86f, 0.16f)) - 0.04f;
        for (int i = 0; i < 4; ++i) { const float sy = -0.48f + 0.32f * i; d = std::min(d, seg(x, y, -0.55f, sy, 0.55f, sy) - 0.07f); }
        return d; });
    case View: return render(tw, th, disc, ring_with([](float x, float y) {
        return std::min(box(x, y, -0.17f, 0.f, 0.30f, 0.24f, 0.06f), poly(x, y, {{0.08f, 0.f}, {0.45f, -0.24f}, {0.45f, 0.24f}})); }));
    case ShiftUp: return render(tw, th, disc, ring_with([](float x, float y) { return poly(x, y, {{0.f, -0.40f}, {0.40f, 0.28f}, {-0.40f, 0.28f}}); }));
    case ShiftDown: return render(tw, th, disc, ring_with([](float x, float y) { return poly(x, y, {{-0.40f, -0.28f}, {0.40f, -0.28f}, {0.f, 0.40f}}); }));
    case Pause: return render(tw, th, disc, ring_with([](float x, float y) {
        return std::min(box(x, y, -0.16f, 0, 0.08f, 0.34f, 0.03f), box(x, y, 0.16f, 0, 0.08f, 0.34f, 0.03f)); }));
    case MenuBtn: return render(tw, th, disc, ring_with([](float x, float y) {   // three bars
        float d = box(x, y, 0, -0.26f, 0.36f, 0.055f, 0.04f);
        d = std::min(d, box(x, y, 0, 0.f, 0.36f, 0.055f, 0.04f));
        return std::min(d, box(x, y, 0, 0.26f, 0.36f, 0.055f, 0.04f)); }));
    case BCross: return render(tw, th, disc, ring_with([](float x, float y) {
        return std::min(seg(x, y, -0.34f, -0.34f, 0.34f, 0.34f), seg(x, y, -0.34f, 0.34f, 0.34f, -0.34f)) - 0.07f; }));
    case BCircle: return render(tw, th, disc, ring_with([](float x, float y) { return std::fabs(circle(x, y, 0, 0, 0.36f)) - 0.07f; }));
    case BSquare: return render(tw, th, disc, ring_with([](float x, float y) { return std::fabs(box(x, y, 0, 0, 0.32f, 0.32f, 0.04f)) - 0.065f; }));
    case BGear: return render(tw, th, disc, ring_with([](float x, float y) {   // up and down: change gear
        return std::min(poly(x, y, {{0.f, -0.48f}, {0.30f, -0.08f}, {-0.30f, -0.08f}}),
                        poly(x, y, {{-0.30f, 0.08f}, {0.30f, 0.08f}, {0.f, 0.48f}})); }));
    case BTriangle: return render(tw, th, disc, ring_with([](float x, float y) {
        return std::fabs(poly(x, y, {{0.f, -0.40f}, {0.42f, 0.32f}, {-0.42f, 0.32f}})) - 0.065f; }));
    case Stick: return render(tw, th, [](float x, float y) { return circle(x, y, 0, 0, 0.95f); }, [](float x, float y) {
        float d = std::fabs(circle(x, y, 0, 0, 0.90f)) - 0.025f;   // rim, and an arrow each way
        d = std::min(d, poly(x, y, {{0.f, -0.80f}, {0.13f, -0.64f}, {-0.13f, -0.64f}}));
        d = std::min(d, poly(x, y, {{0.f, 0.80f}, {-0.13f, 0.64f}, {0.13f, 0.64f}}));
        d = std::min(d, poly(x, y, {{-0.80f, 0.f}, {-0.64f, -0.13f}, {-0.64f, 0.13f}}));
        d = std::min(d, poly(x, y, {{0.80f, 0.f}, {0.64f, 0.13f}, {0.64f, -0.13f}}));
        return d; });
    case Knob: return render(tw, th, [](float x, float y) { return circle(x, y, 0, 0, 0.90f); }, [](float x, float y) {
        return std::fabs(circle(x, y, 0, 0, 0.80f)) - 0.08f; });
    default: return {};
    }
}

// ---- OpenGL ES ----------------------------------------------------------
// Everything belongs to one GL context: when the renderer is rebuilt (a video
// setting changed) the old names are gone with it, and are made again.
struct Gl
{
    SDL_GLContext context{};
    GLuint program{}, vbo{};
    GLint u_alpha{-1}, u_tex{-1};
    std::array<GLuint, IdCount> tex{};
    int tex_height{};
} gl;

GLuint compile(GLenum type, const char* src)
{
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = 0; glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) { std::fprintf(stderr, "[touch] shader compile failed\n"); glDeleteShader(sh); return 0; }
    return sh;
}

bool gl_ready()
{
    SDL_GLContext ctx = SDL_GL_GetCurrentContext();
    if (!ctx) return false;
    if (ctx != gl.context) { gl = Gl{}; gl.context = ctx; }   // new context: the old names died with the old one
    if (gl.program) return true;
    static const char* vs =
        "precision mediump float;\n"
        "attribute vec2 VertexCoord;\n"
        "attribute vec2 TexCoord;\n"
        "varying vec2 vUV;\n"
        "void main(){ vUV = TexCoord; gl_Position = vec4(VertexCoord, 0.0, 1.0); }\n";
    static const char* fs =
        "precision mediump float;\n"
        "varying vec2 vUV;\n"
        "uniform sampler2D uTex;\n"
        "uniform float uAlpha;\n"
        "void main(){ vec4 c = texture2D(uTex, vUV); gl_FragColor = vec4(c.rgb, c.a * uAlpha); }\n";
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
    if (!v || !f) { if (v) glDeleteShader(v); if (f) glDeleteShader(f); return false; }
    GLuint p = glCreateProgram();
    glAttachShader(p, v); glAttachShader(p, f);
    glBindAttribLocation(p, 0, "VertexCoord");
    glBindAttribLocation(p, 1, "TexCoord");
    glLinkProgram(p);
    glDeleteShader(v); glDeleteShader(f);
    GLint ok = 0; glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { std::fprintf(stderr, "[touch] shader link failed\n"); glDeleteProgram(p); return false; }
    gl.program = p;
    gl.u_alpha = glGetUniformLocation(p, "uAlpha");
    gl.u_tex = glGetUniformLocation(p, "uTex");
    glGenBuffers(1, &gl.vbo);
    return true;
}

void release_textures()
{
    for (auto& t : gl.tex) if (t) { glDeleteTextures(1, &t); t = 0; }
    gl.tex_height = 0;
}

GLuint texture_for(Id id, int tw, int th)
{
    tw = std::max(tw, 8); th = std::max(th, 8);
    const auto px = make_art(id, tw, th);
    if (px.empty()) return 0;
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    return t;
}

} // namespace

bool enabled()
{
    static const bool on = [] { const char* v = std::getenv("CB_IOS_TOUCH"); return !(v && *v == '0'); }();
    return on;
}

void set_controller_connected(bool connected)
{
    if (connected != s.controller)
        TLOG("[touch] controls %s\n", connected ? "hidden (controller)" : "shown (no controller)");
    s.controller = connected;
}

// CB_IOS_TOUCH=2 (testing): shown even with a controller.
static bool forced() { static const bool on = [] { const char* v = std::getenv("CB_IOS_TOUCH"); return v && *v == '2'; }(); return on; }
bool active() { return enabled() && (!s.controller || forced()); }

std::uint32_t sample(const GameState& gs)
{
    g_haptics = gs.haptics;
    if (!active() || gs.layout == Layout::None)
    {
        const bool was_drawn = s.layout != Layout::None;
        s.fingers.clear(); s.queue.clear(); s.phase = 0; s.pressed = {}; s.layout = Layout::None;
        if (was_drawn) { std::lock_guard lock(draw_mutex); shared.layout = Layout::None; }
        return 0;
    }
    if (gs.layout != s.layout || gs.gear_mode != s.gear_mode)
    {
        TLOG("[touch] layout %s\n", gs.layout == Layout::Race ? "race" : "menu");
        s.layout = gs.layout;
        s.gear_mode = gs.gear_mode;
        for (auto& f : s.fingers) { f.target = Target::None; f.button = -1; }   // held fingers do nothing until lifted
        s.queue.clear(); s.phase = 0; s.low_latched = !gs.gear_high;
    }
    if (s.layout == Layout::Race)
    {
        if (!gs.racing) s.since_go = 0;
        else if (s.since_go < 100000u) ++s.since_go;
    }
    build_layout();
    const float A = screen_aspect();
    const Uint32 now = SDL_GetTicks();
    for (auto& f : s.fingers) f.seen = false;
    for (int d = 0, nd = SDL_GetNumTouchDevices(); d < nd; ++d)
    {
        const SDL_TouchID device = SDL_GetTouchDevice(d);
        for (int i = 0, n = SDL_GetNumTouchFingers(device); i < n; ++i)
        {
            const SDL_Finger* sf = SDL_GetTouchFinger(device, i);
            if (!sf) continue;
            const float x = sf->x * A, y = sf->y;
            auto it = std::find_if(s.fingers.begin(), s.fingers.end(),
                                   [&](const Finger& f) { return f.device == device && f.id == sf->id; });
            if (it == s.fingers.end())
            {
                Finger f; f.device = device; f.id = sf->id;
                f.x0 = f.x = f.ax = x; f.y0 = f.y = f.ay = y; f.t0 = now; f.seen = true;
                classify(f, gs.gear_high);
                s.fingers.push_back(f);
                TLOG("[touch] down #%lld target %d button %d at %.2f,%.2f\n", (long long)f.id, int(f.target), f.button, x, y);
            }
            else
            {
                it->x = x; it->y = y; it->seen = true;
                if (it->target == Target::Gesture) gesture_move(*it);
            }
        }
    }
    for (auto it = s.fingers.begin(); it != s.fingers.end();)
    {
        if (it->seen) { ++it; continue; }
        if (it->target == Target::Gesture && !it->moved && now - it->t0 < TapMs)
        {
            press(Confirm | (gs.need_coin ? bit(Input::COIN) : 0u)); tick();
            TLOG("[touch] tap\n");
        }
        it = s.fingers.erase(it);
    }

    const auto before = s.pressed;
    s.pressed = {};
    // Menu joystick: the first finger on it moves the knob.
    std::uint32_t dir = 0; s.knob_dx = s.knob_dy = 0;
    for (const auto& f : s.fingers)
        if (f.target == Target::Stick)
        {
            const auto& st = s.w[Stick]; const float r = st.w * 0.5f;
            float dx = f.x - st.cx, dy = f.y - st.cy; const float len = std::hypot(dx, dy);
            if (len >= StickDeadzone * r)
                dir = std::fabs(dx) >= std::fabs(dy) ? (dx < 0 ? DirLeft : DirRight) : (dy < 0 ? DirUp : DirDown);
            const float cap = StickTravel * r;
            if (len > cap) { dx *= cap / len; dy *= cap / len; }
            s.knob_dx = dx; s.knob_dy = dy; s.pressed[Knob] = true;
            break;
        }
    if (dir != s.stick_dir) { s.stick_dir = dir; s.stick_ticks = 0; if (dir) tick(); }
    bool stick_on = false;
    if (dir)
    {
        const unsigned t = s.stick_ticks++;
        stick_on = t < PressTicks || (t >= StickDelay && (t - StickDelay) % StickRepeat < PressTicks);
    }
    bool gear_pulse = false;
    for (const auto& f : s.fingers)
        switch (f.target)
        {
        case Target::Steer: s.pressed[f.x < s.steer_split ? SteerL : SteerR] = true; break;
        case Target::Pedals: s.pressed[f.x >= s.pedal_split ? Gas : Brake] = true; break;
        case Target::Button: if (f.button >= 0) { s.pressed[f.button] = true; gear_pulse |= f.gear_pulse; } break;
        default: break;
        }
    // A light tick for each control pressed (not the steering arrows or the pedals: held).
    for (int id : ButtonIds) if (s.pressed[id] && !before[id]) tick();
    build_layout();   // the knob moved

    std::uint32_t b = 0;
    if (s.pressed[SteerL] != s.pressed[SteerR]) b |= s.pressed[SteerL] ? DirLeft : DirRight;
    if (s.pressed[Gas]) b |= bit(Input::ACCEL);
    if (s.pressed[Brake]) b |= bit(Input::BRAKE);
    if (s.pressed[View]) b |= bit(Input::VIEWPOINT);
    if (s.pressed[Pause]) b |= bit(Input::PAUSE);
    if (s.pressed[MenuBtn] || s.pressed[BTriangle]) b |= bit(Input::MENU);
    if (s.pressed[BCross]) b |= Confirm | (gs.need_coin ? bit(Input::COIN) : 0u);
    if (s.pressed[BCircle]) b |= bit(Input::BACK);
    if (s.pressed[BSquare]) b |= bit(Input::VIEWPOINT);
    // Gears, by the gearbox setting: two buttons (low / high), a cabinet shifter
    // (held for low: latched here), or one button that toggles.
    // The menu pad has one gear button, which alternates low / high.
    const bool want_low = s.pressed[ShiftDown] || (s.pressed[BGear] && s.menu_low);
    const bool want_high = s.pressed[ShiftUp] || (s.pressed[BGear] && !s.menu_low);
    switch (s.gear_mode)
    {
    case GEAR_SEPARATE:
        if (want_low) b |= bit(Input::GEAR1);
        if (want_high) b |= bit(Input::GEAR2);
        break;
    case GEAR_PRESS:
        if (want_low) s.low_latched = true;
        if (want_high) s.low_latched = false;
        if (s.low_latched) b |= bit(Input::GEAR1);
        break;
    default:   // one button that toggles (and automatic, where only the menus use it)
        if (gear_pulse) b |= bit(Input::GEAR1);
        break;
    }
    if (stick_on) b |= dir;
    if (!s.queue.empty())
    {
        if (s.phase < PulseOn) b |= s.queue.front();
        if (++s.phase >= PulseOn + PulseOff) { s.queue.pop_front(); s.phase = 0; }
    }

    float alpha = MenuAlpha;
    if (s.layout == Layout::Race)
    {
        const float t = std::min(1.f, float(s.since_go) / float(FadeTicks));
        alpha = RaceAlphaCountdown + (RaceAlphaRacing - RaceAlphaCountdown) * t;
    }
    {
        std::lock_guard lock(draw_mutex);
        shared.layout = s.layout; shared.w = s.w; shared.pressed = s.pressed; shared.alpha = alpha;
    }
    return b;
}

void draw(int W, int H)
{
    if (!active() || W <= 0 || H <= 0) return;
    drawable_aspect.store(float(W) / float(H));
    DrawState d;
    {
        std::lock_guard lock(draw_mutex);
        d = shared;
    }
    static unsigned frames = 0;
    if (trace() && (frames++ % 120) == 0)
        TLOG("[touch] draw %dx%d layout %d context %p\n", W, H, int(d.layout), SDL_GL_GetCurrentContext());
    if (d.layout == Layout::None || !gl_ready()) return;
    if (gl.tex_height != H) { release_textures(); gl.tex_height = H; }

    // Leave the GL state as the game's renderer expects it.
    GLint prev_program = 0, prev_buffer = 0, prev_active = 0, prev_tex = 0, prev_viewport[4]{};
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_program);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_buffer);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glGetIntegerv(GL_VIEWPORT, prev_viewport);
    const GLboolean prev_blend = glIsEnabled(GL_BLEND);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);

    glViewport(0, 0, W, H);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(gl.program);
    if (gl.u_tex >= 0) glUniform1i(gl.u_tex, 0);
    glBindBuffer(GL_ARRAY_BUFFER, gl.vbo);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (const void*)0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (const void*)(2 * sizeof(float)));

    const float h = float(H), A = float(W) / float(H);
    for (int id = 0; id < IdCount; ++id)
    {
        const auto& w = d.w[id];
        if (!w.shown) continue;
        auto& t = gl.tex[id];
        if (!t) t = texture_for(Id(id), int(std::lround(w.w * h)), int(std::lround(w.h * h)));
        if (!t) continue;
        const bool down = d.pressed[id];
        const float scale = down ? 0.92f : 1.f;
        const float a = down ? std::max(0.9f, d.alpha) : d.alpha;
        // Screen heights -> normalised device coordinates (y up).
        const float x0 = (w.cx - w.w * 0.5f * scale) / A * 2.f - 1.f, x1 = (w.cx + w.w * 0.5f * scale) / A * 2.f - 1.f;
        const float y0 = 1.f - (w.cy - w.h * 0.5f * scale) * 2.f, y1 = 1.f - (w.cy + w.h * 0.5f * scale) * 2.f;
        const float v[] = {x0, y0, 0, 0,  x1, y0, 1, 0,  x1, y1, 1, 1,
                           x0, y0, 0, 0,  x1, y1, 1, 1,  x0, y1, 0, 1};
        glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STREAM_DRAW);
        glBindTexture(GL_TEXTURE_2D, t);
        if (gl.u_alpha >= 0) glUniform1f(gl.u_alpha, clamp01(a));
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }

    glBindTexture(GL_TEXTURE_2D, GLuint(prev_tex));
    glActiveTexture(GLenum(prev_active));
    glBindBuffer(GL_ARRAY_BUFFER, GLuint(prev_buffer));
    glUseProgram(GLuint(prev_program));
    glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]);
    if (!prev_blend) glDisable(GL_BLEND);
}

} // namespace cb_touch

#endif // CB_IOS
