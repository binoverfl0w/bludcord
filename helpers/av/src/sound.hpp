// The microphone and everything heard. 48 kHz throughout; heard sound is stereo, the microphone mono.
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "util.hpp"

constexpr int kRate = 48000;
constexpr int kTick = kRate / 100;   // 10 ms, what the echo canceller works in
constexpr int kFrame = kRate / 50;   // 20 ms, what one Opus packet holds

// Something that can be heard. mix() is called on the sound thread and must not wait.
class Source {
  public:
    virtual ~Source() = default;
    // Adds its next `frames` stereo frames to `out`. False: it is over and may be dropped.
    virtual bool mix(float* out, int frames, bool deaf) = 0;
};

// Someone the microphone goes to.
class Talker {
  public:
    virtual ~Talker() = default;
    // One 20 ms Opus packet. `level` is in dB below full scale, 0 to 127.
    virtual void voice(const uint8_t* opus, size_t size, uint32_t time, int level) = 0;
    // The talking stopped; `time` is where the next packet would have been.
    virtual void quiet(uint32_t time) = 0;
};

namespace sound {

enum class Noise { Off, Gentle, Strong };

struct Input {
    std::string device;
    double gain = 100;
    double gate = 0;
    Noise noise = Noise::Strong;
    // open: all of it is sent, whether anyone speaks or not.
    bool echo = true, hold = false, open = false;
};

void add(std::shared_ptr<Source> source);
void remove(const Source* source);
void add_talker(std::shared_ptr<Talker> talker);
void remove_talker(const Talker* talker);

void set_input(const Input& input);
void set_output(const std::string& device, double gain);
// What set_output chose; empty is the system's own.
std::string output_device();
void set_mute(bool on);
void set_deaf(bool on);
void set_talk(bool on);
void set_volume(const std::string& user, double percent);
float volume(const std::string& user);
void set_loss(int percent);  // how much of what we send gets lost, for Opus's own repair

// The user hears what others would hear of them: "hear" takes in what is said, and no call gets it
// meanwhile; "play" plays it back, which also happens by itself after a while; "stop" ends it.
void try_mic(const std::string& what);
// Goes on with that when it is time. Called by the main thread alone, as try_mic() is.
void tend_try();

void record(const std::string& path);
void recorded(bool keep);

void chime(const std::string& what);
// Plays decoded sound once. `deafens`: not heard while deaf.
void play_once(std::vector<float> stereo, float gain, bool deafens);

// How long until what mix() returns now is heard.
int64_t latency_us();

// Opens and closes devices as needed; true while there is something that wants tick() again.
bool tick();
void stop();

// For the devices underneath.
void captured(const float* mono, int frames);
void render(float* stereo, int frames);
void set_latency(int64_t us);

} // namespace sound

// PulseAudio (or PipeWire pretending to be it).
namespace pulse {

struct Device {
    std::string id, name;
};

bool open_in(const std::string& device);
void close_in();
bool open_out(const std::string& device);
void close_out();
// False when the server or the device went away under an open stream.
bool in_good();
bool out_good();
bool devices(std::vector<Device>& inputs, std::vector<Device>& outputs);
void close();  // lets go of the server when nothing is open

// What the sound of a share is taken from.
struct DesktopWish {
    std::string source;  // the share's source: "w:<number>" a window, "m:<number>" a screen
    std::string output;  // the output device bludcord uses; empty is the system's own
};

// Opens the desktop's sound for `wish`, or moves a running one to it. Only a live share's source and
// output are taken; everything else the computer plays is left out. Reads `frames` stereo frames;
// what is missing is silence.
bool open_desktop(const DesktopWish& wish);
void read_desktop(float* stereo, int frames);
void close_desktop();
// Only in a test run: checks the choosing of what a screen share takes; true when all is well.
bool choose_test(std::string& why);

} // namespace pulse
