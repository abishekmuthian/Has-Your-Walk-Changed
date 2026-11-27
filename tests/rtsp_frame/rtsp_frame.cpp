// rtsp_frame: open an RTSP camera stream or a recorded file with FFmpeg on QNX, decode
// H.264 video, and save one frame as a PPM picture.
//
// Step 6 of PLAN.md: proof that a minimal FFmpeg cross-built for QNX x86_64 connects to the
// Tapo cameras and decodes their video. It prints an MD5 for every decoded frame in the
// layout of FFmpeg's "framemd5" output, so a decode on QNX can be compared with a decode of
// the same file on the host: H.264 decoding is exact, the sums must be equal.
//
// Usage: rtsp_frame SOURCE OUT.ppm [--frames N] [--threads N] [--udp] [--quiet]
//   SOURCE     a file (Matroska, MP4, raw H.264), or "-" to read an rtsp:// address from
//              standard input. The address holds the camera's user name and password, so it
//              is never taken from the command line (visible in pidin) and never printed.
//   OUT.ppm    binary PPM (P6, 8-bit RGB) of the last decoded frame
//   --frames   how many frames to decode (default 1)
//   --threads  decoder threads (default 1; 0 lets FFmpeg choose)
//   --udp      RTP over UDP; the default is RTP inside the RTSP TCP connection
//   --quiet    no line per frame
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/md5.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include "video/ffmpeg_util.hpp"

namespace {

using Clock = std::chrono::steady_clock;

double ms_since(Clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

using video::errorText;
using video::maskCredentials;

// Give up on a camera that stops answering: FFmpeg asks this during blocking network calls.
Clock::time_point g_deadline;
int past_deadline(void*) { return Clock::now() > g_deadline; }

// MD5 of the picture as FFmpeg's rawvideo/framemd5 lays it out: planes one after another,
// no row padding.
std::string frame_md5(const AVFrame* f, std::vector<uint8_t>& scratch) {
    auto fmt = static_cast<AVPixelFormat>(f->format);
    int size = av_image_get_buffer_size(fmt, f->width, f->height, 1);
    if (size <= 0) return "?";
    scratch.resize(size);
    av_image_copy_to_buffer(scratch.data(), size, f->data, f->linesize, fmt, f->width, f->height, 1);
    uint8_t sum[16];
    av_md5_sum(sum, scratch.data(), size);
    char hex[33];
    for (int i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02x", sum[i]);
    return hex;
}

bool write_ppm(const char* path, const AVFrame* f) {
    SwsContext* sws = sws_getContext(f->width, f->height, static_cast<AVPixelFormat>(f->format),
                                     f->width, f->height, AV_PIX_FMT_RGB24, SWS_BILINEAR,
                                     nullptr, nullptr, nullptr);
    if (!sws) return false;
    std::vector<uint8_t> rgb(static_cast<size_t>(f->width) * f->height * 3);
    uint8_t* dst[4] = {rgb.data(), nullptr, nullptr, nullptr};
    int dst_stride[4] = {f->width * 3, 0, 0, 0};
    sws_scale(sws, f->data, f->linesize, 0, f->height, dst, dst_stride);
    sws_freeContext(sws);
    FILE* out = fopen(path, "wb");
    if (!out) return false;
    fprintf(out, "P6\n%d %d\n255\n", f->width, f->height);
    bool ok = fwrite(rgb.data(), 1, rgb.size(), out) == rgb.size();
    return fclose(out) == 0 && ok;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: rtsp_frame SOURCE|- OUT.ppm [--frames N] [--threads N] [--udp] [--quiet]\n");
        return 2;
    }
    std::string source = argv[1];
    const char* out_path = argv[2];
    int want = 1, threads = 1;
    bool udp = false, quiet = false;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc) want = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--threads") && i + 1 < argc) threads = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--udp")) udp = true;
        else if (!strcmp(argv[i], "--quiet")) quiet = true;
        else { fprintf(stderr, "unknown option: %s\n", argv[i]); return 2; }
    }
    if (want < 1) want = 1;

    bool from_stdin = source == "-";
    if (from_stdin && !std::getline(std::cin, source)) {
        fprintf(stderr, "no address on standard input\n");
        return 2;
    }
    while (!source.empty() && strchr(" \t\r\n", source.back())) source.pop_back();
    bool live = source.rfind("rtsp://", 0) == 0;
    if (live && !from_stdin) {
        fprintf(stderr, "give the camera address on standard input (SOURCE \"-\"), not on the command line\n");
        return 2;
    }

    setvbuf(stdout, nullptr, _IOLBF, 0);  // whole lines, also when FFmpeg warns on stderr
    video::useMaskedLogging();
    av_log_set_level(AV_LOG_WARNING);
    avformat_network_init();
    printf("%s, source: %s\n", av_version_info(), maskCredentials(source).c_str());

    AVFormatContext* fmt = avformat_alloc_context();
    fmt->interrupt_callback.callback = past_deadline;
    g_deadline = Clock::now() + std::chrono::seconds(20);
    AVDictionary* opts = nullptr;
    if (live) {
        av_dict_set(&opts, "rtsp_transport", udp ? "udp" : "tcp", 0);
        av_dict_set(&opts, "timeout", "10000000", 0);  // socket timeout, microseconds
    }
    auto t_open = Clock::now();
    int err = avformat_open_input(&fmt, source.c_str(), nullptr, &opts);
    av_dict_free(&opts);
    if (err < 0) { fprintf(stderr, "cannot open source: %s\n", errorText(err).c_str()); return 1; }
    double open_ms = ms_since(t_open);
    auto t_info = Clock::now();
    if ((err = avformat_find_stream_info(fmt, nullptr)) < 0) {
        fprintf(stderr, "cannot read stream information: %s\n", errorText(err).c_str());
        return 1;
    }
    double info_ms = ms_since(t_info);

    const AVCodec* codec = nullptr;
    int vs = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (vs < 0 || !codec) { fprintf(stderr, "no video stream this build can decode\n"); return 1; }
    for (unsigned i = 0; i < fmt->nb_streams; i++)
        if (static_cast<int>(i) != vs) fmt->streams[i]->discard = AVDISCARD_ALL;
    AVStream* st = fmt->streams[vs];
    AVCodecContext* dec = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(dec, st->codecpar);
    dec->thread_count = threads;
    if ((err = avcodec_open2(dec, codec, nullptr)) < 0) {
        fprintf(stderr, "cannot open decoder: %s\n", errorText(err).c_str());
        return 1;
    }
    printf("container: %s, streams: %u, open %.0f ms, stream information %.0f ms\n",
           fmt->iformat->name, fmt->nb_streams, open_ms, info_ms);
    printf("video: %s (%s), %dx%d, %s, stream rate %.3f fps, time base %d/%d, decoder threads %d\n",
           codec->name, avcodec_profile_name(dec->codec_id, dec->profile), dec->width, dec->height,
           av_get_pix_fmt_name(dec->pix_fmt), av_q2d(st->avg_frame_rate), st->time_base.num,
           st->time_base.den, dec->thread_count);

    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    AVFrame* last = av_frame_alloc();
    std::vector<uint8_t> scratch;
    int got = 0, packets = 0, no_pts = 0, backward = 0;
    double decode_ms = 0, decode_max_ms = 0;
    int64_t first_pts = AV_NOPTS_VALUE, last_pts = AV_NOPTS_VALUE;
    auto t_first = Clock::now();
    bool draining = false;
    if (!quiet) printf("#frame  pts  pts_seconds  type  md5\n");
    while (got < want) {
        g_deadline = Clock::now() + std::chrono::seconds(10);
        if (!draining) {
            err = av_read_frame(fmt, pkt);
            if (err < 0) draining = true;  // end of file: get the frames still inside the decoder
            else if (pkt->stream_index != vs) { av_packet_unref(pkt); continue; }
        }
        auto t0 = Clock::now();
        err = avcodec_send_packet(dec, draining ? nullptr : pkt);
        if (!draining) { av_packet_unref(pkt); packets++; }
        if (err < 0 && err != AVERROR_EOF) {
            fprintf(stderr, "decoder refused a packet: %s\n", errorText(err).c_str());
            if (draining) break;
            continue;
        }
        int before = got;
        while (got < want && (err = avcodec_receive_frame(dec, frame)) >= 0) {
            if (got == 0) printf("first frame after %.0f ms\n", ms_since(t_first));
            if (frame->pts == AV_NOPTS_VALUE) {
                no_pts++;
            } else {
                if (first_pts == AV_NOPTS_VALUE) first_pts = frame->pts;
                if (last_pts != AV_NOPTS_VALUE && frame->pts <= last_pts) backward++;
                last_pts = frame->pts;
            }
            if (!quiet)
                printf("%d  %lld  %.3f  %c  %s\n", got, static_cast<long long>(frame->pts),
                       frame->pts == AV_NOPTS_VALUE ? -1.0 : frame->pts * av_q2d(st->time_base),
                       av_get_picture_type_char(frame->pict_type), frame_md5(frame, scratch).c_str());
            got++;
            av_frame_unref(last);
            av_frame_move_ref(last, frame);
        }
        double ms = ms_since(t0);
        decode_ms += ms;
        if (ms > decode_max_ms) decode_max_ms = ms;
        if (draining && got == before) break;
    }
    double wall_ms = ms_since(t_first);

    if (got == 0) { fprintf(stderr, "no frame decoded from %d packets\n", packets); return 1; }
    double span = first_pts != AV_NOPTS_VALUE ? (last_pts - first_pts) * av_q2d(st->time_base) : 0;
    printf("decoded %d frames from %d packets in %.0f ms; inside the decoder %.1f ms, %.2f ms per frame, "
           "slowest call %.1f ms\n", got, packets, wall_ms, decode_ms, decode_ms / got, decode_max_ms);
    printf("frame times: first to last %.3f s, %d frames without a time, %d steps not forward\n",
           span, no_pts, backward);
    if (!write_ppm(out_path, last)) { fprintf(stderr, "cannot write %s\n", out_path); return 1; }
    printf("saved %s (%dx%d)\n", out_path, last->width, last->height);

    av_frame_free(&last);
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&dec);
    avformat_close_input(&fmt);
    return got == want ? 0 : 3;
}
