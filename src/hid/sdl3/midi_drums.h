/**
 * @file        hid/sdl3/midi_drums.h
 * @brief       MIDI drum kits as SDL virtual controllers (private to the module)
 *
 * Each kit of hid.sdl.midi_drums that is connected is attached to SDL as a virtual joystick of the
 * drum kit type, with the buttons and the velocities of a Guitar Hero kit for the Xbox 360, so that
 * the driver reads it as any controller. It has no buttons for menus: InputSystem puts the
 * keyboard's pad beside it (PadDevice::with_keyboard).
 */

#pragma once

#include <memory>
#include <string_view>

#include <SDL3/SDL_joystick.h>

namespace rex::hid::sdl3::midi {

class Drums {
 public:
  Drums();
  ~Drums();
  Drums(const Drums&) = delete;
  Drums& operator=(const Drums&) = delete;

  /**
   * Starts the thread that looks for the kits once a second, opens them and attaches them. SDL's
   * joysticks must be up until Stop.
   *
   * @param kits The setting's text (ParseKits). Empty: nothing is started.
   */
  void Start(std::string_view kits);
  /** Detaches the kits, closes their inputs and ends the thread. */
  void Stop();

 private:
  struct State;
  std::unique_ptr<State> state_;
};

/** The controller is one of Drums' kits. */
bool IsKit(SDL_JoystickID id);

}  // namespace rex::hid::sdl3::midi
