#!/bin/bash
# Download the two face models (OpenCV zoo: YuNet, MIT; SFace, Apache 2.0), check them and
# convert them to TensorFlow Lite for QNX, on the host.
# Usage: tools/fetch_face_models.sh [DEST]        (default ~/qnx_workspace/face_models)
# Makes face_detector.tflite (320 x 320 input) and face_recogniser.tflite (112 x 112), and keeps
# the ONNX originals for prototype/check_faces.py. Needs uv; the first run downloads about
# 600 MB of TensorFlow for the conversion (kept in uv's cache).
set -eu
dest=${1:-${QNX_WORKSPACE:-$HOME/qnx_workspace}/face_models}
mkdir -p "$dest"; cd "$dest"
base=https://media.githubusercontent.com/media/opencv/opencv_zoo/main/models
get() {
    [ -f "$2" ] || curl -fSL -o "$2" "$base/$1/$2"
    echo "$3  $2" | sha256sum -c -
}
get face_detection_yunet face_detection_yunet_2023mar.onnx 8f2383e4dd3cfbb4553ea8718107fc0423210dc964f9f4280604804ed2552fa4
get face_recognition_sface face_recognition_sface_2021dec.onnx 0ba9fbfa01b5270c96627c4ef784da859931e02f04419c829e83484087c34e79
work=$(mktemp -d "${TMPDIR:-/tmp}/face_models.XXXXXX"); trap 'rm -rf "$work"' EXIT
cat > "$work/convert.py" <<'PY'
import os, sys
import numpy as np, onnx, onnxruntime
import onnx2tf
# onnx2tf wants to download a sample picture set for its own checks; any pictures do.
def sample(*a, **k):
    return np.random.default_rng(0).random((20, 128, 128, 3), dtype=np.float32)
for mod in list(sys.modules.values()):
    if getattr(mod, "__name__", "").startswith("onnx2tf") and hasattr(mod, "download_test_image_data"):
        mod.download_test_image_data = sample
from tensorflow.lite.python.interpreter import Interpreter
src, work = sys.argv[1:3]

def convert(path, name):
    onnx2tf.convert(input_onnx_file_path=path, output_folder_path=f"{work}/{name}", verbosity="error")
    out = f"{work}/{name}/{os.path.basename(path)[:-5]}_float32.tflite"
    # the converted model must give what the original gives, output by output
    o = onnxruntime.InferenceSession(path); i = Interpreter(out); i.allocate_tensors()
    shape = o.get_inputs()[0].shape; worst = 0.0
    for seed in range(5):
        x = np.random.default_rng(seed).random((1, 3, shape[2] // 16, shape[3] // 16), dtype=np.float32) * 255
        x = np.kron(x, np.ones((1, 1, 16, 16), np.float32)).astype(np.float32)
        i.set_tensor(i.get_input_details()[0]["index"], x.transpose(0, 2, 3, 1)); i.invoke()
        a = o.run(None, {o.get_inputs()[0].name: x}); b = [i.get_tensor(d["index"]) for d in i.get_output_details()]
        assert [v.shape for v in a] == [v.shape for v in b], "output order changed"
        worst = max([worst] + [float(np.abs(p - q).max()) for p, q in zip(a, b)])
    print(f"{name}: largest output difference from ONNX Runtime {worst:.1e}")
    assert worst < 1e-3, "conversion is not faithful"
    return out

# YuNet is stored for 640 x 640; the network itself takes any multiple of 32.
m = onnx.load(f"{src}/face_detection_yunet_2023mar.onnx")
for v in m.graph.input:
    v.type.tensor_type.shape.dim[2].dim_value = v.type.tensor_type.shape.dim[3].dim_value = 320
del m.graph.value_info[:]
for v in m.graph.output:
    v.type.tensor_type.shape.dim[1].dim_value = (320 // int(v.name.split("_")[1])) ** 2
onnx.save(onnx.shape_inference.infer_shapes(m), f"{work}/yunet320.onnx")
a = convert(f"{work}/yunet320.onnx", "face_detector")
b = convert(f"{src}/face_recognition_sface_2021dec.onnx", "face_recogniser")
os.replace(a, f"{work}/face_detector.tflite"); os.replace(b, f"{work}/face_recogniser.tflite")
PY
uv run --python 3.11 --with onnx2tf==1.26.3 --with tensorflow==2.16.1 --with tf-keras==2.16.0 --with onnx==1.16.1 \
    --with onnxruntime==1.18.1 --with onnx-graphsurgeon --with simple-onnx-processing-tools --with onnxsim==0.4.36 \
    --with 'numpy<2' --with psutil --with ml_dtypes==0.3.2 --with flatbuffers --with ai-edge-litert==1.0.1 --with protobuf==4.25.5 \
    python "$work/convert.py" "$dest" "$work" 2> "$work/log" || { tail -20 "$work/log"; exit 1; }
mv "$work"/face_detector.tflite "$work"/face_recogniser.tflite "$dest/"
ls -l "$dest"
