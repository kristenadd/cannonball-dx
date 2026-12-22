#pragma once
// Arcade1Up Ridge Racer cabinet controls (Android).
//
// The wheel, pedals and buttons are read from the cabinet's own devices. The
// key events Android makes from the same controls are dropped by the activity
// (CannonBallActivity.java): the wheel also sends Left/Right keys, for example.
//
// Android builds take input from a keyboard and from here, and nothing else.
// Only the wheel steers the car: see OInputs::tick().

namespace cabinet
{
    // Look for the cabinet's devices and start reading them.
    void start();

    // The cabinet's wheel and pedals are present.
    bool present();

    // Pass the controls on to Input. Call once per game tick, before OInputs::tick().
    void tick();
}
