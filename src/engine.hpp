// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>
#include <memory>
#include "voice_display.hpp"
namespace rave93 {
constexpr int preset_count=160;
struct MidiEvent { uint32_t frame; uint8_t status, data1, data2; };
struct Stereo { float left, right; };
// A user sample (Rave Generator 2): int16 PCM, mono or interleaved stereo, played instead of the factory presets.
// The data must stay alive while any voice may still play it (the adapter never frees a loaded sample).
struct ExtSample { const int16_t* pcm=nullptr; uint32_t frames=0; uint8_t channels=1; uint32_t rate=44100; int root=60;
                   int attack=0, release=20, cutoff=100, space=10; };
class Engine {
public:
    Engine();
    ~Engine();
    Engine(const Engine&)=delete;
    Engine& operator=(const Engine&)=delete;
    void prepare(double rate) noexcept;
    void reset() noexcept;
    void setPreset(int index) noexcept;
    void setSample(const ExtSample* s) noexcept;   // nullptr = back to the factory preset
    void setTune(int semitones) noexcept;
    void setLoop(bool on) noexcept;
    void setGain(float linear) noexcept;
    void setOffsets(int cutoff, int attack, int release, int space) noexcept;
    void midi(uint8_t status, uint8_t data1, uint8_t data2) noexcept;
    Stereo next() noexcept;
    void process(float* left, float* right, uint32_t frames,
                 const MidiEvent* events=nullptr, uint32_t count=0) noexcept;
    // Audio-thread-only observational snapshot of held/sustained, non-ended voices.
    VoiceFrame displayVoices() const noexcept;
    static const char* presetName(int index) noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
