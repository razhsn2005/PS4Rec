# PS4Rec technical specification

PS4Rec is an on-console gameplay recorder designed for a GoldHEN-enabled PlayStation 4. A plugin captures the running game's display buffers and main audio output. A separate recorder consumes those samples, software-encodes the video, and saves an MKV file to USB.

**Target hardware** is a 500 GB PlayStation 4 Slim CUH-2016A, firmware 13.52, GoldHEN v2.4b18.10. Physical validation is pending. The current working baseline is minih264 with LPCM. The Sony AAC adapter requires firmware qualification. VCE is blocked by a missing verified native encoder interface. [Native API findings](docs/Native-encoders.md)

## Recording specification

| Item | Current behavior |
|---|---|
| Container | Matroska (.mkv), written incrementally with a custom muxer |
| Video | H.264/AVC, 1920 × 1080 output, nominal 30 fps, 10 Mbps encoder target |
| Frame pacing | Capture skips flips spaced less than 28 ms apart. Recorded timestamps reflect capture timing, so frame cadence can vary. |
| Keyframes | An IDR every 60 encoded frames, roughly every two seconds at 30 fps |
| Audio | Exactly one 48 kHz stereo track. LPCM uses signed 16-bit little-endian PCM. The experimental AAC path requires MPEG-4 AAC-LC. |
| Audio inputs | Signed 16-bit or float, mono or stereo. Mono is duplicated to both channels and float is converted to signed 16-bit. The hook counts other sample rates as dropped audio. |
| Frame inputs | Supported 32-bit linear or tiled display buffers. The pipeline has Base and Neo detiling paths and scales supported inputs to 1080p. |
| Destination | `/mnt/usb0/capture.mkv`, followed by `capture_0001.mkv` through `capture_9999.mkv` as needed. Exclusive creation preserves existing recordings. |
| Storage estimate | About 4.6 GB per hour at the configured video target plus PCM. Actual usage varies with video bitrate. |
| Controls | Recording starts when the daemon opens the output. The daemon can stop on unload or when the shared state is set to stopping. There is currently no user-facing recording control. |

## Persistent configuration

Copy the [sample configuration](ps4rec.ini) to `/data/ps4rec.ini`. The daemon reads the file once at startup. Use ASCII or UTF-8 and a maximum of 4,096 bytes. An absent file uses the working LPCM and software defaults. Names and enum values are case-sensitive. The parser rejects duplicate keys, unknown keys, invalid values and unreadable files before recording.

| Section | Key | Behavior |
|---|---|---|
| audio | codec | LPCM by default. AAC selects only the Sony adapter. |
| audio | sample_rate, channels | Fixed at 48000 and 2 |
| audio | aac_bitrate | Requested bits/s, default 256000. The inspected stereo wrapper checks 28000–320000. The native startup probe must also succeed at the selected rate. |
| audio | aac_delay_samples | Required for AAC. Supply the measured encoder priming in samples per channel, within the recorder limit of 0–8192. The fixture's 1024 is specific to FFmpeg. Sony's value is unknown. |
| video | encoder | SOFTWARE runs minih264. VCE reports an error and stops before creating a file. Switching the default requires verified hardware output. |

LPCM passes captured PCM directly to the muxer. AAC loads only the public Sony module, checks its fingerprint and four exports, and probes for stereo 48 kHz LC in ADTS using disposable sessions. A successful probe precedes the recording session. An incompatible module, unknown raw format or failed probe aborts startup. No host encoder is linked into the PS4 AAC path. [Module binding](daemon_elf/source/sony_aac.c) · [Encoder](daemon_elf/source/audio_encoder.c)

The daemon assembles 1,024-sample AAC frames and retains up to 16 timestamps for delayed output. A complete aligned input frame can be submitted directly. Each emitted access unit uses the corresponding input timestamp, independent of when the encoder returns it. The muxer strips no audio headers itself. The adapter checks and removes ADTS framing before passing one raw access unit to the A_AAC track with AudioSpecificConfig `11 90`. The declared delay becomes CodecDelay. On stop, the adapter pads a partial frame, drains to the expected packet count and uses DiscardPadding for excess samples. The muxer adds keyframe cues and writes the final duration on close. [Configuration parser](daemon_elf/source/recorder_config.c) · [Muxer](common/mkv_muxer.c)

## Architecture and lifecycle

1. **Capture plugin** registers hooks for display buffer registration, display flips, and audio output. It timestamps and copies supported samples and then lets the original game calls continue. [Hook implementation](hook_prx/source/hooks.cpp)
2. **Shared memory** transfers samples through fixed-size queues. There are three video slots, each sized for up to 1920 × 1152 × 4 bytes including framebuffer padding, and 256 audio slots holding up to 1,024 stereo frames each. The complete mapping is about 26.3 MiB. Full queues drop new samples and increment counters. The daemon tries named shared memory first and falls back to `/data/ps4_usb_rec_shm.bin` if opening, sizing, or mapping fails. [Shared-memory layout](common/shm_ring.h)
3. **Video processing** detiles supported framebuffers, scales when needed, and converts packed RGB to I420 with libyuv. The minih264 software encoder emits H.264, and the daemon attempts to pin its recording worker to cores 6 and 7. [Video pipeline](daemon_elf/source/video_encoder.cpp) · [Daemon](daemon_elf/source/main.c)
4. **Muxing and shutdown** use capture timestamps to interleave H.264 and PCM. The muxer uses a 512 KiB write buffer and the daemon requests a flush about every second. On stop, it drains queued media and closes the file. Write and flush failures end the recording and are logged. [Muxer](common/mkv_muxer.c)
5. **Diagnostics** include frames and audio packets written, queue drops, and bytes written. The daemon logs to `/mnt/usb0/daemon.log` and `/data/ps4rec_daemon.log` when available. The hook logs to `/data/recorder.log`. [Daemon logging](daemon_elf/source/main.c) · [Hook logging](hook_prx/source/main.cpp)

## Completed work

| Area | Delivered |
|---|---|
| Build | Repeatable PowerShell targets for the GoldHEN SDK objects, capture plugin, daemon ELF and PRX, and MinGW host test. Build outputs stay inside the workspace. |
| Recording | Exclusive USB filenames, frame-size checks, USB write-error handling, and shutdown that drains and closes the recording. |
| Module lifecycle | The daemon PRX links with the GoldHEN startup object. Binary inspection confirmed that module entry and exit reach the recorder's start and stop functions. |
| Emulator compatibility | shadPS4 returned a descriptor from its `shm_open` stub that failed at `ftruncate`. The recorder now tries the file-backed mapping after that failure, and the hook also tries the fallback after a failed attachment. |
| Validation | The MinGW test encodes generated frames with the production video pipeline and checks that exclusive open preserves an existing file. The shadPS4 test runs the actual PS4 daemon and drives its shared-memory input from Windows. |

## Build and artifacts

The PS4 build uses LLVM/Clang and the OpenOrbis toolchain and GoldHEN Plugins SDK under `D:\Software\OpenOrbis`. Use Windows PowerShell with MinGW GCC/G++, FFmpeg and FFprobe on PATH. Run from the project root. The third command uses the bundled shadPS4 CLI in an isolated build directory.

The test scripts prefer `D:\msys64\ucrt64\bin` when present and otherwise look for `gcc.exe` on PATH. Set `$env:PS4REC_MINGW_BIN` to select another MinGW bin directory. Compiler failures include the executable, exit code and diagnostic output.

```powershell
.\build.ps1 all
.\build.ps1 test
.\scripts\test_shadps4.ps1
```

| Artifact | Purpose |
|---|---|
| [usb_recorder_hook.prx](bin/usb_recorder_hook.prx) | GoldHEN capture plugin |
| [usb_recorder_daemon.prx](bin/usb_recorder_daemon.prx) | Recorder packaged as a loadable PS4 module |
| [usb_recorder_daemon.elf](bin/usb_recorder_daemon.elf) | Standalone recorder executable used as the emulator test's `eboot.bin` |
| [build_and_deploy.ps1](build_and_deploy.ps1) | Existing helper that uploads the hook and expects the daemon module to be present on the console. The current build targets produce the three artifacts above. |

## Verification and coverage

| Check | Result |
|---|---|
| PS4 cross-build | The hook PRX and both daemon forms built successfully. |
| MinGW LPCM | Passed. 120 video frames, 375 PCM blocks, 192,000 stereo sample frames. |
| MinGW AAC fixture | Passed. A host-only test double replays matching FFmpeg ADTS with delayed output. The adapter verifies the input samples, handles a partial final frame and two flush packets, and writes 189 AAC packets. FFmpeg decoded exactly 192,000 samples per channel. |
| Container | Both host files have one 1080p30 H.264 stream and one 48 kHz stereo audio stream. Four-second duration, video timestamps, keyframe flags at frames 0 and 60, audio timing, decode and FFmpeg seek passed. Interactive player checks remain pending. |
| Failure cases | MinGW tests cover invalid configuration, duplicate filenames, cross-codec packet rejection, queue saturation and a forced write error using a read-only descriptor. |
| shadPS4 v0.21.1 | CLI synthetic LPCM capture passed. The daemon consumed 120 linear frames and 240 audio packets with zero reported drops, drained, and closed its MKV. Decode and seek passed. |
| shadPS4 AAC and VCE | Negative tests passed. The guest reported 0x14040001. The AAC module request reached 0xBC but no matching module appeared. VCE stopped at configuration validation. Neither request created an MKV. |
| CUH-2016A, 13.52, GoldHEN v2.4b18.10 | No physical measurements. Game hooks, module identity, AJM, USB, synchronization and PRX unload await hardware validation. |
| Other Fat, Slim and Pro revisions | Native compatibility unknown. See the Linux comparison in the findings. |

Each CLI run writes a timestamped directory under `build/shad-cli` with the test mounts and logs. The feeder bypasses game hooks, tiled framebuffer capture and input conversion. [Feeder](tests/shad_feed.c) · [AAC test double](tests/aac_fixture.c) · [Media assertions](scripts/verify_recording.ps1)

## Physical validation plan

Record the motherboard revision if identifiable, firmware build, GoldHEN version, module fingerprints, game, scene, USB device and configuration. Verify the AAC ABI and transport on 13.52 and measure priming by comparing the position of a known PCM impulse with the decoded output before enabling AAC. Check the decoded length and terminal impulse after trimming. Qualify VCE with a verified access-unit API and hardware activity evidence before enabling hardware mode.

Run the same scene with capture disabled, then with the software baseline, then each qualified native combination. Compare CPU utilization and game frame times over equal intervals. Derive encoded fps, output bytes per second and drops from daemon counter deltas. Use per-backend timing or a hardware profiler for audio cost and VCE throughput. Measure A/V offset using matching audio and visual markers near both ends of a sustained recording. Repeat with USB removal and low space to check failure handling. All physical metrics, including before/after performance, are pending.

## Prioritized roadmap

| Priority | Improvement | Acceptance check |
|---|---|---|
| P0 | Validate actual gameplay capture on Base PS4 and PS4 Pro. Cover 30 and 60 fps titles, supported video buffer layouts, and main audio. | Each tested setup produces a playable recording with correct colors, audible game audio, and no observed crashes. Record hardware, firmware, title, and results. |
| P0 | Measure capture overhead, encoder throughput, and A/V drift on hardware during sustained sessions. | Report gameplay frame-time impact, queue drops, encoded fps, bitrate, and sync at the beginning and end of a sustained run. Use the results to set supported presets and performance targets. |
| P0 | Qualify the Sony AAC adapter and identify a native VCE interface for firmware 13.52. | Verify one AAC-LC track and genuine hardware AVC on the CUH-2016A, including delay, IDR interval and rate control. |
| P1 | Provide start and stop controls with visible recording state and errors. Add configurable resolution, fps, and bitrate presets once hardware measurements are available. | A user can start and stop successive named clips without restarting the daemon and see when USB storage or frame capture fails. |
| P1 | Harden long recordings with free-space checks, file rollover, and improved seeking and duration reporting. | Full or disconnected storage produces a clear error. Completed segments remain playable, and common players can seek in finalized recordings. |
| P1 | Audit queue behavior across concurrent callbacks and game transitions. Improve timing diagnostics and verify or resample incoming audio rates. | Stress tests cover saturation, stop and restart, title changes, and input sample rates without corrupting queues or introducing unexplained drift. |
| P2 | Package a reproducible release with the matching hook and daemon, versioned configuration, and installation instructions. | A clean install can activate both components, and the diagnostics identify the loaded versions and capture status. |

Controller shortcuts, rolling clips, or additional audio sources can be evaluated after reliable gameplay capture and session controls are in place.
