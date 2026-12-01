#pragma once
// iPhone / iPad touch controls (not on visionOS). Shown while no game
// controller is connected; same look and layout as the outrun2-decomp iOS port.
//
// The touches are read from SDL's finger state once per game tick and turned
// into the game's ordinary inputs (Input::presses), so nothing else in the game
// needs to know about them:
//  - race (car driving in, the countdown and the race): steering arrows, gas
//    and brake pedals, gear down / up (hidden with automatic gears), change
//    view, pause and menu. Opaque during the countdown, fading to translucent
//    once the race runs (GO);
//  - everywhere else (attract mode, music select, name entry, the menus): a
//    joystick (left) works as the D-pad (held: repeats) and the face buttons sit
//    in a diamond (right: Cross start / accept, Circle back, Square change
//    view, Triangle menu) with a small gear button above (low / high: the
//    music select's car colour); elsewhere on the screen a swipe is a D-pad
//    press and a tap is Cross.
//
// CB_IOS_TOUCH=0 turns them off (a screen tap opens the menu again);
// CB_IOS_TOUCH=2 shows them even with a controller (testing). CB_TOUCH_TRACE
// logs the touches to stderr.

#include "apple_platform.hpp"

#if CB_IOS
#include <cstdint>

namespace cb_touch {

enum class Layout { None, Race, Menu };

// What the game is doing, given each game tick.
struct GameState
{
    Layout layout = Layout::None;
    bool   racing = false;      // the race clock runs (after GO): controls fade
    int    gear_mode = 0;       // config.controls.gear (GEAR_AUTO hides the gear buttons)
    bool   gear_high = false;   // the car's current gear
    bool   haptics = true;      // a light tick on presses
    bool   need_coin = false;   // no credit and no free play: Cross also inserts a coin
};

// Touch play is available (not turned off by CB_IOS_TOUCH=0).
bool enabled();
// The controls show only while no game controller is connected.
void set_controller_connected(bool connected);
bool active();

// Once per game tick, on the main thread: reads the fingers and returns the
// held inputs as a bit mask (1u << Input::presses).
std::uint32_t sample(const GameState& state);

// Draws the controls over the finished frame with OpenGL ES, in the drawable's
// pixels, just before it is presented (any thread holding the GL context).
void draw(int drawable_width, int drawable_height);

// Haptics while the touch controls are active (touch_ios.mm; iPhone only, iPads
// have no Taptic Engine): the game's two rumble motors 0..1, and a light tick.
void haptics_rumble(float heavy, float light);
void haptics_tick();

// The window's safe area as fractions of the screen (touch_ios.mm).
struct Insets { float left{}, right{}, top{}, bottom{}; };
Insets safe_area();

}
#endif
