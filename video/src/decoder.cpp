#include "video/decoder.hpp"

#include <stdexcept>

#include "video/ffmpeg_util.hpp"

extern "C" {
#include <libswscale/swscale.h>
}

namespace video {

Decoder::Decoder(const AVCodecParameters* parameters, int threads) {
    const AVCodec* codec = avcodec_find_decoder(parameters->codec_id);
    if (!codec) throw std::runtime_error("no decoder for this video in our FFmpeg build");
    context_ = avcodec_alloc_context3(codec);
    if (!context_) throw std::runtime_error("out of memory");
    avcodec_parameters_to_context(context_, parameters);
    context_->thread_count = threads;
    context_->flags |= AV_CODEC_FLAG_COPY_OPAQUE;  // a frame carries its packet's `opaque`
    const int err = avcodec_open2(context_, codec, nullptr);
    if (err < 0) {
        avcodec_free_context(&context_);
        throw std::runtime_error("cannot open decoder: " + errorText(err));
    }
}

Decoder::~Decoder() { avcodec_free_context(&context_); }

int Decoder::send(const AVPacket* packet) { return avcodec_send_packet(context_, packet); }

int Decoder::receive(AVFrame* frame) { return avcodec_receive_frame(context_, frame); }

void Decoder::flush() { avcodec_flush_buffers(context_); }

RgbConverter::~RgbConverter() { sws_freeContext(sws_); }

void RgbConverter::convert(const AVFrame* frame, std::vector<std::uint8_t>& rgb) {
    const int w = frame->width, h = frame->height;
    sws_ = sws_getCachedContext(sws_, w, h, static_cast<AVPixelFormat>(frame->format), w, h, AV_PIX_FMT_RGB24,
                                SWS_BICUBIC, nullptr, nullptr, nullptr);
    if (!sws_) throw std::runtime_error("cannot convert this pixel format to RGB");
    rgb.resize(static_cast<std::size_t>(w) * h * 3);
    std::uint8_t* dst[4] = {rgb.data(), nullptr, nullptr, nullptr};
    int dstStride[4] = {w * 3, 0, 0, 0};
    sws_scale(sws_, frame->data, frame->linesize, 0, h, dst, dstStride);
}

}  // namespace video
