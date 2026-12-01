// UIKit side of the iPhone / iPad touch controls (src/main/sdl2/touch_controls.hpp):
//  - the safe area (the Dynamic Island / notch side and the home indicator) the
//    controls stay inside;
//  - haptics (iPhone; iPads have no Taptic Engine, so nothing there): the game's
//    rumble as one looping continuous Core Haptics event whose intensity and
//    sharpness follow the two motors, and a light tick when a control is pressed.

#include "sdl2/touch_controls.hpp"
#import <UIKit/UIKit.h>
#import <CoreHaptics/CoreHaptics.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace cb_touch {

Insets safe_area()
{
    Insets out;
    for (UIScene* scene in UIApplication.sharedApplication.connectedScenes) {
        if (![scene isKindOfClass:[UIWindowScene class]]) continue;
        for (UIWindow* window in ((UIWindowScene*)scene).windows) {
            if (window.hidden) continue;
            const CGSize size = window.bounds.size;
            if (size.width < 1 || size.height < 1) continue;
            const UIEdgeInsets e = window.safeAreaInsets;
            out.left = float(e.left / size.width);  out.right = float(e.right / size.width);
            out.top = float(e.top / size.height);   out.bottom = float(e.bottom / size.height);
            return out;
        }
    }
    return out;
}

namespace {
CHHapticEngine* engine = nil;
id<CHHapticAdvancedPatternPlayer> rumble = nil;
CHHapticPattern* tick_pattern = nil;
bool supported = false, checked = false, running = false, playing = false;
float sent_intensity = -1.0f, sent_sharpness = -2.0f;

bool trace() { static const bool on = std::getenv("CB_TOUCH_TRACE") != nullptr; return on; }
void drop() { rumble = nil; running = false; playing = false; sent_intensity = -1.0f; sent_sharpness = -2.0f; }

bool ready()
{
    if (!checked) {
        checked = true;
        supported = CHHapticEngine.capabilitiesForHardware.supportsHaptics;
    }
    if (!supported) return false;
    NSError* error = nil;
    if (!engine) {
        engine = [[CHHapticEngine alloc] initAndReturnError:&error];
        if (!engine) {
            if (trace()) std::fprintf(stderr, "[touch] haptic engine: %s\n", error.localizedDescription.UTF8String);
            supported = false;
            return false;
        }
        engine.playsHapticsOnly = YES;
        engine.autoShutdownEnabled = NO;
        // The system stops the engine in the background and may reset it: start again on the next use.
        engine.stoppedHandler = ^(CHHapticEngineStoppedReason) { drop(); };
        engine.resetHandler = ^{ drop(); };
        CHHapticEvent* e = [[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticTransient parameters:@[
            [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity value:0.45f],
            [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticSharpness value:0.6f]] relativeTime:0];
        tick_pattern = [[CHHapticPattern alloc] initWithEvents:@[e] parameters:@[] error:&error];
    }
    if (!running) {
        if (![engine startAndReturnError:&error]) {
            if (trace()) std::fprintf(stderr, "[touch] haptic start: %s\n", error.localizedDescription.UTF8String);
            return false;
        }
        running = true;
    }
    if (!rumble) {
        CHHapticEvent* e = [[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticContinuous parameters:@[
            [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity value:1.0f],
            [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticSharpness value:0.5f]] relativeTime:0 duration:1.0];
        CHHapticPattern* p = [[CHHapticPattern alloc] initWithEvents:@[e] parameters:@[] error:&error];
        rumble = p ? [engine createAdvancedPlayerWithPattern:p error:&error] : nil;
        if (!rumble) {
            if (trace()) std::fprintf(stderr, "[touch] haptic player: %s\n", error.localizedDescription.UTF8String);
            return false;
        }
        rumble.loopEnabled = YES;
        rumble.loopEnd = 1.0;
    }
    return true;
}
}

void haptics_rumble(float heavy, float light)
{
    heavy = std::clamp(heavy, 0.0f, 1.0f); light = std::clamp(light, 0.0f, 1.0f);
    const float intensity = std::max(heavy, light);
    if (intensity < 0.02f) {
        if (playing && rumble) { [rumble stopAtTime:CHHapticTimeImmediate error:nil]; playing = false; }
        return;
    }
    if (!ready()) return;
    // Heavy motor (impacts): dull; light motor (road): crisper.
    const float sharpness = heavy >= light ? -0.3f : 0.1f;
    NSError* error = nil;
    if (std::fabs(intensity - sent_intensity) > 0.01f || sharpness != sent_sharpness || !playing) {
        [rumble sendParameters:@[
            [[CHHapticDynamicParameter alloc] initWithParameterID:CHHapticDynamicParameterIDHapticIntensityControl value:intensity relativeTime:0],
            [[CHHapticDynamicParameter alloc] initWithParameterID:CHHapticDynamicParameterIDHapticSharpnessControl value:sharpness relativeTime:0]]
            atTime:CHHapticTimeImmediate error:&error];
        sent_intensity = intensity; sent_sharpness = sharpness;
    }
    if (!playing) {
        if ([rumble startAtTime:CHHapticTimeImmediate error:&error]) playing = true;
        else drop();
    }
}

void haptics_tick()
{
    if (!ready() || !tick_pattern) return;
    NSError* error = nil;
    id<CHHapticPatternPlayer> p = [engine createPlayerWithPattern:tick_pattern error:&error];
    [p startAtTime:CHHapticTimeImmediate error:&error];
}

}
