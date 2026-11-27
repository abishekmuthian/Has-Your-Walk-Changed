// H.264 (or any codec in our FFmpeg build) from compressed packets to frames, and frames to
// 8-bit RGB. Shared by tests/pose_clip (files) and apps/capture (live camera packets).
#pragma once

#include <cstdint>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
}

struct SwsContext;

namespace video {

class Decoder {
public:
    // Throws std::runtime_error if the codec is not in this build or does not open. Each
    // frame gets the `opaque` value of the packet it came from.
    explicit Decoder(const AVCodecParameters* parameters, int threads = 1);
    ~Decoder();
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    // nullptr asks for the frames still inside the decoder (end of stream). Returns FFmpeg's
    // result: 0, AVERROR(EAGAIN) (receive frames first), AVERROR_EOF or an error.
    int send(const AVPacket* packet);
    // 0 and a frame in `frame`, AVERROR(EAGAIN) (send more), AVERROR_EOF or an error.
    int receive(AVFrame* frame);
    // Forget all reference pictures, e.g. after packets were dropped.
    void flush();
    int width() const { return context_->width; }
    int height() const { return context_->height; }

private:
    AVCodecContext* context_ = nullptr;
};

// Frame to packed 8-bit RGB with libswscale. Bicubic, as OpenCV's reader asks for, so the
// pictures match the host's byte for byte (PLAN.md, "Pose pipeline on QNX").
class RgbConverter {
public:
    RgbConverter() = default;
    ~RgbConverter();
    RgbConverter(const RgbConverter&) = delete;
    RgbConverter& operator=(const RgbConverter&) = delete;

    // Resizes `rgb` to width * height * 3. Throws std::runtime_error if the pixel format
    // cannot be converted.
    void convert(const AVFrame* frame, std::vector<std::uint8_t>& rgb);

private:
    SwsContext* sws_ = nullptr;
};

}  // namespace video
