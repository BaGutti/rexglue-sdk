/**
 * @file        hid/sdl3/midi_drums.cpp
 * @brief       MIDI drum kits as SDL virtual controllers
 */

#include "hid/sdl3/midi_drums.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <format>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_guid.h>
#include <SDL3/SDL_timer.h>

#include <rex/logging/log_category.h>
#include <rex/types.h>

#include "hid/sdl3/midi_input.h"

namespace rex::hid::sdl3::midi {

namespace {

/**
 * How long a hit holds its button, and how long the button then stays up before the lane's next
 * one: each longer than a frame at 60 FPS, so that a title reading once a frame sees both. A kit
 * sends no release worth keeping (the note's end comes at once).
 */
constexpr u64 kHoldNs = 20'000'000;
constexpr u64 kGapNs = 17'000'000;
/**
 * How long a hit's strength stays, unless the lane is hit again first. The driver keeps a press for
 * a title that reads late, but not an axis: below 50 FPS the strength of some hits was gone with
 * the button's 20 ms before the title read the press.
 */
constexpr u64 kStrengthNs = 100'000'000;
/**
 * Two hits of one lane closer than this are one: a pad's head and rim, two toms on one lane hit
 * together (a flam), a module's double trigger. Nobody plays a lane 33 times a second.
 */
constexpr u64 kSameHitNs = 30'000'000;

constexpr auto kLookEvery = std::chrono::seconds(1);

/**
 * An Xbox 360 Guitar Hero kit's button of each lane, and where the lane's velocity (0 to 127) goes:
 * a stick's axis and its high or low byte. The left stick's click is held at all times, that kit's
 * sign.
 */
struct LanePlace {
  SDL_GamepadButton button;
  int axis;
  int shift;
};
constexpr std::array<LanePlace, kLanes> kPlaces = {{
    {SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_AXIS_LEFTY, 8},             // red: B
    {SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_AXIS_RIGHTX, 0},           // yellow: Y
    {SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_AXIS_RIGHTX, 8},            // blue: X
    {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_AXIS_RIGHTY, 0},  // orange: RB
    {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_AXIS_LEFTY, 0},            // green: A
    {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_AXIS_RIGHTY, 8},   // the pedal: LB
}};

constexpr int kAxes = 4;  // the two sticks: a virtual trigger would rest half pressed
constexpr int kButtons = SDL_GAMEPAD_BUTTON_DPAD_RIGHT + 1;
/** SDL's buttons by their own numbers; the D-pad, Start and Back are there and never pressed. */
constexpr std::string_view kMapping =
    "a:b0,b:b1,x:b2,y:b3,back:b4,start:b6,leftstick:b7,rightstick:b8,leftshoulder:b9,"
    "rightshoulder:b10,dpup:b11,dpdown:b12,dpleft:b13,dpright:b14,leftx:a0,lefty:a1,rightx:a2,"
    "righty:a3,";

/** A kit of the setting: its input and, while it is connected, its virtual controller. */
struct PlayedKit {
  Kit kit;
  Input input;
  std::string name;
  SDL_JoystickID id = 0;
  SDL_Joystick* joystick = nullptr;
  std::string trouble; /**< Why it is not open, as last logged. */

  struct LaneState {
    bool down = false;
    bool waiting = false;
    bool strong = false; /**< Its strength is on its axis. */
    u8 velocity = 0;
    u64 changed_at = 0;
    u64 pressed_at = 0;
    u64 hit_at = 0;
  };
  std::array<LaneState, kLanes> lanes{};
  std::array<int, kAxes> axes{};
  bool sign_held = false;

  /** For the log, written by SDL's thread and read by ours. */
  std::array<std::atomic<u32>, 128> notes{};
  std::array<std::atomic<u8>, 128> strongest{};
  std::array<bool, 128> told{};
  std::atomic<u32> weak{0};
  std::atomic<u32> doubled{0};

  void Hear(u64 now);
  void Play(u64 now);
  /** Puts a lane's strength on its axis, the other lane's of that axis left as it is. */
  void SetStrength(const LanePlace& place, u8 strength);
  /** SDL's update of the virtual controller, with SDL's joysticks locked. */
  static void SDLCALL OnUpdate(void* userdata) {
    auto* kit = static_cast<PlayedKit*>(userdata);
    if (kit->joystick) {
      const u64 now = SDL_GetTicksNS();
      kit->Hear(now);
      kit->Play(now);
    }
  }

  bool Attach();
  void Detach();
  void LogNewNotes();
  void LogTotals() const;
};

void PlayedKit::Hear(u64 now) {
  Hit hit;
  while (input.Take(hit)) {
    notes[hit.note].fetch_add(1, std::memory_order_relaxed);
    if (hit.velocity > strongest[hit.note].load(std::memory_order_relaxed)) {
      strongest[hit.note].store(hit.velocity, std::memory_order_relaxed);
    }
    const Lane lane = kit.lanes[hit.note];
    if (lane >= kLanes) {
      continue;
    }
    if (hit.velocity < kit.least) {
      weak.fetch_add(1, std::memory_order_relaxed);
      continue;
    }
    LaneState& state = lanes[lane];
    if (state.hit_at != 0 && now - state.hit_at < kSameHitNs) {
      doubled.fetch_add(1, std::memory_order_relaxed);
      continue;
    }
    state.hit_at = now;
    state.waiting = true;
    state.velocity = hit.velocity;
  }
}

void PlayedKit::SetStrength(const LanePlace& place, u8 strength) {
  int& axis = axes[static_cast<size_t>(place.axis)];
  axis = (axis & ~(0xFF << place.shift)) | (strength << place.shift);
  // SDL's sticks point down where XInput's point up, and the driver turns them (~value).
  const auto value = static_cast<Sint16>(axis);
  const bool vertical =
      place.axis == SDL_GAMEPAD_AXIS_LEFTY || place.axis == SDL_GAMEPAD_AXIS_RIGHTY;
  SDL_SetJoystickVirtualAxis(joystick, place.axis, vertical ? static_cast<Sint16>(~value) : value);
}

void PlayedKit::Play(u64 now) {
  if (!sign_held) {
    sign_held = SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    // No strength yet on any lane: a vertical stick at SDL's 0 is turned into 0xFFFF, the red, green,
    // orange and pedal lanes all at 255, until that stick's first hit.
    for (const LanePlace& place : kPlaces) {
      SetStrength(place, 0);
    }
  }
  for (size_t lane = 0; lane < kLanes; ++lane) {
    LaneState& state = lanes[lane];
    const LanePlace& place = kPlaces[lane];
    const bool press =
        !state.down && state.waiting && (state.changed_at == 0 || now - state.changed_at >= kGapNs);
    const bool release = state.down && now - state.changed_at >= kHoldNs;
    if (press) {
      // SDL sends an update's axes before its buttons: the strength is there when the press comes.
      SetStrength(place, state.velocity);
      state.strong = true;
      state.waiting = false;
      state.pressed_at = now;
    } else if (state.strong && now - state.pressed_at >= kStrengthNs) {
      SetStrength(place, 0);
      state.strong = false;
    }
    if (!press && !release) {
      continue;
    }
    state.down = press;
    state.changed_at = now;
    SDL_SetJoystickVirtualButton(joystick, place.button, press);
  }
}

bool PlayedKit::Attach() {
  name = kit.input + " (MIDI)";
  lanes = {};
  axes = {};
  sign_held = false;
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_DRUM_KIT;
  desc.naxes = kAxes;
  desc.nbuttons = kButtons;
  desc.name = name.c_str();
  desc.userdata = this;
  desc.Update = &PlayedKit::OnUpdate;
  // Its mapping before anybody asks whether it is a gamepad.
  SDL_LockJoysticks();
  id = SDL_AttachVirtualJoystick(&desc);
  bool attached = id != 0;
  if (attached) {
    char guid[33] = {};
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof(guid));
    std::string mapping_name = name;
    std::ranges::replace(mapping_name, ',', ' ');
    const std::string mapping = std::format("{},{},{}", guid, mapping_name, kMapping);
    attached = SDL_SetGamepadMapping(id, mapping.c_str());
    if (attached) {
      joystick = SDL_OpenJoystick(id);
      attached = joystick != nullptr;
    }
    if (!attached) {
      SDL_DetachVirtualJoystick(id);
      id = 0;
    }
  }
  SDL_UnlockJoysticks();
  return attached;
}

void PlayedKit::Detach() {
  if (id == 0) {
    return;
  }
  SDL_LockJoysticks();
  SDL_CloseJoystick(std::exchange(joystick, nullptr));
  SDL_DetachVirtualJoystick(std::exchange(id, 0));
  SDL_UnlockJoysticks();
}

void PlayedKit::LogNewNotes() {
  for (size_t note = 0; note < notes.size(); ++note) {
    if (told[note] || notes[note].load(std::memory_order_relaxed) == 0) {
      continue;
    }
    told[note] = true;
    REXHID_INFO(
        "[midi] \"{}\": note {} plays {} (velocity {}).", kit.input, note,
        kit.lanes[note] == kNoLane ? std::string_view("nothing") : LaneName(kit.lanes[note]),
        strongest[note].load(std::memory_order_relaxed));
  }
}

void PlayedKit::LogTotals() const {
  std::string text;
  for (size_t note = 0; note < notes.size(); ++note) {
    if (const u32 count = notes[note].load(std::memory_order_relaxed)) {
      text += std::format("{}{} {}x (up to {})", text.empty() ? "" : ", ", note, count,
                          strongest[note].load(std::memory_order_relaxed));
    }
  }
  REXHID_INFO("[midi] \"{}\": notes heard: {}; {} weaker than {}, {} left out as doubles.",
              kit.input, text.empty() ? "none" : text, weak.load(), kit.least, doubled.load());
}

}  // namespace

struct Drums::State {
  std::vector<std::unique_ptr<PlayedKit>> kits;
  std::mutex mutex;
  std::condition_variable wake;
  bool stopping = false;
  std::thread thread;
  std::vector<std::string> last_inputs;
  bool looked = false;

  void Look();
  void Run();
};

void Drums::State::Look() {
  std::vector<std::string> inputs = Inputs();
  if (!looked || inputs != last_inputs) {
    std::string text;
    for (const std::string& input : inputs) {
      text += (text.empty() ? "\"" : ", \"") + input + "\"";
    }
    REXHID_INFO("[midi] MIDI inputs connected: {}.", text.empty() ? "none" : text);
    looked = true;
    last_inputs = inputs;
  }
  for (const std::unique_ptr<PlayedKit>& kit : kits) {
    const bool connected = std::ranges::any_of(
        inputs, [&](const std::string& input) { return SettingName(input) == kit->kit.input; });
    if (kit->id != 0) {
      kit->LogNewNotes();
      if (!connected) {
        REXHID_INFO("[midi] \"{}\" disconnected.", kit->kit.input);
        kit->Detach();
        kit->input.Close();
        kit->LogTotals();
        kit->trouble = "not connected";  // said already
      }
      continue;
    }
    std::string why;
    if (kit->input.Open(kit->kit.input, &why)) {
      if (kit->Attach()) {
        kit->trouble.clear();
        REXHID_INFO(
            "[midi] \"{}\" plays drums as an Xbox 360 Guitar Hero kit, with the keyboard for the "
            "menus (hits weaker than {} left out).",
            kit->kit.input, kit->kit.least);
        continue;
      }
      kit->input.Close();
      why = std::format("SDL took no virtual controller for it: {}", SDL_GetError());
    }
    if (why != kit->trouble) {
      kit->trouble = why;
      REXHID_WARN("[midi] \"{}\" does not play: {}.", kit->kit.input, why);
    }
  }
}

void Drums::State::Run() {
  std::unique_lock lock(mutex);
  while (!stopping) {
    lock.unlock();
    Look();
    lock.lock();
    wake.wait_for(lock, kLookEvery, [this] { return stopping; });
  }
}

Drums::Drums() = default;

Drums::~Drums() {
  Stop();
}

void Drums::Start(std::string_view kits) {
  Stop();
  std::vector<Kit> parsed = ParseKits(kits);
  std::erase_if(parsed, [](const Kit& kit) { return !kit.on; });
  if (parsed.empty()) {
    return;
  }
  state_ = std::make_unique<State>();
  for (Kit& kit : parsed) {
    auto played = std::make_unique<PlayedKit>();
    played->kit = std::move(kit);
    state_->kits.push_back(std::move(played));
  }
  state_->thread = std::thread(&State::Run, state_.get());
}

void Drums::Stop() {
  if (!state_) {
    return;
  }
  {
    std::lock_guard lock(state_->mutex);
    state_->stopping = true;
  }
  state_->wake.notify_all();
  state_->thread.join();
  for (const std::unique_ptr<PlayedKit>& kit : state_->kits) {
    if (kit->id != 0) {
      kit->Detach();
      kit->input.Close();
      kit->LogTotals();
    }
  }
  state_.reset();
}

bool IsKit(SDL_JoystickID id) {
  return SDL_IsJoystickVirtual(id) && SDL_GetJoystickTypeForID(id) == SDL_JOYSTICK_TYPE_DRUM_KIT;
}

}  // namespace rex::hid::sdl3::midi
