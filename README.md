# Has Your Walk Changed?

*Each Person's Walk, Compared to Their Own Baseline, on QNX*

A walking monitor that runs on **QNX 8.0** in a QEMU virtual machine (x86_64). QNX reads live
H.264 video from an ordinary indoor camera over RTSP. It finds the moments when someone walks
across the room side-on and recognises who it is by face. **For each crossing it measures
walking speed, stride time, stance share and double-support share**. Each person's walking
speed is then compared with **that person's own baseline**, separately for each walking
direction. A small web dashboard served from QNX shows the trend.

All the processing (video decoding, pose estimation, face recognition, gait analysis and
scoring) happens on QNX. Video, faces and names never leave the device.

Disclaimer: It reports a wellness trend. It is not a medical device and does not diagnose anything.

## How it uses QNX

Everything in the pipeline is built with the QNX SDP 8.0 toolchain and runs as QNX processes on
the QNX 8.0 image.

In short, by QNX technology:

- **Resource manager:** `/dev/gait` (`gait-resmgr`) is the app's data layer. People, scores,
  trends and face pictures are files that `ls` and `cat` can read, and the dashboard sends its
  commands by writing to `/dev/gait/ctl`.
- **Message passing:** every read of `/dev/gait` is a QNX message, served at the reader's
  priority. `gait-analyse` hands each analysed walk over with `devctl()` and a custom command.
- **Microkernel:** the camera reader, the analysis, the owner of the private data and the web
  page are four separate processes, like the network stack and the file systems. A process that
  is killed is restarted by `slm` after a 5 s back-off, and the others keep running.
- **Boot customisation:** the image built by `mkqnximage --extra-dirs=qnx-image` boots straight
  into the monitor, with no install or login step.
- **Real-time services:** the camera reader thread runs at `SCHED_FIFO` 30 as a non-root user and
  stamps every frame with the QNX monotonic clock, because the camera's own timestamps are not reliable.
- **Security policies:** each program runs as its own user and its own security type, and gets
  only the rights it needs. The analyser cannot reach the network stack even as root,
  and the camera reader cannot open `/dev/gait`, where the people data is located.

The QNX-specific parts in detail:

| Where | QNX feature | What to look at |
|---|---|---|
| [`apps/resmgr/resmgr.cpp`](apps/resmgr/resmgr.cpp) (`gait-resmgr`) | **Resource manager**: `dispatch_create`, `resmgr_attach` with `_RESMGR_FLAG_DIR`, `iofunc_open`/`iofunc_read_verify`/`iofunc_write_verify`, own `io_open`, `io_read` (including `_IO_XTYPE_READDIR`), `io_write`, `io_devctl`, `io_notify` handlers | `ls -l /dev/gait` lists `status`, `people`, `scores`, `p5`, `p5.trend`, `p5.ppm`, `ctl`. `cat /dev/gait/status` and `cat /dev/gait/scores` work with ordinary tools. Each file's text is made when the file is opened, so every reader sees one consistent version. **Video:** 1:57 (`ls -l /dev/gait`), 2:02 (`cat /dev/gait/status`) |
| [`apps/resmgr/gait_resmgr.hpp`](apps/resmgr/gait_resmgr.hpp), [`apps/analyse/analyse.cpp`](apps/analyse/analyse.cpp) | **`devctl()`** with a custom command, `DCMD_GAIT_SEGMENT`: `gait-analyse` hands each analysed segment to `gait-resmgr`, which is the only writer of the people data | `sendSegment()` in `gait_resmgr.hpp`. **Video:** 2:02 |
| [`apps/resmgr/resmgr.cpp`](apps/resmgr/resmgr.cpp), [`tests/notify_wait/`](tests/notify_wait) | **`iofunc_notify`/`iofunc_notify_trigger`**: `select()` or `ionotify()` on `/dev/gait/scores` wakes when a score has changed | `notify_wait /dev/gait/scores 60` blocks until the next change |
| [`apps/dashboard/dashboard.cpp`](apps/dashboard/dashboard.cpp) (`gait-dashboard`) | **Message-passing priority inheritance**: the dashboard runs at priority 9, and its reads of `/dev/gait` are QNX messages, so `gait-resmgr` serves them at the dashboard's priority | The page stays responsive while `gait-analyse` fills both CPUs |
| [`apps/capture/capture.cpp`](apps/capture/capture.cpp) (`gait-capture`) | **Real-time thread scheduling** (`pthread_setschedparam`): the RTSP reader thread at `SCHED_FIFO` 30, the person detector at `SCHED_RR` 10, the segment writer at `SCHED_RR` 9. **Frame times from the QNX monotonic clock** (`CLOCK_MONOTONIC`, `clock_nanosleep` for replay), because the camera's own timestamps jump | `pidin -P gait-capture` shows the threads and their priorities. Every frame's QNX arrival time is in the segment's `.csv`. **Video:** 1:43 (the reader thread at `30f`) |
| [`apps/analyse/analyse.cpp`](apps/analyse/analyse.cpp) (`gait-analyse`) | Priority 8, below every capture thread, so analysis never takes the CPU from recording | Recording was measured with 0 dropped frames while analysis ran at full load |
| [`apps/capture/capture.cpp`](apps/capture/capture.cpp) | **qnx6 file system**: the disk guard uses `statvfs` and calls `sync()` after each delete before checking free space again | `freeMb()`, `deleteOldestAnalysed()` |
| [`qnx-image/snippets/slm.gait`](qnx-image/snippets/slm.gait), [`qnx-image/gait-launch.sh`](qnx-image/gait-launch.sh) | **`slm`, the System Launch and Monitor**, starts the four programs at boot in dependency order (`gait-resmgr` counts as up once `/dev/gait` exists; the others depend on it as "stateless", so restarting it doesn't kill them) and restarts any that dies, after a 5 s back-off set in `slm.gait` (`<SLM:repair backoff="5">`). `qnx-image/snippets/ifs_start.~30.builtin` starts slm with `-R 30/hour`, so a program is restarted up to 30 times an hour. `apps/gait-run.sh` is the front end (`slmctl`) | `slmctl listall`; `slay -s KILL gait-resmgr`: `/dev/gait` is back after the 5 s back-off. `slmctl "stop gait-capture"` lets it finish the open segment first. **Video:** 1:28 (slm starts the four at boot), 2:31 (kill the dashboard), 2:36 (back with a new process ID) |
| [`qnx-image/policy.txt`](qnx-image/policy.txt), [`qnx-image/gait-setup.sh`](qnx-image/gait-setup.sh) | **Security policy** (`secpol`, enforced with `mkqnximage --secpol=secure`): each program runs as its own non-root user and its own security type, with only what it needs. Generated by `secpolgenerate` from what the programs used while running in develop mode (`--secpol=develop`), then compiled with `secpolcompile` and enforced, so anything not in it is refused. The root login over SSH stays the administrator. `gait-analyse` gets no network, `gait-capture` cannot reach `/dev/gait` (so no faces), only `gait-resmgr` may attach a path | `pidin -f an_` shows the types. The refusals are in "Build and run", step 4. **Video:** 1:39 (users and types), 2:14 (no network, even as root), 2:23 (`/dev/gait` refused to `gait-capture`) |
| [`qnx-image/snippets/data_files.gait`](qnx-image/snippets/data_files.gait), [`tools/qnx_vm.sh`](tools/qnx_vm.sh) | **Boot customisation** through `mkqnximage --extra-dirs`: the programs, start scripts and pose models are built into the image, which boots straight into the monitor | `tools/qnx_vm.sh build && tools/qnx_vm.sh start`, then `/data/gait-run.sh status`: no install step. **Video:** 1:22 |
| [`tools/build_tflite_qnx.sh`](tools/build_tflite_qnx.sh), [`cmake/tflite_qnx.cmake`](cmake/tflite_qnx.cmake) | **TensorFlow Lite 2.16.1 with XNNPACK** cross-built for QNX x86_64 from `qnx-ports/tensorflow` with the patches in `qnx-ports/build-files` | `tests/pose_still` runs both pose models on a still frame on QNX |
| [`tools/build_ffmpeg_qnx.sh`](tools/build_ffmpeg_qnx.sh), [`cmake/ffmpeg_qnx.cmake`](cmake/ffmpeg_qnx.cmake) | **FFmpeg 8.0** cross-built for QNX with the H.264 decoder, RTSP and swscale | `tests/rtsp_frame` decodes a stream or file on QNX and prints a per-frame MD5 in FFmpeg's `framemd5` layout |
| [`pose/`](pose), [`face/`](face) | Video-mode pose landmarker in C++ on TFLite (detector, crop, heat-map refinement, frame-to-frame tracking, smoothing), and the YuNet and SFace face models, all on TFLite on QNX | `tests/pose_clip` runs the pose pipeline over a whole clip on QNX. **Video:** 0:49 (people recognised by face) |
| [`tools/qnx_vm.sh`](tools/qnx_vm.sh) | **QEMU image** built with `mkqnximage --type=qemu` (512 MB `/data`, `--slm=yes`, `--secpol=secure`), booted headless under KVM | `tools/qnx_vm.sh build`, `start`, `ip`. **Video:** 1:22 |
| [`tools/qnx_cut_camera.sh`](tools/qnx_cut_camera.sh) | **pf in io-sock**, QNX's network stack, for fault injection: it blocks only the camera's RTSP port to simulate a camera outage | `gait-capture` notices after 10 s, closes the open segment and resumes by itself |
| [`tests/smoke/hello_qnx.c`](tests/smoke/hello_qnx.c) | Native message passing: `ChannelCreate`, `ConnectAttach`, `MsgSendPulse`, `MsgReceivePulse` | The first toolchain check on the image |
| [`cmake/qnx800-x86_64.toolchain.cmake`](cmake/qnx800-x86_64.toolchain.cmake), [`CMakePresets.json`](CMakePresets.json) | The QNX SDP 8.0 compilers (`qcc`/`q++`, `gcc_ntox86_64`) as a CMake toolchain | `cmake --preset qnx-x86_64` |

**Why QNX: gait is timing.** A stride takes about 1.4 s, and the changes worth reporting are a
few percent of it, tens of milliseconds. The camera's own timestamps jump forwards and backwards
by about 400 ms, so they can't be used. Every frame's time is instead the moment it arrived at
QNX, and that time is only as good as the scheduling of the thread that reads it. On QNX the
reader runs at `SCHED_FIFO` 30, above everything else. It stamps each frame as it arrives, even
while the pose analysis keeps both CPUs busy: measured at every frame, about 1,500 a minute, 0
dropped.

From those arrival times each recording gets its real frame rate. For example, if the camera
changes from 25 to 29.8 fps, counting frames at 25 fps would make every stride 19% too long.
Timing inside QEMU cannot support hard latency figures, so none are given. The rest of what QNX
gives the device:

- **Process isolation:** capture, analysis, the people data and the web page are four
  processes. Killing any one of them, including the owner of `/dev/gait`, does not stop the
  others, and `slm` brings it back.
- **Least privilege:** each of the four runs as its own user and security type. The part that
  talks to the camera cannot read faces, and the part that runs the pose and face models cannot
  open a socket, even when started as root.
- **One owner of the private data**, exposed through the path name space instead of shared
  files.
- **Priorities** that keep the camera reader ahead of everything else on a 2-CPU machine.
- **On-device privacy:** faces and names never leave the image.
- **Crash-safe storage:** the VM was powered off hard three times, and the recorder resumed each
  time with nothing half-written.

## What's new here

- **A gait method for the walks a home actually has.** Clinical gait tests use long corridors;
  a living room gives about five side-on steps. So instead of one long walk, many short
  crossings are pooled, per person, per walking direction (which cancels the camera's
  left/right bias) and per kind of walk (single crossings are 29 to 37% faster than long spells
  of walking).
- **Each person compared only with themselves.** Changes are judged against the person's own
  range and against published sizes of a meaningful change (about 0.05 and 0.10 m/s), never
  against clinical cut-offs that short indoor paths cannot be compared with.
- **Completely passive:** No walking on cue (which avoids the white-coat effect), no manual tagging. People are clustered by face on-device and named later in the dashboard.
- **QNX namespace as the API:** People, scores, and trends are files under `/dev/gait`. The dashboard is just another client with no extra privileges, and refused commands return the resource manager's reason.
- **On-device AI that measures its own error.** The pose and face models run on TensorFlow Lite
  on QNX. Before a number is shown, the pipeline's own error is measured on QNX by re-running the
  same recordings with invisible changes to the frames. Walking speed moves by 0.2 to 0.3%, so it
  is shown. Stride-to-stride variability moves by more than the effect it would have to detect,
  so it is hidden from the dashboard.

## References

The gait-event method (zero-phase Butterworth filter, spline gap filling, heel strikes and
toe-offs from the foot-hip signal) follows C.-S. Hii et al., "Automated Gait Analysis Based on
a Marker-Free Pose Estimation Model", *Sensors* 23 (2023), 6489, with the paper's thresholds
unchanged. The idea of pooling many short crossings per walking direction, and the score
rules, are new here and have not been clinically validated.

## Target and toolchain

| | |
|---|---|
| OS | **QNX SDP 8.0** (QNX 8.0.0 target image) |
| Target | **x86_64 QEMU** virtual machine, built with `mkqnximage --type=qemu --arch=x86_64`, run under KVM with 2 CPUs. No hardware board |
| Toolchain | QNX SDP 8.0 `qcc`/`q++` (GCC 12.2.0, `gcc_ntox86_64`), C++17, CMake 3.22 or newer (`cmake/qnx800-x86_64.toolchain.cmake`) |
| Host used | Fedora 44 x86_64 with KVM, QEMU 10, libvirt (`virbr0`), `bridge-utils` (`brctl`), `nasm`, `uv` (Python prototype only) |
| Camera | Any RTSP camera with H.264. Tested with a TP-Link Tapo C110 (1080p, 25 fps) placed side-on to the walking path. |

Third-party pieces, none of them in this repository:

- **TensorFlow Lite 2.16.1**: Apache 2.0, from `qnx-ports/tensorflow` with the patches in
  `qnx-ports/build-files`.
- **FFmpeg 8.0**: LGPL 2.1 or later. **This repository has the build script only, no binaries**.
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

### 3. Pose models

The two models are inside MediaPipe's `pose_landmarker_heavy.task` (Apache 2.0), which is a zip
archive. One script downloads version 1 of it, checks its SHA-256 and that of both models, and
unpacks them into `models/pose/` (git-ignored, made by the script):

```bash
tools/fetch_pose_models.sh      # models/pose/pose_detector.tflite, pose_landmarks_detector.tflite
```

### 4. Build and boot the QNX image

```bash
tools/qnx_vm.sh build     # mkqnximage; root login with ~/.ssh/id_ed25519.pub (SSH_IDENT=... for another key)
tools/qnx_vm.sh start     # headless; waits for SSH
IP=$(tools/qnx_vm.sh ip)  # the image's address (DHCP on virbr0), used as $IP below

tools/qnx_run.sh build/qnx-x86_64/bin/hello_qnx     # first check: a pulse over a QNX channel, exits 0
```

The image boots straight into the monitor. `build` puts the four programs, the start scripts
and the pose models onto `/data` (`qnx-image/snippets/data_files.gait`), has `slm` start them
(`qnx-image/snippets/slm.gait`) and enforces the security policy `qnx-image/policy.txt`. So it
needs steps 2 and 3 first; it says what is missing. `SECPOL=no tools/qnx_vm.sh build` makes an
image without the policy. An existing image is rebuilt only with `--rebuild`, because that
recreates `/data` and deletes everything on it, including the people and their walks.

On the image (`ssh root@$IP`):

```bash
/data/gait-run.sh status    # the four programs; start, stop and restart drive slm
slmctl listall              # slm's view, gait-setup, gait-resmgr, gait-capture, ...
pidin -f an_ | grep gait    # each program and its security type
ls -ln /dev/gait /data/gait # owners: gait-resmgr 601, gait-capture 602, gait-analyse 603, gait-dashboard 604, group 600
slay -s KILL gait-resmgr    # /dev/gait disappears, and slm restarts it after the 5 s back-off
pidin -P gait-capture       # threads and priorities (the reader at 30f, as a non-root user)
```

What the policy refuses, with `on -T TYPE -u USER:600` to start a command as one of the programs:

```bash
on -T gait_analyse_t -u 603:600 curl -sS http://127.0.0.1:8080/   # "Couldn't connect to server": no network for the analyser
on -T gait_analyse_t curl -sS http://127.0.0.1:8080/              # the same as root: the type decides, not the user
on -T gait_dashboard_t -u 604:600 curl -sS -o /dev/null -w '%{http_code}\n' http://127.0.0.1:8080/   # 200: the dashboard's type may
on -T gait_capture_t -u 602:600 cat /dev/gait/status              # Operation not permitted, although the file is mode 0444
on -T gait_dashboard_t -u 604:600 ls /data/gait/people            # Permission denied: only gait-resmgr reads the folder
on -T gait_dashboard_t -u 604:600 cat /dev/gait/status            # works: the dashboard goes through /dev/gait
```

### 5. Camera, or a recording

```bash
cp .env.example .env            # put the camera's RTSP address in it, e.g. CAM2_RTSP_URL=rtsp://USER:PASS@IP:554/stream1
tools/qnx_set_camera.sh CAM2    # writes it to /data/gait/camera.conf on the image (gait-capture's user only, mode 600)
tools/qnx_grab_frame.sh CAM2 /tmp/frame.ppm    # optional check: QNX connects, decodes, sends back one frame
```

The address is never put on a command line or in a log. Until it is set, `gait-capture` waits
for it. Without a camera, copy a side-on walking video to the image, readable by the programs'
users, and put `CAPTURE_ARGS="--replay /data/clips/walk.mp4 --loop"` in `/data/gait/run.conf`:

```bash
ssh root@$IP 'mkdir -p /data/clips && chmod 755 /data/clips' && scp walk.mp4 root@$IP:/data/clips/
ssh root@$IP 'chmod 644 /data/clips/walk.mp4 && echo "CAPTURE_ARGS=\"--replay /data/clips/walk.mp4 --loop\"" > /data/gait/run.conf &&
  chmod 644 /data/gait/run.conf && /data/gait-run.sh restart'
```

The recording then goes through the same code at real-time pace.

### 6. Update and run

```bash
tools/qnx_deploy.sh     # after a new build: installs the programs, start scripts, pose and face models, then starts them
tools/qnx_status.sh     # programs running?, last heartbeat, disk, segments, recent log lines
ssh root@$IP /data/gait-run.sh status|stop|start
```

The face models (`tools/fetch_face_models.sh`, step 1) are not in the image; `qnx_deploy.sh`
installs them. Without them nobody is told apart.

The dashboard is at `http://$IP:8080/`. On it you can name people, merge two entries for the
same person, mark visitors as ignored, remove people, set a height (optional; it only turns
speed into m/s) and see each scored person's walking-speed chart. Choose a password with
`tools/qnx_set_dashboard_password.sh`, or `--none` for no password. With no password, the page
is served only at the image's IP address.

For runs of several days, `tools/qnx_keepalive.sh` on the host keeps the VM and the programs up. It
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
# open http://$IP:8081/ ; afterwards stop the two by process ID (not by name, which would stop the live ones too):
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
for those who later did (Hausdorff 2001). This setup (a 25 fps camera with a short side-on view) cannot
measure it well enough, as one test showed:

- The test analysed the same 159 recordings four times on QNX. Three of the runs had an
  invisible change to the frames (`gait-analyse --noise`).
- The pipeline's own error came out at **at least 61 to 63 ms, above the whole variability of people who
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

- Face signatures, face pictures, names and heights stay on the image, in
  `/data/gait/people/`, which only `gait-resmgr`'s user can open (mode 0700). Every other program
  goes through `/dev/gait`, and the security policy keeps `gait-capture` away from that too.
- Reports and logs carry person IDs (`p5`), never names, heights or pictures.
- Unnamed people are forgotten 7 days after they were last seen.
- Video is kept only for walks that pass the gate.
- Enrol only people who agree.

## Layout

| Path | Contents |
|---|---|
| `apps/capture/`, `apps/analyse/`, `apps/resmgr/`, `apps/dashboard/`, `apps/gait-run.sh` | The four programs on QNX, and the start script (`slmctl` front end) |
| `qnx-image/` | What makes the image: `mkqnximage` snippets (files on `/data`, the `slm` configuration), the launch and setup scripts, the security policy |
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
