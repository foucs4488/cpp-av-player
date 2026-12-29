#include "media.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
constexpr int rate = 48000;
constexpr int bytes_per_sample = 4; // 立体声，每声道 16 位
void check(int result) {
    if (result >= 0) return;
    char buf[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(result, buf, sizeof(buf));
    throw std::runtime_error(buf);
}
}

Playback::Decoder Playback::open(int index) {
    if (index < 0) return {};
    auto* stream = input->streams[index];
    auto* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec) throw std::runtime_error("Unsupported codec");
    Decoder ctx(avcodec_alloc_context3(codec));
    if (!ctx) throw std::bad_alloc();
    check(avcodec_parameters_to_context(ctx.get(), stream->codecpar));
    ctx->pkt_timebase = stream->time_base;
    check(avcodec_open2(ctx.get(), codec, nullptr));
    return ctx;
}

Playback::Playback(const char* file) {
    AVFormatContext* raw = nullptr;
    // 只读取本地文件。
    AVDictionary* options = nullptr;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    int status = avformat_open_input(&raw, file, nullptr, &options);
    av_dict_free(&options);
    check(status);
    input.reset(raw);
    check(avformat_find_stream_info(raw, nullptr));
    if (raw->start_time != AV_NOPTS_VALUE) origin = double(raw->start_time) / AV_TIME_BASE;
    if (raw->duration > 0) duration = double(raw->duration) / AV_TIME_BASE;
    vi = av_find_best_stream(raw, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    ai = av_find_best_stream(raw, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (vi < 0 && ai < 0) throw std::runtime_error("No audio or video stream");
    video = open(vi);
    audio = open(ai);
    if (audio) {
        SDL_AudioSpec spec{};
        spec.freq = rate;
        spec.format = AUDIO_S16SYS;
        spec.channels = 2;
        spec.samples = 1024;
        device = SDL_OpenAudioDevice(nullptr, 0, &spec, nullptr, 0);
        if (!device) throw std::runtime_error(SDL_GetError());
    }
}

Playback::~Playback() {
    stop();
    if (device) SDL_CloseAudioDevice(device);
}

void Playback::join() { if (worker.joinable()) worker.join(); }

void Playback::stop() {
    {
        std::lock_guard<std::mutex> lock(guard);
        stopping = true;
    }
    room.notify_all();
    join();
}

void Playback::pause(bool paused) {
    // 首个音频块到达它的播放时间前，让设备保持暂停。
    if (device && (paused || audio_started)) SDL_PauseAudioDevice(device, paused ? 1 : 0);
}

void Playback::start(double time, bool paused) {
    const bool restarting = worker.joinable();
    stop();
    pause(true);
    if (device) SDL_ClearQueuedAudio(device);
    frames.clear();
    if (restarting || time > 0) {
        const int64_t target = std::llround((origin + time) * AV_TIME_BASE);
        check(av_seek_frame(input.get(), -1, target, AVSEEK_FLAG_BACKWARD));
        if (video) avcodec_flush_buffers(video.get());
        if (audio) avcodec_flush_buffers(audio.get());
    }
    audio_end = time;
    audio_started = false;
    stopping = false;
    finished = false;
    failure = nullptr;
    worker = std::thread([this, time] {
        try {
            decode(time);
        } catch (...) {
            std::lock_guard<std::mutex> lock(guard);
            failure = std::current_exception();
        }
        std::lock_guard<std::mutex> lock(guard);
        finished = true;
    });
    pause(paused);
}

double Playback::clock(double fallback) {
    std::lock_guard<std::mutex> lock(guard);
    // 音频队尾时间减去尚在 SDL 队列中的采样时长。无音轨或队列为空时用稳态时钟。
    const auto queued = device ? SDL_GetQueuedAudioSize(device) : 0;
    if (!queued) return fallback;
    const double head = audio_end - double(queued) / (rate * bytes_per_sample);
    if (!audio_started) {
        // 音轨可能晚于画面开始。等待期间仍按主线程时钟取视频帧，
        // 不阻塞解码器，也不重复补入视频已播放时段的静音。
        if (fallback < head) return fallback;
        audio_started = true;
        SDL_PauseAudioDevice(device, 0);
    }
    return head;
}

bool Playback::next(double now, Picture& out) {
    std::lock_guard<std::mutex> lock(guard);
    if (frames.empty() || frames.front().pts > now + 0.002) return false;
    out = std::move(frames.front());
    frames.pop_front();
    room.notify_one();
    return true;
}

bool Playback::done() {
    std::lock_guard<std::mutex> lock(guard);
    if (failure) std::rethrow_exception(failure);
    return finished && frames.empty() && (!device || !SDL_GetQueuedAudioSize(device));
}

void Playback::decode(double start) {
    Holder<AVPacket, av_packet_free> packet(av_packet_alloc());
    Holder<AVFrame, av_frame_free> frame(av_frame_alloc());
    if (!packet || !frame) throw std::bad_alloc();
    std::unique_ptr<SwsContext, decltype(&sws_freeContext)> scaler(nullptr, sws_freeContext);
    Holder<SwrContext, swr_free> resampler;
    double next_video = start, next_audio = start;
    double period = 1.0 / 30;
    if (video) {
        auto fps = av_guess_frame_rate(input.get(), input->streams[vi], nullptr);
        if (fps.num > 0 && fps.den > 0) period = double(fps.den) / fps.num;
    }

    auto push_video = [&](double pts) {
        next_video = pts + period;
        if (pts + 0.0001 < start) return; // 跳过关键帧至目标时间之间的预滚内容
        const int w = frame->width, h = frame->height;
        if (w <= 0 || h <= 0 || int64_t(w) * h > 3840 * 2160)
            throw std::runtime_error("Invalid or oversized video frame");
        const int stride = (4 * w + 63) & ~63;
        Picture pic{w, h, stride, pts, std::vector<uint8_t>(size_t(stride) * h + 64)};
        scaler.reset(sws_getCachedContext(scaler.release(), w, h, AVPixelFormat(frame->format),
            w, h, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr));
        if (!scaler) throw std::runtime_error("Video conversion unavailable");
        uint8_t* dst[] = {pic.pixels.data(), nullptr, nullptr, nullptr};
        int strides[] = {stride, 0, 0, 0};
        check(sws_scale(scaler.get(), frame->data, frame->linesize, 0, h, dst, strides));
        std::unique_lock<std::mutex> lock(guard);
        room.wait(lock, [&] { return stopping || frames.size() < capacity; });
        if (stopping) return;
        frames.emplace_back(std::move(pic));
        peak = std::max(peak, frames.size());
        ++decoded;
    };

    auto push_audio = [&](const uint8_t** data, int count, double pts) {
        const int max_out = swr_get_out_samples(resampler.get(), count);
        check(max_out);
        std::vector<uint8_t> pcm(size_t(max_out) * bytes_per_sample);
        auto* dst = pcm.data();
        const int n = swr_convert(resampler.get(), &dst, max_out, data, count);
        check(n);
        if (!n) return false;
        next_audio = pts + double(n) / rate;
        // 跳转落在一个音频块中间时，只丢弃目标之前的采样。
        const int skip = int(std::clamp(std::ceil((start - pts) * rate), 0.0, double(n)));
        if (skip == n) return true;
        while (!stopping && SDL_GetQueuedAudioSize(device) >= rate * bytes_per_sample / 2)
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        if (stopping) return false;
        std::lock_guard<std::mutex> lock(guard);
        if (SDL_QueueAudio(device, dst + bytes_per_sample * skip, (n - skip) * bytes_per_sample))
            throw std::runtime_error(SDL_GetError());
        audio_end = next_audio;
        samples += n - skip;
        return true;
    };

    auto submit = [&](int index, AVPacket* p) {
        auto* codec = index == vi ? video.get() : audio.get();
        check(avcodec_send_packet(codec, p));
        while (!stopping) {
            int r = avcodec_receive_frame(codec, frame.get());
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) break;
            check(r);
            const auto ts = frame->best_effort_timestamp;
            const double pts = ts == AV_NOPTS_VALUE ? (index == vi ? next_video : next_audio)
                : ts * av_q2d(input->streams[index]->time_base) - origin;
            if (index == vi) {
                push_video(pts);
            } else {
                if (!resampler) {
                    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
                    SwrContext* raw = nullptr;
                    int rc = swr_alloc_set_opts2(&raw, &stereo, AV_SAMPLE_FMT_S16, rate,
                        &frame->ch_layout, AVSampleFormat(frame->format), frame->sample_rate, 0, nullptr);
                    resampler.reset(raw);
                    check(rc);
                    check(swr_init(raw));
                }
                std::vector<const uint8_t*> planes;
                const int n = av_sample_fmt_is_planar(AVSampleFormat(frame->format))
                    ? frame->ch_layout.nb_channels : 1;
                for (int i = 0; i < n; ++i) planes.push_back(frame->extended_data[i]);
                const auto delay = swr_get_delay(resampler.get(), rate);
                push_audio(planes.data(), frame->nb_samples, pts - double(delay) / rate);
            }
            av_frame_unref(frame.get());
        }
    };

    while (!stopping) {
        int rc = av_read_frame(input.get(), packet.get());
        if (rc == AVERROR_EOF) break;
        check(rc);
        const int index = packet->stream_index;
        if (index == vi || index == ai) submit(index, packet.get());
        av_packet_unref(packet.get());
    }
    if (!stopping && video) submit(vi, nullptr);
    if (!stopping && audio) submit(ai, nullptr);
    while (!stopping && resampler && push_audio(nullptr, 0, next_audio)) {}
}

