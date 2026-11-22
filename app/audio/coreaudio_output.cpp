// Akao Sequencer — macOS CoreAudio output backend (`akseq_audio`).
//
// Implements the frozen `akseq::audio::AudioOutput` contract and `refreshAudioStats()` on macOS
// using an `AudioUnit` (`kAudioUnitSubType_HALOutput`). The render callback invokes `RenderFn`
// directly on CoreAudio's real-time audio thread with zero allocations and zero locks.

#include <akseq/audio/audio_output.h>
#include <akseq/audio/audio_stats.h>

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#if !defined(__APPLE__)
#error "coreaudio_output.cpp is for macOS only"
#endif

namespace akseq::audio {
namespace {

AudioDeviceID defaultOutputDeviceId() {
  AudioDeviceID deviceId = kAudioObjectUnknown;
  UInt32 size = sizeof(deviceId);
  AudioObjectPropertyAddress addr{
      kAudioHardwarePropertyDefaultOutputDevice,
      kAudioObjectPropertyScopeGlobal,
      kAudioObjectPropertyElementMain,
  };
  AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, nullptr, &size, &deviceId);
  return deviceId;
}

UInt32 readDeviceBufferFrames(AudioDeviceID deviceId) {
  if (deviceId == kAudioObjectUnknown) return 0;
  UInt32 frames = 0;
  UInt32 size = sizeof(frames);
  AudioObjectPropertyAddress addr{
      kAudioDevicePropertyBufferFrameSize,
      kAudioDevicePropertyScopeOutput,
      kAudioObjectPropertyElementMain,
  };
  if (AudioObjectGetPropertyData(deviceId, &addr, 0, nullptr, &size, &frames) != noErr) return 0;
  return frames;
}

class CoreAudioOutput final : public AudioOutput {
 public:
  CoreAudioOutput() = default;
  ~CoreAudioOutput() override { stop(); }

  CoreAudioOutput(const CoreAudioOutput&) = delete;
  CoreAudioOutput& operator=(const CoreAudioOutput&) = delete;

  bool start(const AudioOutputDesc& desc, RenderFn render, void* user) override {
    stop();
    error_.clear();
    if (render == nullptr) {
      error_ = "CoreAudio: null render callback";
      return false;
    }

    AudioDeviceID deviceId = kAudioObjectUnknown;
    if (!desc.deviceId.empty()) {
      deviceId = static_cast<AudioDeviceID>(std::strtoul(desc.deviceId.c_str(), nullptr, 10));
    }
    if (deviceId == kAudioObjectUnknown || deviceId == 0) {
      deviceId = defaultOutputDeviceId();
    }
    if (deviceId == kAudioObjectUnknown) {
      error_ = "CoreAudio: no default output device found";
      return false;
    }

    AudioComponentDescription compDesc{};
    compDesc.componentType = kAudioUnitType_Output;
    compDesc.componentSubType = kAudioUnitSubType_HALOutput;
    compDesc.componentManufacturer = kAudioUnitManufacturer_Apple;

    AudioComponent comp = AudioComponentFindNext(nullptr, &compDesc);
    if (comp == nullptr) {
      error_ = "CoreAudio: HALOutput AudioComponent not found";
      return false;
    }

    OSStatus err = AudioComponentInstanceNew(comp, &unit_);
    if (err != noErr || unit_ == nullptr) {
      error_ = "CoreAudio: AudioComponentInstanceNew failed (" + std::to_string(err) + ")";
      unit_ = nullptr;
      return false;
    }

    UInt32 enableOut = 1;
    err = AudioUnitSetProperty(unit_, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0,
                               &enableOut, sizeof(enableOut));
    if (err != noErr) {
      error_ = "CoreAudio: EnableIO output failed (" + std::to_string(err) + ")";
      stop();
      return false;
    }

    err = AudioUnitSetProperty(unit_, kAudioOutputUnitProperty_CurrentDevice,
                               kAudioUnitScope_Global, 0, &deviceId, sizeof(deviceId));
    if (err != noErr) {
      error_ = "CoreAudio: CurrentDevice failed (" + std::to_string(err) + ")";
      stop();
      return false;
    }

    if (desc.bufferFrames > 0) {
      UInt32 reqFrames = desc.bufferFrames;
      AudioObjectPropertyAddress bufAddr{
          kAudioDevicePropertyBufferFrameSize,
          kAudioDevicePropertyScopeOutput,
          kAudioObjectPropertyElementMain,
      };
      AudioObjectSetPropertyData(deviceId, &bufAddr, 0, nullptr, sizeof(reqFrames), &reqFrames);
    }

    const unsigned rate = desc.sampleRate > 0 ? desc.sampleRate : 44100u;
    const unsigned channels = desc.channels > 0 ? desc.channels : 2u;

    AudioStreamBasicDescription asbd{};
    asbd.mSampleRate = static_cast<Float64>(rate);
    asbd.mFormatID = kAudioFormatLinearPCM;
    asbd.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    asbd.mBytesPerPacket = channels * 2u;
    asbd.mFramesPerPacket = 1u;
    asbd.mBytesPerFrame = channels * 2u;
    asbd.mChannelsPerFrame = channels;
    asbd.mBitsPerChannel = 16u;

    err = AudioUnitSetProperty(unit_, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0,
                               &asbd, sizeof(asbd));
    if (err != noErr) {
      error_ = "CoreAudio: StreamFormat failed (" + std::to_string(err) + ")";
      stop();
      return false;
    }

    render_ = render;
    user_ = user;
    channels_ = channels;
    sampleRate_.store(rate, std::memory_order_relaxed);
    deviceBufferFrames_.store(readDeviceBufferFrames(deviceId), std::memory_order_relaxed);
    renderedFrames_.store(0, std::memory_order_relaxed);
    lastPeriodFrames_.store(0, std::memory_order_relaxed);

    AURenderCallbackStruct cb{};
    cb.inputProc = &CoreAudioOutput::renderCallback;
    cb.inputProcRefCon = this;
    err = AudioUnitSetProperty(unit_, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input,
                               0, &cb, sizeof(cb));
    if (err != noErr) {
      error_ = "CoreAudio: SetRenderCallback failed (" + std::to_string(err) + ")";
      stop();
      return false;
    }

    err = AudioUnitInitialize(unit_);
    if (err != noErr) {
      error_ = "CoreAudio: AudioUnitInitialize failed (" + std::to_string(err) + ")";
      stop();
      return false;
    }

    err = AudioOutputUnitStart(unit_);
    if (err != noErr) {
      error_ = "CoreAudio: AudioOutputUnitStart failed (" + std::to_string(err) + ")";
      stop();
      return false;
    }

    running_.store(true, std::memory_order_release);
    return true;
  }

  void stop() override {
    running_.store(false, std::memory_order_release);
    if (unit_ != nullptr) {
      AudioOutputUnitStop(unit_);
      AudioUnitUninitialize(unit_);
      AudioComponentInstanceDispose(unit_);
      unit_ = nullptr;
    }
    render_ = nullptr;
    user_ = nullptr;
  }

  [[nodiscard]] bool isRunning() const override { return running_.load(std::memory_order_acquire); }

  [[nodiscard]] std::string lastError() const override { return error_; }

  void fillStats(AudioStats& out) const {
    out.available = true;
    out.running = running_.load(std::memory_order_acquire);
    out.sampleRate = sampleRate_.load(std::memory_order_relaxed);
    out.channels = channels_;
    out.deviceBufferFrames = deviceBufferFrames_.load(std::memory_order_relaxed);
    out.renderedFrames = renderedFrames_.load(std::memory_order_relaxed);
    out.lastPeriodFrames = lastPeriodFrames_.load(std::memory_order_relaxed);
  }

 private:
  static OSStatus renderCallback(void* inRefCon, AudioUnitRenderActionFlags* /*ioActionFlags*/,
                                 const AudioTimeStamp* /*inTimeStamp*/, UInt32 /*inBusNumber*/,
                                 UInt32 inNumberFrames, AudioBufferList* ioData) {
    auto* self = static_cast<CoreAudioOutput*>(inRefCon);
    if (ioData == nullptr || ioData->mNumberBuffers < 1 || ioData->mBuffers[0].mData == nullptr) {
      return noErr;
    }
    auto* out = static_cast<std::int16_t*>(ioData->mBuffers[0].mData);
    if (self->render_ != nullptr && self->running_.load(std::memory_order_acquire)) {
      self->render_(self->user_, out, static_cast<std::size_t>(inNumberFrames));
      self->renderedFrames_.fetch_add(inNumberFrames, std::memory_order_relaxed);
      self->lastPeriodFrames_.store(inNumberFrames, std::memory_order_relaxed);
    } else {
      std::memset(out, 0, static_cast<std::size_t>(inNumberFrames) * self->channels_ * sizeof(std::int16_t));
    }
    return noErr;
  }

  AudioUnit unit_ = nullptr;
  RenderFn render_ = nullptr;
  void* user_ = nullptr;
  unsigned channels_ = 2;
  std::atomic<bool> running_{false};
  std::atomic<unsigned> sampleRate_{0};
  std::atomic<unsigned> deviceBufferFrames_{0};
  std::atomic<std::uint64_t> renderedFrames_{0};
  std::atomic<unsigned> lastPeriodFrames_{0};
  std::string error_;
};

}  // namespace

std::unique_ptr<AudioOutput> createAudioOutput() { return std::make_unique<CoreAudioOutput>(); }

bool refreshAudioStats(AudioOutput* output, AudioStatsFn sink, void* user) {
  AudioStats stats;
  if (auto* ca = dynamic_cast<CoreAudioOutput*>(output)) ca->fillStats(stats);
  if (sink != nullptr) sink(user, stats);
  return true;
}

}  // namespace akseq::audio
