#ifndef XIAOZHI_CLI_MCP_LED_H
#define XIAOZHI_CLI_MCP_LED_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace xzcli {

// Lighting scenes, mapped from the device state machine by the app. Kept as a
// dedicated enum (rather than reusing DeviceState) so the MCP module stays
// decoupled from the core. The LED driver (Phicomm R1 multi_leds) only renders
// a static color written to /sys/class/leds/multi_leds0/led_color; all the
// dynamic effects (breathing, per-scene brightness) are produced in software
// by writing a smooth sequence of values from a dedicated thread.
enum class LedScene : uint8_t {
    kOff,        // LED off (0x000000)
    kIdle,       // connected, standby: very dim breathing (night-friendly, no blue)
    kNotConnected, // not connected to the server: medium red breathing
    kListening,  // wake word heard, mic streaming: breathing driven by mic level
    kSpeaking,   // assistant speaking (TTS): breathing driven by TTS audio level
    kMusic,      // music playback: breathing driven by music level
    kPrompting,  // device-side wake prompt playing ("在的")
};

const char* LedSceneName(LedScene s);

// RMS level of mono int16 PCM normalized to 0.0-1.0. Used by the app to drive
// the LED level input for the speaking/music scenes.
float PcmRmsLevel01(const int16_t* data, size_t samples);

// LED controller interface. MCP / web / app depend only on this interface; the
// concrete implementation (sysfs) is provided by the factory (dependency
// injection). A dedicated thread inside the implementation performs software
// breathing by writing a smooth sequence of colors to the driver.
class ILedController {
public:
    virtual ~ILedController() = default;

    // True when the device has a controllable LED (the R1's multi_leds). On the
    // Linux dev host there is no such sysfs node and this is false.
    virtual bool Available() const = 0;

    // Master switch. Disabling turns the LED off immediately and remembers the
    // last scene/color so re-enabling restores it. Returns false if unavailable.
    virtual bool SetEnabled(bool enabled) = 0;
    virtual bool Enabled() const = 0;

    // Switch to the given automatic scene (state-driven). Called by the app on
    // every device state transition. Returns false if the LED is unavailable.
    virtual bool ApplyScene(LedScene scene) = 0;

    // Real-time activity level (0.0-1.0): the mic level while listening, the
    // playback level while speaking/music. Drives the breathing peak of the
    // level-driven scenes. Thread-safe; any thread (capture/decode) may call.
    virtual void SetLevel(float level01) = 0;

    // Manual override used by the web UI as a test means: breathe around the
    // given color with peak brightness `brightness_pct` (0-100). 0 (or
    // rgb==0x000000) turns the LED off. Returns false if the LED is unavailable.
    virtual bool SetManual(uint32_t rgb, int brightness_pct) = 0;

    // Return to automatic (state-driven) behavior.
    virtual bool SetAuto() = 0;

    // Current manual-mode parameters (used to change just the color or just the
    // brightness while preserving the other). Valid in auto mode too: they hold
    // the last manual values. Thread-safe.
    virtual uint32_t ManualRgb() const = 0;
    virtual int ManualBrightness() const = 0;
    virtual bool Auto() const = 0;

    // Current LED state as a JSON object for /api/led:
    //   {"available":true,"enabled":true,"mode":"auto","scene":"idle",
    //    "color":"FFB878","brightness":5}
    virtual std::string StatusJson(LedScene current_scene) const = 0;

    // Stop the breathing thread (called at shutdown, before the LED is turned
    // off). Must be called from a thread that is not the breathing thread.
    virtual void Shutdown() = 0;
};

// Factory. On every platform this returns a SysfsLedController; it reports
// Available()=false when the R1's sysfs node does not exist (Linux dev host).
// Ownership transfers to the caller.
std::unique_ptr<ILedController> CreateLedController();

}  // namespace xzcli

#endif  // XIAOZHI_CLI_MCP_LED_H
