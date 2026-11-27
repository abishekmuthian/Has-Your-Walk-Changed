# Has Your Walk Changed?

*Each Person's Walk, Compared to Their Own Baseline, on QNX*

A walking monitor that runs on **QNX 8.0** in a QEMU virtual machine (x86_64). QNX reads live
H.264 video from an ordinary indoor camera over RTSP. It finds the moments when someone walks
across the room side-on and recognises who it is by face. For each crossing it measures
walking speed, stride time, stance share and double-support share. Each person's walking
speed is then compared with **that person's own baseline**, separately for each walking
direction. A small web dashboard served from QNX shows the trend.

All the processing (video decoding, pose estimation, face recognition, gait analysis and
scoring) happens on QNX. Video, faces and names never leave the device.

It reports a wellness trend. It is not a medical device and does not diagnose anything.

## How it uses QNX

Everything in the pipeline is built with the QNX SDP 8.0 toolchain and runs as QNX processes on
the QNX 8.0 image. The QNX-specific parts:

| Where | QNX feature | What to look at |
|---|---|---|
| `apps/resmgr/resmgr.cpp` (`gait-resmgr`) | **Resource manager**: `dispatch_create`, `resmgr_attach` with `_RESMGR_FLAG_DIR`, `iofunc_open`/`iofunc_read_verify`/`iofunc_write_verify`, own `io_open`, `io_read` (including `_IO_XTYPE_READDIR`), `io_write`, `io_devctl`, `io_notify` handlers | `ls -l /dev/gait` lists `status`, `people`, `scores`, `p5`, `p5.trend`, `p5.ppm`, `ctl`. `cat /dev/gait/status` and `cat /dev/gait/scores` work with ordinary tools. Each file's text is made when the file is opened, so every reader sees one consistent version |
| `apps/resmgr/gait_resmgr.hpp`, `apps/analyse/analyse.cpp` | **`devctl()`** with a custom command, `DCMD_GAIT_SEGMENT`: `gait-analyse` hands each analysed segment to `gait-resmgr`, which is the only writer of the people data | `sendSegment()` in `gait_resmgr.hpp` |
| `apps/resmgr/resmgr.cpp`, `tests/notify_wait/` | **`iofunc_notify`/`iofunc_notify_trigger`**: `select()` or `ionotify()` on `/dev/gait/scores` wakes when a score has changed | `notify_wait /dev/gait/scores 60` blocks until the next change |
| `apps/dashboard/dashboard.cpp` (`gait-dashboard`) | **Message-passing priority inheritance**: the dashboard runs at priority 9, and its reads of `/dev/gait` are QNX messages, so `gait-resmgr` serves them at the dashboard's priority | The page stays responsive while `gait-analyse` fills both CPUs |
| `apps/capture/capture.cpp` (`gait-capture`) | **Real-time thread scheduling** (`pthread_setschedparam`): the RTSP reader thread at `SCHED_FIFO` 30, the person detector at `SCHED_RR` 10, the segment writer at `SCHED_RR` 9. **Frame times from the QNX monotonic clock** (`CLOCK_MONOTONIC`, `clock_nanosleep` for replay), because the camera's own timestamps jump | `pidin -P gait-capture` shows the threads and their priorities. Every frame's QNX arrival time is in the segment's `.csv` |
| `apps/analyse/analyse.cpp` (`gait-analyse`) | Priority 8, below every capture thread, so analysis never takes the CPU from recording | Recording was measured with 0 dropped frames while analysis ran at full load |
| `apps/capture/capture.cpp` | **qnx6 file system**: the disk guard uses `statvfs`, and calls `sync()` before checking again, because qnx6 shows freed space only after its next snapshot | `freeMb()`, `deleteOldestAnalysed()` |
| `apps/gait-run.sh` | Supervision on the image: four loops (`gait-resmgr` first), each restarting its program 5 s after it exits, with back-off; QNX `pidin` and `slay` | Kill `gait-resmgr` with `slay -s KILL gait-resmgr`: `/dev/gait` is back within about 5 s |
| `tools/build_tflite_qnx.sh`, `cmake/tflite_qnx.cmake` | **TensorFlow Lite 2.16.1 with XNNPACK** cross-built for QNX x86_64 from the `qnx-ports/build-files` port | Pose model outputs on QNX are bit-identical to the same models on Linux |
| `tools/build_ffmpeg_qnx.sh`, `cmake/ffmpeg_qnx.cmake` | **FFmpeg 8.0** cross-built for QNX with the H.264 decoder (the published QNX package has it disabled), RTSP and swscale | A recorded clip decodes on QNX to the same MD5 as on Linux, frame for frame (`tests/rtsp_frame`) |
| `pose/`, `face/` | MediaPipe's video-mode pose landmarker (MediaPipe has no QNX build) and YuNet and SFace face models, all running on TFLite on QNX | 31 to 37 frames per second for pose in the 2-CPU VM (`tests/pose_clip`) |
| `tools/qnx_vm.sh` | **QEMU image** built with `mkqnximage --type=qemu` (512 MB `/data`), booted headless under KVM | `tools/qnx_vm.sh build`, `start`, `ip` |
| `tools/qnx_cut_camera.sh` | **pf in io-sock**, QNX's network stack, for fault injection: it blocks only the camera's RTSP port to simulate a camera outage | `gait-capture` notices after 10 s, closes the open segment and resumes by itself |
| `tests/smoke/hello_qnx.c` | Native message passing: `ChannelCreate`, `ConnectAttach`, `MsgSendPulse`, `MsgReceivePulse` | The first toolchain check on the image |
| `cmake/qnx800-x86_64.toolchain.cmake`, `CMakePresets.json` | The QNX SDP 8.0 compilers (`qcc`/`q++`, `gcc_ntox86_64`) as a CMake toolchain | `cmake --preset qnx-x86_64` |

**Why QNX: gait is timing.** A stride takes about 1.4 s, and the changes worth reporting are a
few percent of it, tens of milliseconds. The camera's own timestamps jump forwards and backwards
by about 400 ms, so they can't be used. Every frame's time is instead the moment it arrived at
QNX, and that time is only as good as the scheduling of the thread that reads it. On QNX the
reader runs at `SCHED_FIFO` 30, above everything else. It stamps each frame as it arrives, even
while the pose analysis keeps both CPUs busy: measured at every frame, about 1,500 a minute, 0
dropped.

From those arrival times each recording gets its real frame rate. The camera changed from 25 to
29.8 fps one night, and counting frames at 25 fps would have made every stride 19% too long.
Timing inside QEMU cannot support hard latency figures, so none are given. The rest of what QNX
gives the device:

- **Process isolation:** capture, analysis, the people data and the web page are four
  processes. Killing any one of them, including the owner of `/dev/gait`, does not stop the
  others, and the supervisor brings it back.
- **One owner of the private data**, exposed through the path name space instead of shared
  files.
- **Priorities** that keep the camera reader ahead of everything else on a 2-CPU machine.
- **On-device privacy:** faces and names never leave the image.
- **Crash-safe storage:** the VM was powered off hard three times, and the recorder resumed each
  time with nothing half-written.

`gait-core/`, `people/` and `dashboard/` are plain C++17 on purpose. Their unit tests run on the
Linux host and on QNX, and QNX's results are compared with a Python reference. This is how two
QNX-specific behaviours were found and handled: QNX's `strtod` and `printf("%a")` differ from
glibc.

Planned but not built: supervision by `slm` (the image is built without it, `mkqnximage`'s default,
so `gait-run.sh` is a shell loop), a boot image that starts the monitor by itself, a security
policy (`secpol`), shared-memory frame transport, and kernel tracing.

## What's new here

- **A gait method for the walks a home actually has.** Clinical gait tests use long corridors;
  a living room gives about five side-on steps. So instead of one long walk, many short
  crossings are pooled, per person, per walking direction (which cancels the camera's
  left/right bias) and per kind of walk (single crossings are 29 to 37% faster than long spells
  of walking).
- **Each person compared only with themselves.** Changes are judged against the person's own
  range and against published sizes of a meaningful change (about 0.05 and 0.10 m/s), never
  against clinical cut-offs that short indoor paths cannot be compared with.
- **Passive.** Nobody walks on request and nobody labels anything. People are told apart by
  face on the device and named afterwards in the dashboard.
- **QNX's path name space as the app's data model.** People, scores and trends are files under
  `/dev/gait`, owned by one resource manager. The dashboard is just another client, with no more
  rights than a shell, and a refused command comes back with the owner's reason.
- **On-device AI that measures its own error.** The pose and face models run on TensorFlow Lite
  on QNX. Before a number is shown, the pipeline's own error is measured on QNX by re-running the
  same recordings with invisible changes to the frames. Walking speed moves by 0.2 to 0.3%, so it
  is shown. Stride-to-stride variability moves by more than the effect it would have to detect,
  so it is hidden.

## Built during the hackathon

This repository was started on Nov 16, 2026, during the submission period, and everything in
it was written then:

- the QNX build and the image workflow
- the TFLite and FFmpeg cross-builds
- the C++ pose pipeline on TFLite
- continuous capture
- crossing detection and the gate that decides which crossings count
- face recognition
- the per-person baselines and score
- the `/dev/gait` resource manager
- the dashboard
- the host tools and the Python reference used to check the C++

The gait-event method (zero-phase Butterworth filter, spline gap filling, heel strikes and
toe-offs from the foot-hip signal) follows C.-S. Hii et al., "Automated Gait Analysis Based on
a Marker-Free Pose Estimation Model", *Sensors* 23 (2023), 6489, with the paper's thresholds
unchanged. The idea of pooling many short crossings per walking direction, and the score
rules, are new here.

## Target and toolchain

| | |
|---|---|
| OS | **QNX SDP 8.0** (QNX 8.0.0 target image) |
| Target | **x86_64 QEMU** virtual machine, built with `mkqnximage --type=qemu --arch=x86_64`, run under KVM with 2 CPUs. No hardware board |
| Toolchain | QNX SDP 8.0 `qcc`/`q++` (GCC 12.2.0, `gcc_ntox86_64`), C++17, CMake 3.22 or newer (`cmake/qnx800-x86_64.toolchain.cmake`) |
| Host used | Fedora 44 x86_64 with KVM, QEMU 10, libvirt (`virbr0`), `bridge-utils` (`brctl`), `nasm`, `uv` (Python prototype only) |
| Camera | Any RTSP camera with H.264. Tested with a TP-Link Tapo C110 (1080p, 25 fps) placed side-on to the walking path. No camera: replay a recording |

Third-party pieces, none of them in this repository:

- **TensorFlow Lite 2.16.1**: Apache 2.0, from `qnx-ports/build-files`.
- **FFmpeg 8.0**: LGPL 2.1 or later. This repository has the build script only, no binaries.
  H.264 is covered by patents in some countries, so check what applies to you before
  distributing a build.
- **MediaPipe Pose Landmarker (heavy)** model files: Apache 2.0.
- **YuNet** (MIT) and **SFace** (Apache 2.0) from the OpenCV Zoo.

## Build and run

You need QNX SDP 8.0 installed with a QNX licence, for example at `~/qnx800`. On Fedora, also
run `sudo dnf install bridge-utils nasm`.

### 1. Third-party libraries for QNX (once)

```bash
source ~/qnx800/qnxsdp-env.sh

tools/build_tflite_qnx.sh    # TFLite 2.16.1 + XNNPACK, about 3 minutes; ~/qnx_workspace, about 1.5 GB
tools/build_ffmpeg_qnx.sh    # FFmpeg 8.0: RTSP, H.264 decoder, swscale; static, LGPL; about 15 s
tools/fetch_face_models.sh   # optional: YuNet and SFace converted to TFLite (needs uv)
```

Nothing is installed into the SDP; all of it goes into `~/qnx_workspace`. CMake and the scripts
download sources, so an application firewall must let them through.

### 2. Cross-compile

```bash
source ~/qnx800/qnxsdp-env.sh
cmake --preset qnx-x86_64
cmake --build --preset qnx-x86_64      # programs in build/qnx-x86_64/bin/
```

This builds `gait-capture`, `gait-analyse`, `gait-resmgr`, `gait-dashboard`, the tests and the
smoke tests. Programs that need TFLite or FFmpeg are skipped, with a message, if step 1 was not
done.

### 3. Build and boot the QNX image

```bash
tools/qnx_vm.sh build     # mkqnximage --type=qemu, root login with ~/.ssh/id_ed25519.pub (SSH_IDENT=... for another key)
tools/qnx_vm.sh start     # headless; waits for SSH
tools/qnx_vm.sh ip        # the image's address (DHCP on virbr0)

tools/qnx_run.sh build/qnx-x86_64/bin/hello_qnx     # first check: a pulse over a QNX channel, exits 0
```

Rebuilding the image recreates `/data`, which deletes everything copied there.

### 4. Pose models

The two models are inside MediaPipe's `pose_landmarker_heavy.task`, which is a zip archive:

```bash
mkdir -p /tmp/pose && cd /tmp/pose
curl -LO https://storage.googleapis.com/mediapipe-models/pose_landmarker/pose_landmarker_heavy/float16/latest/pose_landmarker_heavy.task
unzip pose_landmarker_heavy.task        # pose_detector.tflite, pose_landmarks_detector.tflite
IP=$(~/path/to/repo/tools/qnx_vm.sh ip)
ssh root@$IP mkdir -p /data/pose && scp pose_detector.tflite pose_landmarks_detector.tflite root@$IP:/data/pose/
```

### 5. Camera, or a recording

```bash
cp .env.example .env            # put the camera's RTSP address in it, e.g. CAM2_RTSP_URL=rtsp://USER:PASS@IP:554/stream1
tools/qnx_set_camera.sh CAM2    # writes it to /data/gait/camera.conf on the image (root only, mode 600)
tools/qnx_grab_frame.sh CAM2 /tmp/frame.ppm    # optional check: QNX connects, decodes, sends back one frame
```

The address is never put on a command line or in a log. Without a camera, copy a side-on walking
video to the image and put `CAPTURE_ARGS="--replay /data/clips/walk.mp4 --loop"` in
`/data/gait/run.conf`. The recording then goes through the same code at real-time pace.

### 6. Install and run

```bash
tools/qnx_deploy.sh     # installs the four programs, the start script and the face models, then starts them
tools/qnx_status.sh     # loops running?, last heartbeat, disk, segments, recent log lines
ssh root@$IP /data/gait-run.sh status|stop|start
```

On the image:

```bash
ls -l /dev/gait
cat /dev/gait/status
pidin -P gait-capture       # threads and priorities
slay -s KILL gait-resmgr    # /dev/gait disappears, and is back about 5 s later
```

The dashboard is at `http://IMAGE:8080/`. On it you can name people, merge two entries for the
same person, mark visitors as ignored, remove people, set a height (optional; it only turns
speed into m/s) and see each scored person's walking-speed chart. Choose a password with
`tools/qnx_set_dashboard_password.sh`, or `--none` for no password. With no password, the page
is served only at the image's IP address.

For runs of several days, `tools/qnx_keepalive.sh` on the host keeps the VM and the loops up. It
also holds a suspend inhibitor and collects finished segments daily with
`tools/qnx_collect.sh`. See the comments at the top of each script.

### 7. Demo with made-up people (no camera, no faces)

`dashboard_fixture` writes a people directory with four made-up people: patterned pictures and
three weeks of invented walks, with a 21% slowdown at the end. Run a second `gait-resmgr` and
dashboard on it, next to (or instead of) the live ones:

```bash
ssh root@$IP mkdir -p /data/demo/segments
scp build/qnx-x86_64/bin/{dashboard_fixture,gait-resmgr,gait-dashboard} root@$IP:/data/demo/
ssh root@$IP 'cd /data/demo && ./dashboard_fixture people && ./gait-dashboard --no-password demo.pass &&
  { ./gait-resmgr --path /dev/gait-demo --people people --segments segments > resmgr.log 2>&1 & echo $! > resmgr.pid; } &&
  sleep 1 && { ./gait-dashboard --port 8081 --gait /dev/gait-demo --password demo.pass > dashboard.log 2>&1 & echo $! > dashboard.pid; }'
# open http://IMAGE:8081/ ; afterwards stop the two by process ID (not by name, which would stop the live ones too):
ssh root@$IP 'cd /data/demo && kill $(cat dashboard.pid) $(cat resmgr.pid); cd / && rm -rf /data/demo'
```

### 8. Tests

```bash
# portable code on the host (no QNX environment needed): gait-core, people, dashboard
cmake --preset host && cmake --build --preset host && ctest --preset host

# the same tests on QNX
tools/qnx_run.sh build/qnx-x86_64/bin/gait_core_tests
tools/qnx_run.sh build/qnx-x86_64/bin/people_tests
tools/qnx_run.sh build/qnx-x86_64/bin/dashboard_tests
```

Each prints one line per test and exits 0 if all pass. `tests/pose_still`, `tests/pose_clip`,
`tests/rtsp_frame`, `tests/face_clip`, `tests/gait_report` and `tests/score_report` run parts of
the pipeline on QNX, and `prototype/` holds the Python scripts that check their output against
MediaPipe, OpenCV, FFmpeg and SciPy on the host. Instructions are at the top of each file. Some
comparisons need recordings that are not in this repository, because they show a home.

## What it measures, and what it does not show

- A **crossing** is one walk across the picture. It counts if it has at least one complete gait
  cycle on each side.
- Crossings are pooled **per person, per walking direction, and per kind**: long spells of
  walking and single crossings, because the same person walks at different speeds in the two.
- A baseline is **provisional** from 10 crossings and **full** from 20 crossings in at least 3
  bouts. The recent window is the latest 20 crossings after the baseline.
- A **change** is reported only when two things are both true:
  - the recent speed lies outside the person's own 95% range, worked out by resampling whole
    bouts;
  - the change is at least 0.10 m/s (with a height set) or 20% (without one).

  Published figures put a small meaningful change in walking speed at about 0.05 m/s and a
  substantial one at about 0.10 m/s (Perera et al. 2006).
- Speed is in body lengths per second. It needs no floor calibration and is turned into m/s
  only when a height is set. Stride time is reported too. Stance and double-support share are
  shown but never reported as a change.

**Stride-to-stride variability is recorded but hidden.** It is the best-supported gait
stability measure in the literature: about 49 ms for older adults who did not fall, about 106 ms
for those who later did (Hausdorff 2001). This setup cannot measure it well enough, as one test
showed:

- The test analysed the same 159 recordings four times on QNX. Three of the runs had an
  invisible change to the frames (`gait-analyse --noise`).
- Our own error came out at **at least 61 to 63 ms, above the whole variability of people who
  did not fall**. What remained after the error differed by walking direction (81 ms against
  145 ms), which a person's own walk would not do.
- More walks do not fix this, because the error is added to every pair of strides. A faster
  camera (frame rounding alone is 20 ms at 25 fps) or a longer side-on path would help.
- In the same test, walking speed per crossing varied by a median of only 0.2 to 0.3%.

Left/right asymmetry is also recorded and hidden: it shifts with walking direction and between
bouts by more than its own range.

**To check your own setup:** `tools/qnx_stride_noise.sh run` re-analyses your recorded walks on
QNX with and without invisible noise, and `prototype/stride_noise.py` reports your pipeline's
error next to the measured variability.

## Privacy

- Face signatures, face pictures, names and heights stay on the image, in the root-only
  `/data/gait/people/`. Only `gait-resmgr` writes there.
- Reports and logs carry person IDs (`p5`), never names, heights or pictures.
- Unnamed people are forgotten 7 days after they were last seen.
- Video is kept only for walks that pass the gate.
- Enrol only people who agree.

## Layout

| Path | Contents |
|---|---|
| `apps/capture/`, `apps/analyse/`, `apps/resmgr/`, `apps/dashboard/`, `apps/gait-run.sh` | The four programs on QNX, and the start script that keeps them running |
| `gait-core/` | Gait maths: Butterworth filter, cubic spline, peak picking, events and cycles; crossings and the gate; the segment clock; baselines and score. Portable C++17 |
| `people/` | Face matching, naming, merging, expiry, the crossing store, and the text of every `/dev/gait` file. Portable |
| `dashboard/` | The dashboard's HTTP handling and commands. Portable; the web page is in `apps/dashboard/web/` |
| `pose/`, `face/`, `video/` | Pose landmarker and person detector, face models, FFmpeg decoding. QNX build, need TFLite or FFmpeg |
| `tests/` | Unit tests (`gait_core`, `people`, `dashboard`), smoke tests, and the programs that run parts of the pipeline on QNX for comparison |
| `tools/` | Host scripts: image control, run on target, cross-builds, model download, camera setup and probe, deploy, status, collection, watchdog, outage simulation, noise test |
| `prototype/` | Host-side Python reference and check scripts (not part of the QNX build) |
| `cmake/` | QNX SDP 8.0 x86_64 toolchain file; lookup of the TFLite and FFmpeg builds |

## Licence

Apache License 2.0. See `LICENSE` and `NOTICE`.
