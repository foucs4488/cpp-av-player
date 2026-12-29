#pragma once
#include <SDL.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

struct Picture {
    int width, height, stride;
    double pts;
    std::vector<uint8_t> pixels;
};

template<class T, void (*Release)(T**)>
struct ReleaseFF { void operator()(T* p) const { Release(&p); } };
template<class T, void (*Release)(T**)>
using Holder = std::unique_ptr<T, ReleaseFF<T, Release>>;

class Playback {
    using Decoder = Holder<AVCodecContext, avcodec_free_context>;
    Holder<AVFormatContext, avformat_close_input> input;
    Decoder video, audio;
    int vi = -1, ai = -1;
    double origin = 0;
    SDL_AudioDeviceID device = 0;

    // 只有解码线程访问 FFmpeg。主线程在切换时间点之前先等旧线程退出。
    std::thread worker;
    std::atomic<bool> stopping{false};
    std::mutex guard;
    std::condition_variable room;
    std::deque<Picture> frames;
    double audio_end = 0;
    bool audio_started = false; // 仅由主线程控制
    bool finished = false;
    std::exception_ptr failure;

    Decoder open(int index);
    void stop();
    void decode(double start);
public:
    static constexpr unsigned capacity = 12;
    // 统计由解码线程累加，主线程只在 join 后读取。
    size_t decoded = 0, samples = 0, peak = 0;
    double duration = 0;
    explicit Playback(const char* file);
    ~Playback();
    void start(double time, bool paused);
    void pause(bool paused);
    double clock(double fallback);
    bool next(double now, Picture& result);
    bool done();
    void join();
};

