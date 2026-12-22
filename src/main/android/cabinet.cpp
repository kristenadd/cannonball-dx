#include "android/cabinet.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <thread>

#include <fcntl.h>
#include <unistd.h>

#include "engine/oinputs.hpp"
#include "main.hpp"
#include "sdl2/input.hpp"

namespace
{
    // 4 bytes a read: brake, gas (255 at rest, lower = pressed),
    // wheel (0 = full left, 128 = centre, 255 = full right), 0.
    const char* const ANALOG_DEVICE = "/dev/umidokey3";
    // The buttons held: player 1's are a 16-bit little-endian word.
    const char* const BUTTON_DEVICE = "/dev/umidokey";

    // Named by the way the shifter lever moves.
    constexpr int RAW_START      = 0x0020;
    constexpr int RAW_LEVER_UP   = 0x0040;
    constexpr int RAW_VIEW       = 0x0080;
    constexpr int RAW_LIVE       = 0x0200;
    constexpr int RAW_LEVER_DOWN = 0x4000;

    constexpr int WHEEL_CENTRE = 128;
    constexpr int WHEEL_DEAD   = 2;
    constexpr int PEDAL_REST   = 255;

    // START + LIVE held this long quits (game ticks, 30 a second).
    constexpr int QUIT_TICKS = 30;

    std::atomic<int> raw_wheel{WHEEL_CENTRE};
    std::atomic<int> raw_gas{PEDAL_REST};
    std::atomic<int> raw_brake{PEDAL_REST};
    std::atomic<int> raw_buttons{0};
    bool found = false;

    void read_loop(int analog, int buttons)
    {
        for (;;)
        {
            uint8_t b[8];
            if (read(analog, b, sizeof(b)) >= 3)
            {
                raw_brake = b[0];
                raw_gas   = b[1];
                raw_wheel = b[2];
            }
            if (buttons >= 0 && read(buttons, b, sizeof(b)) >= 2)
                raw_buttons = b[0] | (b[1] << 8);
            usleep(4000);
        }
    }

    // Full lock on the cabinet is full lock in the game.
    int steering(int raw)
    {
        int turn = raw - WHEEL_CENTRE;
        if (std::abs(turn) <= WHEEL_DEAD)
            return OInputs::STEERING_CENTRE;
        turn += turn > 0 ? -WHEEL_DEAD : WHEEL_DEAD;

        const int range = OInputs::STEERING_MAX - OInputs::STEERING_CENTRE;
        const int travel = 127 - WHEEL_DEAD;
        return std::clamp(OInputs::STEERING_CENTRE + turn * range / travel,
                          static_cast<int>(OInputs::STEERING_MIN),
                          static_cast<int>(OInputs::STEERING_MAX));
    }

    constexpr uint32_t bit(int press) { return 1u << press; }

    // The frontend menu: shifter = up/down, wheel = change a value,
    // gas or START = accept, brake = back.
    uint32_t menu_keys(int buttons, int wheel, int gas, int brake)
    {
        static int turned = 0;
        const int turn = wheel - WHEEL_CENTRE;
        if (std::abs(turn) < 45)
            turned = 0;
        else if (std::abs(turn) > 64)
            turned = turn > 0 ? 1 : -1;

        uint32_t keys = 0;
        if (buttons & RAW_LEVER_UP)   keys |= bit(Input::UP);
        if (buttons & RAW_LEVER_DOWN) keys |= bit(Input::DOWN);
        if (turned < 0)               keys |= bit(Input::LEFT);
        if (turned > 0)               keys |= bit(Input::RIGHT);
        if (gas > 0x60 || (buttons & RAW_START)) keys |= bit(Input::ACCEPT);
        if (brake > 0x60)             keys |= bit(Input::BACK);
        return keys;
    }

    uint32_t game_keys(int buttons)
    {
        uint32_t keys = 0;
        if (buttons & RAW_START)      keys |= bit(Input::START);
        if (buttons & RAW_LIVE)       keys |= bit(Input::COIN);
        if (buttons & RAW_VIEW)       keys |= bit(Input::VIEWPOINT);
        // As in a car with a sequential shifter, pulling the lever down
        // shifts up and pushing it up shifts down.
        if (buttons & RAW_LEVER_UP)   keys |= bit(Input::GEAR1);   // low
        if (buttons & RAW_LEVER_DOWN) keys |= bit(Input::GEAR2);   // high
        return keys;
    }
}

namespace cabinet
{
    void start()
    {
        input.a_wheel = OInputs::STEERING_CENTRE;
        input.a_accel = 0;
        input.a_brake = 0;

        // SELinux only lets apps with a targetSdkVersion of 25 or lower open these.
        const int analog = open(ANALOG_DEVICE, O_RDONLY | O_CLOEXEC);
        if (analog < 0)
        {
            std::cout << "No cabinet controls (" << ANALOG_DEVICE << ": "
                      << std::strerror(errno) << "): keyboard only" << std::endl;
            return;
        }
        uint8_t b[8];
        if (read(analog, b, sizeof(b)) < 3)
        {
            std::cerr << ANALOG_DEVICE << " gives no wheel and pedal readings: keyboard only" << std::endl;
            close(analog);
            return;
        }
        const int buttons = open(BUTTON_DEVICE, O_RDONLY | O_CLOEXEC);
        if (buttons < 0)
            std::cerr << "Cannot read the cabinet's buttons: " << std::strerror(errno) << std::endl;

        std::cout << "Cabinet controls found: brake " << int(b[0]) << ", gas " << int(b[1])
                  << ", wheel " << int(b[2]) << std::endl;
        found = true;
        std::thread(read_loop, analog, buttons).detach();
    }

    bool present() { return found; }

    void tick()
    {
        if (!found)
            return;

        const int buttons = raw_buttons;
        const int wheel   = raw_wheel;
        // The game's own pedal range (PEDAL_MIN to PEDAL_MAX) leaves slack at
        // both ends, so a pedal that never reaches 0 still gives full throttle.
        const int gas     = PEDAL_REST - raw_gas;
        const int brake   = PEDAL_REST - raw_brake;

        input.gamepad = true;   // an analog selector on the music screen
        input.a_wheel = steering(wheel);
        input.a_accel = gas;
        input.a_brake = brake;

        // A pedal still down from the game must not choose something in the
        // menu, nor a menu choice carry over: wait for the controls to be let go.
        static bool was_menu = false, armed = true;
        const bool in_menu = cannonball::state == cannonball::STATE_MENU;
        if (in_menu != was_menu)
        {
            was_menu = in_menu;
            armed = false;
        }
        const uint32_t keys = in_menu ? menu_keys(buttons, wheel, gas, brake)
                                      : game_keys(buttons);
        if (!keys)
            armed = true;
        input.set_external_keys(armed ? keys : 0);

        static int quit_held = 0;
        const int both = RAW_START | RAW_LIVE;
        quit_held = (buttons & both) == both ? quit_held + 1 : 0;
        if (quit_held >= QUIT_TICKS)
            cannonball::state = cannonball::STATE_QUIT;
    }
}
