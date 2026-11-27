// pose_still: run the two BlazePose models (detector, then landmarks) on one still frame
// with TensorFlow Lite on QNX, and print the 33 body landmarks in picture coordinates.
//
// Step 5 of PLAN.md: proof that TFLite cross-built for QNX x86_64 loads and runs both
// models. The steps around the models follow MediaPipe's pose graphs (anchor decoding,
// weighted non-maximum suppression, region of interest from the hip and body-size
// keypoints, crop and rotate, heat-map refinement, projection back to the picture). Not
// done yet, and needed for the real pipeline: tracking from the previous frame's landmarks.
//
// Usage: pose_still DETECTOR.tflite LANDMARKS.tflite FRAME.ppm [--threads N] [--repeat N] [--dump DIR]
//   FRAME.ppm  binary PPM (P6, 8-bit RGB)
//   --dump     write input and output tensors as raw float32 files, for comparison on the host
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <sys/neutrino.h>
#include <sys/syspage.h>

#include "tensorflow/lite/delegates/xnnpack/xnnpack_delegate.h"
#include "tensorflow/lite/interpreter.h"
#include "tensorflow/lite/kernels/register.h"
#include "tensorflow/lite/model.h"

namespace {

const float kPi = 3.14159265358979323846f;

struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> rgb;
};

// Region of interest in picture pixels; rot in radians, clockwise positive as in MediaPipe.
struct Roi {
    float cx, cy, w, h, rot;
};

struct Detection {
    float score;
    float xmin, ymin, xmax, ymax;  // normalised to the detector's square input
    float kx[4], ky[4];            // 0 mid hip, 1 full-body size and rotation, 2 mid shoulder, 3 upper body
};

double now_ms() {
    static const double per_ms = SYSPAGE_ENTRY(qtime)->cycles_per_sec / 1000.0;
    return ClockCycles() / per_ms;
}

bool read_ppm(const char* path, Image& im) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    char magic[3] = {0};
    int maxval = 0;
    bool ok = fscanf(f, "%2s", magic) == 1 && strcmp(magic, "P6") == 0;
    int vals[3], n = 0;
    while (ok && n < 3) {
        int c = fgetc(f);
        if (c == '#') { while (c != '\n' && c != EOF) c = fgetc(f); continue; }
        if (c == EOF) { ok = false; break; }
        if (isspace(c)) continue;
        ungetc(c, f);
        ok = fscanf(f, "%d", &vals[n++]) == 1;
    }
    if (ok) {
        fgetc(f);  // the single whitespace byte after maxval
        im.w = vals[0]; im.h = vals[1]; maxval = vals[2];
        ok = im.w > 0 && im.h > 0 && maxval == 255;
    }
    if (ok) {
        im.rgb.resize(static_cast<size_t>(im.w) * im.h * 3);
        ok = fread(im.rgb.data(), 1, im.rgb.size(), f) == im.rgb.size();
    }
    fclose(f);
    return ok;
}

void dump(const std::string& dir, const char* name, const float* data, size_t count) {
    if (dir.empty()) return;
    std::ofstream out(dir + "/" + name, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(count * sizeof(float)));
}

// Sample the region of interest into a tw x th RGB float tensor, bilinear, black outside the
// picture. Same geometry as MediaPipe's ImageToTensor on the OpenCV path: tensor corner (0,0)
// maps to the region's corner, with no half-pixel shift.
void warp_to_tensor(const Image& im, const Roi& roi, int tw, int th, float lo, float hi, float* out) {
    const float c = std::cos(roi.rot), s = std::sin(roi.rot);
    const float scale = (hi - lo) / 255.0f;
    auto px = [&](int x, int y, int ch) -> float {
        if (x < 0 || y < 0 || x >= im.w || y >= im.h) return 0.0f;
        return im.rgb[(static_cast<size_t>(y) * im.w + x) * 3 + ch];
    };
    for (int j = 0; j < th; ++j) {
        for (int i = 0; i < tw; ++i) {
            const float dx = (static_cast<float>(i) / tw - 0.5f) * roi.w;
            const float dy = (static_cast<float>(j) / th - 0.5f) * roi.h;
            const float sx = roi.cx + c * dx - s * dy;
            const float sy = roi.cy + s * dx + c * dy;
            const int x0 = static_cast<int>(std::floor(sx)), y0 = static_cast<int>(std::floor(sy));
            const float fx = sx - x0, fy = sy - y0;
            for (int ch = 0; ch < 3; ++ch) {
                const float v = (1 - fy) * ((1 - fx) * px(x0, y0, ch) + fx * px(x0 + 1, y0, ch)) +
                                fy * ((1 - fx) * px(x0, y0 + 1, ch) + fx * px(x0 + 1, y0 + 1, ch));
                *out++ = lo + v * scale;
            }
        }
    }
}

// Anchor centres for the 224x224 pose detector: strides 8, 16, 32, 32, 32, two anchors per
// cell and layer, layers with equal stride merged, fixed anchor size (so only centres matter).
std::vector<std::pair<float, float>> make_anchors() {
    const int strides[5] = {8, 16, 32, 32, 32};
    std::vector<std::pair<float, float>> anchors;
    for (int layer = 0; layer < 5;) {
        int last = layer, per_cell = 0;
        while (last < 5 && strides[last] == strides[layer]) { per_cell += 2; ++last; }
        const int cells = (224 + strides[layer] - 1) / strides[layer];
        for (int y = 0; y < cells; ++y)
            for (int x = 0; x < cells; ++x)
                for (int a = 0; a < per_cell; ++a)
                    anchors.emplace_back((x + 0.5f) / cells, (y + 0.5f) / cells);
        layer = last;
    }
    return anchors;
}

float iou(const Detection& a, const Detection& b) {
    const float ix = std::fmin(a.xmax, b.xmax) - std::fmax(a.xmin, b.xmin);
    const float iy = std::fmin(a.ymax, b.ymax) - std::fmax(a.ymin, b.ymin);
    if (ix <= 0 || iy <= 0) return 0.0f;
    const float inter = ix * iy;
    const float uni = (a.xmax - a.xmin) * (a.ymax - a.ymin) + (b.xmax - b.xmin) * (b.ymax - b.ymin) - inter;
    return uni > 0 ? inter / uni : 0.0f;
}

// Decode the detector's raw output and return the strongest detection after weighted
// non-maximum suppression (score threshold 0.5, overlap threshold 0.3). count is the number
// of candidates above the score threshold.
bool best_detection(const float* boxes, const float* scores, const std::vector<std::pair<float, float>>& anchors,
                    Detection& best, int& count) {
    std::vector<Detection> found;
    for (size_t i = 0; i < anchors.size(); ++i) {
        float raw = std::fmin(100.0f, std::fmax(-100.0f, scores[i]));
        const float score = 1.0f / (1.0f + std::exp(-raw));
        if (score < 0.5f) continue;
        const float* b = boxes + i * 12;
        Detection d;
        d.score = score;
        const float xc = b[0] / 224.0f + anchors[i].first, yc = b[1] / 224.0f + anchors[i].second;
        const float w = b[2] / 224.0f, h = b[3] / 224.0f;
        d.xmin = xc - w / 2; d.xmax = xc + w / 2; d.ymin = yc - h / 2; d.ymax = yc + h / 2;
        for (int k = 0; k < 4; ++k) {
            d.kx[k] = b[4 + 2 * k] / 224.0f + anchors[i].first;
            d.ky[k] = b[5 + 2 * k] / 224.0f + anchors[i].second;
        }
        found.push_back(d);
    }
    count = static_cast<int>(found.size());
    if (found.empty()) return false;
    const Detection* top = &found[0];
    for (const Detection& d : found)
        if (d.score > top->score) top = &d;
    Detection sum{};
    float total = 0;
    for (const Detection& d : found) {
        if (iou(d, *top) <= 0.3f) continue;
        total += d.score;
        sum.xmin += d.xmin * d.score; sum.ymin += d.ymin * d.score;
        sum.xmax += d.xmax * d.score; sum.ymax += d.ymax * d.score;
        for (int k = 0; k < 4; ++k) { sum.kx[k] += d.kx[k] * d.score; sum.ky[k] += d.ky[k] * d.score; }
    }
    best.score = top->score;
    best.xmin = sum.xmin / total; best.ymin = sum.ymin / total;
    best.xmax = sum.xmax / total; best.ymax = sum.ymax / total;
    for (int k = 0; k < 4; ++k) { best.kx[k] = sum.kx[k] / total; best.ky[k] = sum.ky[k] / total; }
    return true;
}

struct Model {
    std::unique_ptr<tflite::FlatBufferModel> model;
    std::unique_ptr<tflite::Interpreter> interp;
    TfLiteDelegate* xnnpack = nullptr;
    double load_ms = 0;

    bool load(const char* path, int threads) {
        const double t0 = now_ms();
        model = tflite::FlatBufferModel::BuildFromFile(path);
        if (!model) return false;
        tflite::ops::builtin::BuiltinOpResolverWithoutDefaultDelegates resolver;
        if (tflite::InterpreterBuilder(*model, resolver)(&interp) != kTfLiteOk || !interp) return false;
        TfLiteXNNPackDelegateOptions opts = TfLiteXNNPackDelegateOptionsDefault();
        opts.num_threads = threads;
        xnnpack = TfLiteXNNPackDelegateCreate(&opts);
        if (!xnnpack || interp->ModifyGraphWithDelegate(xnnpack) != kTfLiteOk) return false;
        if (interp->AllocateTensors() != kTfLiteOk) return false;
        load_ms = now_ms() - t0;
        return true;
    }
    // Output tensor with the given number of elements (the models' output order is not relied on).
    const float* output(size_t elements) const {
        for (int idx : interp->outputs()) {
            const TfLiteTensor* t = interp->tensor(idx);
            if (t->type == kTfLiteFloat32 && t->bytes == elements * sizeof(float)) return t->data.f;
        }
        return nullptr;
    }
    // Run once, then `repeat` more times; returns the first time and the mean of the repeats.
    bool run(int repeat, double& first_ms, double& mean_ms) {
        double t0 = now_ms();
        if (interp->Invoke() != kTfLiteOk) return false;
        first_ms = now_ms() - t0;
        t0 = now_ms();
        for (int i = 0; i < repeat; ++i)
            if (interp->Invoke() != kTfLiteOk) return false;
        mean_ms = repeat > 0 ? (now_ms() - t0) / repeat : first_ms;
        return true;
    }
    ~Model() {
        interp.reset();
        if (xnnpack) TfLiteXNNPackDelegateDelete(xnnpack);
    }
};

const char* kNames[33] = {
    "nose", "left_eye_inner", "left_eye", "left_eye_outer", "right_eye_inner", "right_eye", "right_eye_outer",
    "left_ear", "right_ear", "mouth_left", "mouth_right", "left_shoulder", "right_shoulder", "left_elbow",
    "right_elbow", "left_wrist", "right_wrist", "left_pinky", "right_pinky", "left_index", "right_index",
    "left_thumb", "right_thumb", "left_hip", "right_hip", "left_knee", "right_knee", "left_ankle", "right_ankle",
    "left_heel", "right_heel", "left_foot_index", "right_foot_index"};

float sigmoid(float v) { return 1.0f / (1.0f + std::exp(-v)); }

// Heat-map refinement as in MediaPipe (RefineLandmarksFromHeatmap, 7x7 window): replace the
// regressed position by the confidence-weighted mean position in the landmark's 64x64 heat
// map around it, if the peak confidence there is at least 0.5. x and y are fractions of the crop.
bool refine_from_heatmap(const float* heatmap, int landmark, float& x, float& y) {
    const int size = 64, channels = 39, reach = 3;
    const int col = static_cast<int>(x * size), row = static_cast<int>(y * size);
    if (col < 0 || row < 0 || col >= size || row >= size) return false;
    float sum = 0, peak = 0, wx = 0, wy = 0;
    for (int r = std::max(0, row - reach); r < std::min(size, row + reach + 1); ++r) {
        for (int c = std::max(0, col - reach); c < std::min(size, col + reach + 1); ++c) {
            const float conf = sigmoid(heatmap[(r * size + c) * channels + landmark]);
            sum += conf; peak = std::max(peak, conf); wx += c * conf; wy += r * conf;
        }
    }
    if (peak < 0.5f || sum <= 0) return false;
    x = wx / size / sum;
    y = wy / size / sum;
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: %s DETECTOR.tflite LANDMARKS.tflite FRAME.ppm [--threads N] [--repeat N] [--dump DIR]\n", argv[0]);
        return 2;
    }
    int threads = 2, repeat = 5;
    std::string dump_dir;
    for (int i = 4; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--threads")) threads = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--repeat")) repeat = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--dump")) dump_dir = argv[i + 1];
    }

    Image im;
    if (!read_ppm(argv[3], im)) { fprintf(stderr, "cannot read PPM (P6, 8-bit) %s\n", argv[3]); return 1; }
    printf("frame: %dx%d, threads: %d, repeats: %d\n", im.w, im.h, threads, repeat);

    Model det, lmk;
    if (!det.load(argv[1], threads)) { fprintf(stderr, "cannot load detector model %s\n", argv[1]); return 1; }
    if (!lmk.load(argv[2], threads)) { fprintf(stderr, "cannot load landmark model %s\n", argv[2]); return 1; }
    printf("model load: detector %.1f ms, landmarks %.1f ms\n", det.load_ms, lmk.load_ms);

    // 1. Detector: whole picture, letterboxed into 224x224, values in [-1, 1].
    const float side = static_cast<float>(im.w > im.h ? im.w : im.h);
    const Roi whole{im.w / 2.0f, im.h / 2.0f, side, side, 0.0f};
    double t0 = now_ms();
    warp_to_tensor(im, whole, 224, 224, -1.0f, 1.0f, det.interp->typed_input_tensor<float>(0));
    const double det_prep_ms = now_ms() - t0;
    dump(dump_dir, "det_input.f32", det.interp->typed_input_tensor<float>(0), 224 * 224 * 3);
    double det_first = 0, det_mean = 0;
    if (!det.run(repeat, det_first, det_mean)) { fprintf(stderr, "detector inference failed\n"); return 1; }
    const float* boxes = det.output(2254 * 12);
    const float* scores = det.output(2254);
    if (!boxes || !scores) { fprintf(stderr, "unexpected detector outputs\n"); return 1; }
    dump(dump_dir, "det_boxes.f32", boxes, 2254 * 12);
    dump(dump_dir, "det_scores.f32", scores, 2254);
    printf("detector: prepare %.1f ms, first run %.1f ms, mean of %d runs %.1f ms\n", det_prep_ms, det_first, repeat, det_mean);

    Detection d;
    int candidates = 0;
    if (!best_detection(boxes, scores, make_anchors(), d, candidates)) {
        printf("no person detected (no anchor scored 0.5 or more)\n");
        return 3;
    }
    // Undo the letterbox: detector coordinates are fractions of the padded square.
    const float pad_x = (side - im.w) / 2.0f, pad_y = (side - im.h) / 2.0f;
    float kx[4], ky[4];
    for (int k = 0; k < 4; ++k) { kx[k] = d.kx[k] * side - pad_x; ky[k] = d.ky[k] * side - pad_y; }
    printf("detection: score %.3f from %d candidates, box x %.0f..%.0f y %.0f..%.0f px, mid hip (%.0f, %.0f)\n",
           d.score, candidates, d.xmin * side - pad_x, d.xmax * side - pad_x, d.ymin * side - pad_y,
           d.ymax * side - pad_y, kx[0], ky[0]);

    // 2. Region of interest: centred on the mid hip, sized from the body-size keypoint,
    //    rotated so the hip-to-size-keypoint line points up, enlarged by 1.25.
    const float dist = std::hypot(kx[1] - kx[0], ky[1] - ky[0]);
    float rot = kPi / 2 - std::atan2(-(ky[1] - ky[0]), kx[1] - kx[0]);
    rot -= 2 * kPi * std::floor((rot + kPi) / (2 * kPi));
    const Roi roi{kx[0], ky[0], 2 * dist * 1.25f, 2 * dist * 1.25f, rot};
    printf("region of interest: centre (%.1f, %.1f), side %.1f px, rotation %.2f deg\n", roi.cx, roi.cy, roi.w,
           roi.rot * 180 / kPi);

    // 3. Landmark model: the region cropped and rotated into 256x256, values in [0, 1].
    t0 = now_ms();
    warp_to_tensor(im, roi, 256, 256, 0.0f, 1.0f, lmk.interp->typed_input_tensor<float>(0));
    const double lmk_prep_ms = now_ms() - t0;
    dump(dump_dir, "lmk_input.f32", lmk.interp->typed_input_tensor<float>(0), 256 * 256 * 3);
    double lmk_first = 0, lmk_mean = 0;
    if (!lmk.run(repeat, lmk_first, lmk_mean)) { fprintf(stderr, "landmark inference failed\n"); return 1; }
    const float* raw = lmk.output(195);
    const float* presence = lmk.output(1);
    const float* world = lmk.output(117);
    const float* heatmap = lmk.output(64 * 64 * 39);
    if (!raw || !presence || !world || !heatmap) { fprintf(stderr, "unexpected landmark outputs\n"); return 1; }
    dump(dump_dir, "lmk_landmarks.f32", raw, 195);
    dump(dump_dir, "lmk_presence.f32", presence, 1);
    dump(dump_dir, "lmk_world.f32", world, 117);
    printf("landmarks: prepare %.1f ms, first run %.1f ms, mean of %d runs %.1f ms\n", lmk_prep_ms, lmk_first, repeat, lmk_mean);
    printf("pose presence score: %.3f\n", presence[0]);

    // 4. Refine each landmark from its heat map, then project from the crop back to the picture.
    const float c = std::cos(roi.rot), s = std::sin(roi.rot);
    std::vector<float> out(33 * 5);
    int refined = 0;
    printf("%-3s %-17s %9s %9s %9s %6s %6s\n", "#", "landmark", "x_px", "y_px", "z", "vis", "pres");
    for (int i = 0; i < 33; ++i) {
        const float* p = raw + i * 5;
        float fx = p[0] / 256.0f, fy = p[1] / 256.0f;
        refined += refine_from_heatmap(heatmap, i, fx, fy);
        const float lx = (fx - 0.5f) * roi.w, ly = (fy - 0.5f) * roi.h;
        const float x = roi.cx + c * lx - s * ly, y = roi.cy + s * lx + c * ly;
        const float z = p[2] / 256.0f * roi.w / im.w;  // same scale as normalised x, as in MediaPipe
        const float vis = sigmoid(p[3]), pres = sigmoid(p[4]);
        out[i * 5] = x / im.w; out[i * 5 + 1] = y / im.h; out[i * 5 + 2] = z; out[i * 5 + 3] = vis; out[i * 5 + 4] = pres;
        printf("%-3d %-17s %9.1f %9.1f %9.4f %6.3f %6.3f\n", i, kNames[i], x, y, z, vis, pres);
    }
    printf("refined from heat map: %d of 33 landmarks\n", refined);
    dump(dump_dir, "landmarks_norm.f32", out.data(), out.size());
    return 0;
}
