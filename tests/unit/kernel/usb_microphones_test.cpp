/**
 * @file        tests/unit/kernel/usb_microphones_test.cpp
 * @brief       kernel::UsbMicrophones: the order in which a title takes its reads
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "rex_test.h"

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <rex/apu/audio_system.h>
#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/heap.h>
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/types/status.h>
#include <rex/memory/endian.h>

#include "../kernel/kernel_fixture.h"
#include "kernel/title_state.h"
#include "kernel/usb_microphones.h"

using rex::kernel::X_STATUS;

namespace {

constexpr rex::u32 kPackets = 8;
constexpr rex::u32 kReadFrames = kPackets * 48;
/** A word of the test's own past the request block: 1 once the read has ended. */
constexpr rex::u32 kOffsetEnded = 0x40;

/** A microphone that hands over its recording when told to: a count, so that a jump shows. */
struct Counter {
  std::mutex mutex;
  rex::u32 available = 0;
  rex::u16 next = 0;
  rex::MoveOnlyFunction<void()> on_recorded;

  void HandOver(rex::u32 frames) {
    std::lock_guard lock(mutex);
    available += frames;
    if (on_recorded) {
      on_recorded();
    }
  }
};

class CountingRecording final : public rex::apu::IAudioRecording {
 public:
  explicit CountingRecording(Counter& counter) : counter_(counter) {}
  ~CountingRecording() override {
    std::lock_guard lock(counter_.mutex);
    counter_.on_recorded = nullptr;
  }

  rex::u32 GetChannels() const override { return 1; }
  const std::string& GetDeviceName() const override { return name_; }
  rex::u32 GetAvailableFrames() override {
    std::lock_guard lock(counter_.mutex);
    return counter_.available;
  }
  rex::u32 Read(std::span<rex::i16> samples) override {
    std::lock_guard lock(counter_.mutex);
    const auto frames = std::min(counter_.available, static_cast<rex::u32>(samples.size()));
    for (rex::u32 i = 0; i < frames; ++i) {
      samples[i] = static_cast<rex::i16>(counter_.next++);
    }
    counter_.available -= frames;
    return frames;
  }
  void SetRate(rex::u32) override {}

 private:
  Counter& counter_;
  std::string name_ = "counter";
};

/** The fixture's audio system with that microphone. */
class CountingAudio final : public rex::apu::IAudioSystem {
 public:
  CountingAudio(rex::apu::IAudioSystem& audio, Counter& counter)
      : audio_(audio), counter_(counter) {}

  rex::apu::AudioSettings& GetSettings() override { return audio_.GetSettings(); }
  rex::Result<rex::apu::AudioStreamID> OpenStream(
      rex::MoveOnlyFunction<void()> on_frame_played) override {
    return audio_.OpenStream(std::move(on_frame_played));
  }
  void CloseStream(rex::apu::AudioStreamID stream) override { audio_.CloseStream(stream); }
  rex::Result<void> Submit(rex::apu::AudioStreamID stream, rex::apu::AudioFrame frame) override {
    return audio_.Submit(stream, frame);
  }
  bool IsCatchingUp(rex::apu::AudioStreamID stream) const override {
    return audio_.IsCatchingUp(stream);
  }
  rex::u32 GetOutputChannels() const override { return audio_.GetOutputChannels(); }
  rex::u32 GetQueuedFrames() const override { return audio_.GetQueuedFrames(); }
  rex::apu::AudioStats GetStats() const override { return audio_.GetStats(); }
  void SetFocused(bool focused) override { audio_.SetFocused(focused); }
  std::vector<std::string> ListRecordingDevices() override { return {"counter"}; }
  rex::Result<std::unique_ptr<rex::apu::IAudioRecording>> OpenRecording(
      rex::apu::RecordingConfig config) override {
    std::lock_guard lock(counter_.mutex);
    counter_.on_recorded = std::move(config.on_recorded);
    return std::unique_ptr<rex::apu::IAudioRecording>(new CountingRecording(counter_));
  }

 private:
  rex::apu::IAudioSystem& audio_;
  Counter& counter_;
};

/** The completion routine: marks the request as ended. */
void EndRequest(PPCContext& ctx, rex::u8* base) {
  std::atomic_ref<rex::u32>(*reinterpret_cast<rex::u32*>(base + ctx.r3.u32 + kOffsetEnded))
      .store(1, std::memory_order_release);
}

/** A title that keeps two reads and looks at the first one first, as the Guitar Heroes do. */
class TwoReadTitle {
 public:
  TwoReadTitle(rex::kernel::TitleRuntime& runtime, rex::kernel::UsbMicrophones& microphones)
      : memory_(*StateOf(runtime).GetAddressSpace()), microphones_(microphones) {
    routine_ = StateOf(runtime).GetFunctionDispatcher()->AllocateThunk(&EndRequest, 0);
    rex::u32 context = 0;
    REQUIRE(microphones.GetContext(0, &context) ==
            rex::kernel::IUsbMicrophones::Presence::kConnected);
    handle_ = static_cast<rex::u16>(context);
    for (rex::u32& request : requests_) {
      request = memory_.SystemHeapAlloc(0x80 + kReadFrames * 2);
    }
    Ask(requests_[0], 1, 0, 0);
    REQUIRE(WaitForEnd(requests_[0]));
    for (const rex::u32 request : requests_) {
      AskRead(request);
    }
  }

  ~TwoReadTitle() {
    for (const rex::u32 request : requests_) {
      memory_.SystemHeapFree(request);
    }
  }

  /** Takes the reads that have ended, the first one first, and asks for them again. */
  void Look() {
    for (const rex::u32 request : requests_) {
      if (!HasEnded(request)) {
        continue;
      }
      const auto* sound = reinterpret_cast<const rex::u16*>(Block(request) + 0x80);
      heard_.insert(heard_.end(), sound, sound + kReadFrames);
      AskRead(request);
    }
  }

  /** Waits until no more reads end by themselves. */
  void Settle() const {
    int ended = -1;
    for (int quiet = 0; quiet < 5; ++quiet) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      const int now = HasEnded(requests_[0]) + HasEnded(requests_[1]);
      quiet = now == ended ? quiet : 0;
      ended = now;
    }
  }

  const std::vector<rex::u16>& GetHeard() const { return heard_; }

  /** Counts the places where the sound does not go on from the sample before. */
  int CountJumps() const {
    int jumps = 0;
    for (size_t i = 1; i < heard_.size(); ++i) {
      jumps += static_cast<rex::u16>(heard_[i - 1] + 1) != heard_[i];
    }
    return jumps;
  }

 private:
  rex::u8* Block(rex::u32 request) const { return memory_.TranslateVirtual<rex::u8*>(request); }

  bool HasEnded(rex::u32 request) const {
    return std::atomic_ref<rex::u32>(
               *reinterpret_cast<rex::u32*>(Block(request) + kOffsetEnded))
               .load(std::memory_order_acquire) != 0;
  }

  bool WaitForEnd(rex::u32 request) const {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!HasEnded(request) && std::chrono::steady_clock::now() < until) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return HasEnded(request);
  }

  void Ask(rex::u32 request, rex::u16 code, rex::u32 argument, rex::u32 count) {
    rex::u8* block = Block(request);
    std::memset(block, 0, 0x80);
    rex::memory::store_and_swap<rex::u16>(block + 0, code);
    rex::memory::store_and_swap<rex::u16>(block + 2, handle_);
    rex::memory::store_and_swap<rex::u32>(block + 16, routine_);
    rex::memory::store_and_swap<rex::u32>(block + 20, argument);
    rex::memory::store_and_swap<rex::u32>(block + 24, count);
    CHECK(microphones_.Request(request) == rex::kernel::X_STATUS_PENDING);
  }

  void AskRead(rex::u32 request) { Ask(request, 7, request + 0x80, kPackets); }

  rex::kernel::GuestAddressSpace& memory_;
  rex::kernel::UsbMicrophones& microphones_;
  rex::u32 routine_ = 0;
  rex::u16 handle_ = 0;
  std::array<rex::u32, 2> requests_{};
  std::vector<rex::u16> heard_;
};

/** Sets the microphone's settings and returns them to their defaults. */
struct MicrophoneSettings {
  MicrophoneSettings(rex::apu::AudioSettings& audio, bool in_turn) : settings(audio) {
    REQUIRE(settings.usb_microphone_1.Set("counter"));
    REQUIRE(settings.usb_microphone_in_turn.Set(in_turn));
  }
  ~MicrophoneSettings() {
    CHECK(settings.usb_microphone_1.Reset());
    CHECK(settings.usb_microphone_in_turn.Reset());
  }
  rex::apu::AudioSettings& settings;
};

/** Sings for a second to a device of 10 ms periods; the title looks twice after each. */
std::pair<int, size_t> Sing(bool in_turn) {
  rex::test::KernelFixture fixture;
  Counter counter;
  CountingAudio audio(fixture.GetAudio(), counter);
  const MicrophoneSettings settings(audio.GetSettings(), in_turn);
  rex::kernel::UsbMicrophones microphones(fixture.GetRuntime(), audio);
  REQUIRE(microphones.Setup());
  TwoReadTitle title(fixture.GetRuntime(), microphones);
  // On a guest thread: a read may end on the one that asks for the next.
  fixture.RunOnGuestThread([&](rex::test::Caller&) {
    for (int period = 0; period < 100; ++period) {
      counter.HandOver(480);
      title.Settle();
      title.Look();
      title.Settle();
      title.Look();
    }
  });
  microphones.Shutdown();
  return {title.CountJumps(), title.GetHeard().size()};
}

}  // namespace

REX_TEST_CASE("USB microphone reads that end together reach a title in turn", "[kernel][apu]") {
  const auto [jumps, frames] = Sing(true);
  CHECK(jumps == 0);
  // All of the second but what is still in the reads and the recording.
  CHECK(frames >= 48000 - 480 - 2 * kReadFrames);
}

REX_TEST_CASE("USB microphone reads end as they are recorded by default", "[kernel][apu]") {
  // Two reads end together every 40 ms, and this title takes them the wrong way round: three jumps.
  const auto [jumps, frames] = Sing(false);
  CHECK(jumps >= 70);
  CHECK(frames >= 48000 - 480 - 2 * kReadFrames);
}
