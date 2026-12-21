# M4 audio: Wine audio driver for iOS (Audio-Driver)

Status file, kept current after every finished step. Last update: 2026-12-21, checkpoint 4 (final
for this session). Driver, build integration, module set, test programs, host tests and OpenAL
(OpenAL Soft as a Windows DLL) are done. **The whole Wine audio stack (WASAPI, winmm, DirectSound,
XAudio2, OpenAL) was run on the Mac through the driver**, with the macOS default output unit in
place of RemoteIO. **Nothing has run on the phone**: everything iOS-specific (RemoteIO,
AVAudioSession, interruptions, routes) is compiled and linked only.

## 1. State at a glance

| Item | State |
|---|---|
| Wine worktree `vendor/wine-audio`, branch `winios/audio` (from `winios/apps` af60c16) | commits `71525ab` (driver), `d4b40dd` (test modes), `37230d5` (mmdevapi endpoint volume), `6889118` (bounded locks when reporting) |
| Driver `dlls/winecoreaudio.drv` (iOS port) | **built for iOS** in `build/wine-ios-audio` (`winecoreaudio.so`, 101 KB, exports `__wine_unix_call_funcs`, links Foundation, AVFAudio, AudioToolbox, CoreFoundation); **runs on the Mac** (host test) |
| `mmdevapi.dll` endpoint volume (PE side, `__WINIOS__`) | built for iOS; **runs on the Mac** (host test, -18 dBFS measured) |
| `configure.ac` / `configure` | `--enable-winios`: CoreAudio defaults to yes with iOS frameworks; regenerated with autoconf 2.73 (diff: those lines only) |
| `scripts/build-wine-ios.sh` (shared) | `--with-coreaudio` only for trees whose configure links AVFAudio; plain `vendor/wine` gets `--without-coreaudio` exactly as before (checked: `vendor/wine/configure` has no match) |
| `scripts/stage-wine-runtime.sh` (shared) | one line in the `--apps` block: if the build has `winecoreaudio.so`, copy it, add `audio.txt`, copy `tests/pe-audio/build/*.exe` and, when built, the arm64ec OpenAL Soft as `openal32.dll`; builds without the driver stage exactly what they did before (checked: staging from `build/wine-ios` prints no audio line) |
| `scripts/dll-sets/audio.txt` | 45 PE modules from `dll-closure.py`; all found by the stage script in `build/wine-ios-audio` |
| Staging | `WINE_RUNTIME=build/audio-test/runtime WINE_BUILD=build/wine-ios-audio scripts/stage-all.sh --x64 --apps --no-prefix-template`: ok, 382 MB; signed code covers mmdevapi, dsound, xaudio2_*, the `.acm` codecs, msacm32.drv, `openal32.dll` and the five aarch64 test programs |
| App build | `xcodebuild ... -destination generic/platform=iOS -derivedDataPath build/DD-audio` with free-team signing: **BUILD SUCCEEDED** (bundles whatever is in `build/wine-runtime`, see 9); `winecoreaudio.so` signs with the same identity |
| Host tests `tests/audio/run.sh` | mixer: 4897 checks pass; `--wine`: all 7 runs ok (4.2) |
| Test programs `tests/pe-audio/` | 5 programs (wasapi, waveout, dsound, xaudio2, openal) x {x86_64, aarch64}; aarch64 ones with 64 KB sections (run without a debugger) |
| OpenAL (`openal32.dll`) | OpenAL Soft 1.25.2 built for aarch64 and arm64ec (`scripts/bootstrap-openal-soft.sh`, `scripts/build-openal-soft.sh`); aarch64 **runs on the Mac** through the driver; arm64ec staged as `openal32.dll` for x86-64 programs, packed as signed code, **compiled only** |
| Device | **not run** (rule: no phone). Commands in 6 |

## 2. Findings (read from the sources)

- Wine 12.0-rc3 has **no PE side for audio drivers**: `mmdevapi.dll` loads the Unix library
  `wine<name>.so` directly (`dlls/mmdevapi/main.c` `load_driver`).
- **Driver selection**: `HKCU\Software\Wine\Drivers`, value `Audio`. When missing (prefix template
  and every existing bottle: checked) mmdevapi tries `pulse,alsa,oss,coreaudio` and keeps the one
  that loads. The port keeps the name `winecoreaudio.so`, so it is picked with **no registry
  change; existing bottles work as they are**. (`Audio=""` means "no sound".)
- COM classes (MMDeviceEnumerator, DirectSound, XAudio2 2.7, the ACM codecs) are already
  registered in the template.
- mmdevapi's PE side does the WASAPI checks (period >= 10 ms default, shared mode must match the
  mix format unless `AUTOCONVERTPCM`, which winmm, dsound and FAudio pass): the driver takes any
  8/16/24/32-bit PCM or 32/64-bit float, any rate, any channel count.
- `IAudioEndpointVolume` in mmdevapi was a stub (no effect on sound): fixed in the PE side under
  `__WINIOS__` (commit `37230d5`), see 3.
- The app's "Bundle Wine runtime" phase signs every `*.so` under `wine/`; the signed-code staging
  packs every PE file in the staged directory (`.acm`, `.drv` included). No `project.yml` change.
- `xactengine3_7.dll` imports `mfreadwrite`, which pulls in Media Foundation, d3d9 and wined3d:
  left out of `audio.txt` (belongs with the graphics set).
- **iOS 27 SDK**: `AVAudioSessionInterruptionNotification` is deprecated in favour of
  `AVAudioSessionDidBecomeInactiveNotification` (context: deactivated by the app or by the
  system) and `AVAudioSessionResumptionRecommendationNotification`. The driver observes the new
  and the old ones; duplicates are ignored; its own `setActive:NO` is recognised and ignored.
- Wine refuses a DLL file with the builtin marker under "native" load order (needed for the host
  test of the iOS build's `mmdevapi.dll`; `tests/audio/run.sh` patches the marker in its copy).

## 3. Design (as implemented)

- **Files** (`dlls/winecoreaudio.drv/`): `ios_mixer.[ch]` conversion, downmix, volume,
  resampler, meter (plain C, host-tested); `ios_audio.c` the unixlib (`__wine_unix_call_funcs`):
  stream ring buffers (logic from upstream `coreaudio.c`), mixer, manager thread, reports, MIDI
  and aux stubs; `ios_output.m` RemoteIO + AVAudioSession on iOS, the default output unit on
  macOS; `ios_audio.h` the interface. `coreaudio.c` / `coremidi.c` compile to nothing when
  `WINIOS_AUDIO` is set (`__WINIOS__` and iOS, or `WINIOS_AUDIO_HOST_TEST`), so a macOS Wine
  keeps the upstream driver even though the WiniOS host build defines `__WINIOS__`.
- **Endpoint**: one render endpoint "Speakers" (device id `winios-output`). Mix format 48000 Hz,
  2 ch, float32, extensible (FL|FR). Default period 10 ms, minimum = the preferred IO buffer
  (256 frames = 5.33 ms). Exclusive mode is accepted and mixed like shared.
- **One RemoteIO unit, software mixer.** In the render callback each playing stream is converted
  to float stereo through a matrix (mono to both sides at full level; centre and surround -3 dB;
  LFE dropped) that includes the volumes, resampled with a 4-point cubic Hermite resampler when
  its rate is not 48 kHz (or after `IAudioClockAdjustment::SetSampleRate`), measured, summed,
  clamped. The unit's client format is the mix format, so hardware rate changes (Bluetooth HFP,
  some headphones) are converted by RemoteIO; the program's mix format never changes. The render
  thread never blocks on a Wine thread: stream locks are taken with a bounded `trylock` (a stream
  that cannot be locked is skipped for that callback and counted as "skipped callbacks").
- **Volume**: session master x session channel x stream channel (`set_volumes`) x **endpoint
  volume and mute** (`IAudioEndpointVolume`, process-wide for the one endpoint, applied by
  mmdevapi in `set_stream_volumes()`), all in the driver's float path. The phone's hardware volume
  stays with its buttons.
- **Session** (`ios_output.m`): category `playback` (plays with the silent switch on), mode
  default, preferred rate 48000, preferred IO buffer 256 frames. Configured when the first stream
  is created (not at device enumeration: starting Notepad never touches the user's music),
  activated when a stream starts, deactivated with `NotifyOthersOnDeactivation` 3 s after the
  last stream stopped. **No background audio mode** was added: in the background iOS suspends the
  app and the sound stops; on return the output restarts.
- **Manager thread** (plain pthread, no Wine calls; wakes every 10 ms or on events): starts the
  output when a stream plays (retries every 1 s), stops it when idle, restarts it after an
  interruption ends, on foreground, after a media services reset (unit recreated), and when
  callbacks stop for 1 s while it should run. An interruption whose end never arrives is ignored
  after 5 s. **Stand-in clock**: while streams play and no callback came for 250 ms
  (interrupted, background, failed unit), it pulls the streams at real-time pace into a scratch
  buffer: positions advance, buffers drain, events keep firing, the program sees a gap in the
  sound and not a stalled device. After a suspension it skips at most 100 ms ahead.
- **Route changes**: logged with the new route, hardware rate, IO buffer and latency; the unit
  keeps running (RemoteIO follows the route).
- **Settings** (environment, i.e. `-wine-env=`): `WINIOS_AUDIO_CATEGORY=playback|ambient|solo`,
  `WINIOS_AUDIO_MIX=1` (mix with other apps; playback only), `WINIOS_AUDIO_IOFRAMES=32..4096`,
  `WINIOS_AUDIO_RATE=8000..192000` (preferred hardware rate), `WINIOS_AUDIO_MUTE=1` (measure, then
  deliver silence), `WINIOS_AUDIO_TEST=interrupt|nooutput` (simulated interruption 0.5 s after the
  output started, ended 0.7 s later / an output that never starts).
- **Measurement** (always on, a few float operations per sample): per stream, after volume and
  resampling, at 48 kHz: frames, peak and RMS dBFS (RMS of a sine = peak - 3 dB), positive zero
  crossings of the left channel with -60 dBFS hysteresis -> frequency, underruns (starved after it
  had been fed, then fed again), frames the stand-in clock consumed ("without output"), IO buffer,
  skipped callbacks. Written to stderr (the app's Wine log) when a stream stops or is released,
  and a summary of the mix at process detach (or exit). Not through Wine debug channels: the
  render and manager threads are not Wine threads.
- **Left out**: capture (no capture endpoint is reported; a microphone needs
  `NSMicrophoneUsageDescription` in the shared `Info.plist`, a permission prompt and the
  PlayAndRecord category, which changes routing and latency for everybody); MIDI (0 devices, the
  `midi_*` calls answer politely; iOS has no DLS synth, a soft synth would need a sound font);
  32-bit (no `__wine_unix_call_wow64_funcs`; WoW64 workstream); loopback capture and device
  position (E_NOTIMPL, as upstream). The resampler has no anti-alias filter: downsampling (96 kHz
  sources) can alias content above 24 kHz.

## 4. What was verified and how

### 4.1 Table

| What | How | Result |
|---|---|---|
| Mixer: u8/s16/s24/s24in32/s32/f32/f64, mono, 5.1 downmix, volumes, clamp, silence | `tests/audio/run.sh` (host clang) | pass |
| Resampler 44100/22050/8000/96000/48000.5 -> 48000, pulled in pieces like the driver | same, against the ideal sine | max error 2e-6 .. 3e-4; input frames used exact |
| Meter on 2 s of 440 Hz at half scale | same | `96000 frames in 2.00 s, peak -6.0 dBFS, rms -9.0 dBFS, ~440 Hz` |
| Driver + mmdevapi build for iOS | `scripts/build-wine-ios.sh` in `build/wine-ios-audio` | no warnings; `winecoreaudio.so` exports `__wine_unix_call_funcs` |
| WASAPI, waveOut, DirectSound, XAudio2 through the real mmdevapi/winmm/dsound/FAudio and this driver | `tests/audio/run.sh --wine`: driver built for macOS against `build/wine-host` (read only), iOS `mmdevapi.dll` as native DLL, aarch64 test programs, output muted after measuring | **all ok**, levels and 440 Hz as expected (4.2) |
| Interruption in the middle of a stream; output that never starts | same, `WINIOS_AUDIO_TEST=interrupt` / `nooutput` | programs finish on time (2.13 s / 2.01 s), gap logged |
| OpenAL Soft (aarch64) -> WASAPI -> driver | `tests/audio/run.sh --wine` | ok, `peak -6.0 dBFS, ~440 Hz, 0 underruns` |
| Staging with the audio build, signed code | `WINE_RUNTIME=build/audio-test/runtime ... stage-all.sh` | ok (see 1); `openal32.dll` packed |
| App builds | `xcodebuild` generic iOS, `build/DD-audio` | BUILD SUCCEEDED |
| RemoteIO, AVAudioSession, interruptions, route changes, background, Bluetooth on the phone | - | **compiled only** |
| x86_64 test programs, arm64ec `openal32.dll` | - | compiled only (the host Wine has no x86-64 emulator) |

### 4.2 Host run (`tests/audio/run.sh --wine`, 2026-12-21, Mac under heavy load from other builds)

```
[wasapi] ok 48000 Hz 2 ch f32, period 10.00 ms, buffer 1440 frames, 96000 frames in 182 buffers, 207 events (max gap 14.8 ms, 0 late), latency 15.3 ms, position 96000 frames, played in 2.10 s, stream volume 0.5, endpoint volume 0.50 (expect peak about -18 dBFS)
audio: stream 1: 48000 Hz 2 ch f32, 96000 frames in 2.00 s, peak -18.1 dBFS, rms -21.1 dBFS, ~440 Hz, 0 underruns, io buffer 512 frames, 0 skipped callbacks (stopped)
[waveout] ok 44100 Hz 2 ch s16, 20 buffers of 4410 frames, played in 2.08 s, position 88200 samples (expect peak about -6 dBFS)
audio: stream 1: 44100 Hz 2 ch s16 -> 48000 Hz, 96001 frames in 2.00 s, peak -6.0 dBFS, rms -9.0 dBFS, ~440 Hz, 0 underruns, io buffer 512 frames, 0 skipped callbacks (stopped)
[dsound] ok 22050 Hz 1 ch s16 secondary buffer, 44100 frames played in 2.19 s, last play cursor 87934 bytes, volume -600 (expect peak about -12 dBFS)
audio: stream 1: 48000 Hz 2 ch f32, 107488 frames in 2.24 s, peak -12.0 dBFS, rms -15.5 dBFS, ~440 Hz, 3 underruns, io buffer 512 frames, 0 skipped callbacks (stopped)
[xaudio2] ok 32000 Hz 2 ch s16 source voice, 63361 samples played in 2.12 s, mastering voice 2 ch 48000 Hz (expect peak about -6 dBFS)
audio: stream 1: 48000 Hz 2 ch f32, 106464 frames in 2.22 s, peak -6.0 dBFS, rms -9.5 dBFS, ~440 Hz, 1 underruns, io buffer 512 frames, 0 skipped callbacks (stopped)
-- wasapi, WINIOS_AUDIO_TEST=interrupt
audio: session interrupted: simulated (WINIOS_AUDIO_TEST=interrupt)
audio: no output (interrupted): streams keep running in silence
audio: interruption ended: simulated
audio: output back after a gap of 0.70 s
audio: stream 1: 48000 Hz 2 ch f32, 63817 frames in 1.33 s, peak -18.1 dBFS, rms -21.1 dBFS, ~440 Hz, 0 underruns, io buffer 512 frames, 0 skipped callbacks, 32183 frames without output (stopped)
[wasapi] ok ... played in 2.13 s ...
-- waveout, WINIOS_AUDIO_TEST=nooutput
audio: output did not start (error -100), retrying every second
audio: no output (output not started): streams keep running in silence
audio: stream 1: 44100 Hz 2 ch s16 -> 48000 Hz, 0 frames in 0.00 s, silent, 0 underruns, io buffer 0 frames, 0 skipped callbacks, 96001 frames without output (stopped)
[waveout] ok 44100 Hz 2 ch s16, 20 buffers of 4410 frames, played in 2.01 s, position 88200 samples (expect peak about -6 dBFS)
```

OpenAL (same run): `[openal] ok 44100 Hz 2 ch s16 buffer, 88200 frames played in 2.09 s` and
`audio: stream 1: 48000 Hz 2 ch f32, 107008 frames in 2.23 s, peak -6.0 dBFS, rms -9.5 dBFS, ~440 Hz, 0 underruns`.

dsound, xaudio2 and OpenAL streams run continuously (their own mixer threads), so their lines include
silence before and after the tone (more frames, RMS a little lower) and the few underruns are
their mixer threads being late on a Mac with a load average near 200; WASAPI and waveOut had none.

## 5. Next steps

1. **Device** (main session): the commands in 6, in that order; write results into 4.
2. If the device shows underruns with the 256-frame IO buffer: try `-wine-env=WINIOS_AUDIO_IOFRAMES=512`.
3. OpenAL on the phone: `openal-x86_64.exe` (6.2). If C++ exceptions or TLS misbehave in
   `openal32.dll`, see 7.
4. Merge: rebase `winios/audio` onto `winios/apps`, export to `patches/wine/` (4 commits).

## 6. Device tests (for the main session)

### 6.1 Build, stage, install

```
tests/pe-audio/build.sh
WINE_SRC=vendor/wine-audio WINE_OUT=build/wine-ios-audio scripts/build-wine-ios.sh -j4   # already built; no-op
scripts/bootstrap-openal-soft.sh && scripts/build-openal-soft.sh   # optional (OpenAL); already built
WINE_BUILD=build/wine-ios-audio scripts/stage-all.sh --x64 --apps
scripts/device-build.sh 00008160-001529522180000A 46656N78RW
```
Staging must print `apps: winecoreaudio.so + audio.txt (sound builds only, docs/m4/audio.md)`.
`build/wine-runtime/tests/` then has `{wasapi,waveout,dsound,xaudio2,openal}-{aarch64,x86_64}.exe`
and `aarch64-windows/openal32.dll` (arm64ec) is there when OpenAL Soft was built.

### 6.2 Runs (one at a time; log in `build/wine.log`)

```
D=00008160-001529522180000A; B=dev.winios.app.46656N78RW
for t in wasapi waveout dsound xaudio2; do
  scripts/device-jit-test.sh $D $B -wine-hello -wine-fresh -wine-exe=$t-aarch64.exe -winedebug=err+all
  grep -E '^audio:|^\['$t'\]' build/wine.log
done
# x86-64 through Box64 (debugger = dynarec), then without a debugger (interpreter):
scripts/device-jit-test.sh $D $B -wine-hello -wine-fresh -wine-exe=xaudio2-x86_64.exe -winedebug=err+all
scripts/device-jit-test.sh $D $B --no-debugger -wine-hello -wine-fresh -wine-exe=wasapi-x86_64.exe -winedebug=err+all
# OpenAL: x86-64 program, arm64ec openal32.dll (copied into system32 of the bottle at launch):
scripts/device-jit-test.sh $D $B -wine-hello -wine-fresh -wine-exe=openal-x86_64.exe -winedebug=err+all
# recovery path without touching the phone:
scripts/device-jit-test.sh $D $B -wine-hello -wine-fresh -wine-exe=wasapi-aarch64.exe -winedebug=err+all -wine-env=WINIOS_AUDIO_TEST=interrupt
# by hand, with a person at the phone (call, Siri, headphones/Bluetooth in and out, home and back):
scripts/device-jit-test.sh $D $B -wine-hello -wine-fresh -wine-exe=wasapi-aarch64.exe -winedebug=err+all -wine-env=PE_AUDIO_SECONDS=60 -wine-timeout=120
```
In zsh keep argument lists in arrays (HANDOFF). Every run should be **audible**: a 440 Hz tone
for 2 s (quieter for wasapi and dsound). Add `-wine-env=WINIOS_AUDIO_MUTE=1` for silent runs.

### 6.3 Expected log lines

```
audio: stream 1: opened, 48000 Hz 2 ch f32, shared, period 480 frames, buffer 1440 frames, event-driven
audio: output started: route Speaker (Speaker), hardware 48000 Hz, io buffer 256 frames (5.3 ms), output latency <n> ms, category playback
audio: stream 1: 48000 Hz 2 ch f32, 96000 frames in 2.00 s, peak -18.1 dBFS, rms -21.1 dBFS, ~440 Hz, 0 underruns, io buffer 256 frames, 0 skipped callbacks (stopped)
[wasapi] ok 48000 Hz 2 ch f32, period 10.00 ms, buffer 1440 frames, ... endpoint volume 0.50 (expect peak about -18 dBFS)
audio: output at process detach: 1 streams made, 0 open; mix ... ~440 Hz; 0 clipped samples; <n> callbacks, io buffer 256 frames; 0 gaps without output (0.00 s, 0 frames), 0 failed starts
```
Per program: wasapi peak -18 dBFS; waveout -6 dBFS (`44100 Hz 2 ch s16 -> 48000 Hz`); dsound
-12 dBFS; xaudio2 -6 dBFS; openal -6 dBFS; all `~440 Hz`. The aarch64 `openal-aarch64.exe` cannot
run on the phone as staged (the staged `openal32.dll` is arm64ec); it is for the host test. `io buffer` is whatever iOS granted (256 asked;
the hardware rate may be 48000 or 44100 depending on the route). Failure looks like
`[name] FAIL <call> hr=0x...`, or `audio: output did not start (error <n>)` (session or unit
error code), or no `audio:` line at all (driver not staged or not loaded: check
`build/wine-runtime/MANIFEST.txt` and `+loaddll` for `winecoreaudio`).

## 7. OpenAL (built; aarch64 verified on the Mac, arm64ec compiled only)

Wine has no `openal32.dll`. OpenAL Soft (LGPL-2.0-or-later, a separate DLL; acknowledgements:
`vendor/openal-soft-1.25.2/COPYING`, plus `LICENSE-pffft`) is built as a Windows DLL with its
WASAPI backend only, so it plays through Wine's mmdevapi into this driver.

- `scripts/bootstrap-openal-soft.sh`: 1.25.2 (2026-05-12), GitHub tag archive, SHA-256 pinned
  (`fb27e583...`), into `vendor/openal-soft-1.25.2`, applies `patches/openal-soft/*.patch`
  (one fix: `views::transform(&unique_ptr::operator*)` does not compile with llvm-mingw 23's
  libc++; a lambda) and `0002` (arm64ec predefines `__x86_64__`: keep it out of two x87
  inline-asm blocks in `common/alnumeric.h`). Checked: tarball + both patches = `vendor/` tree.
- `scripts/build-openal-soft.sh [aarch64] [arm64ec]`: CMake + Ninja + llvm-mingw, WASAPI only,
  static libc++, 64 KB section alignment, `-femulated-tls`, plus `patches/openal-soft/winios-tls.c`
  (emutls for arm64ec, whose llvm-mingw runtime has none, and `__cxa_get_globals` without native
  TLS). Reason: **WiniOS keeps no TEB in x18** (iOS zeroes it), and Windows' native TLS access
  (`ldr x9, [x18, #0x58]`) faulted at once in the first host run. The script greps the result for
  x18 uses (none left). Output `build/audio-test/openal-soft/<arch>/OpenAL32.dll` (4.0 / 4.5 MB).
- Staging: the audio line of `stage-wine-runtime.sh` copies the arm64ec build as
  `aarch64-windows/openal32.dll` when it exists; the app copies it into `system32` of every bottle
  (new and existing) at launch; it is packed as signed code. x86-64 games then mix natively.
  Games that ship their own `openal32.dll` (x86-64 OpenAL Soft, or Creative's router +
  `wrap_oal.dll`) use theirs: emulated, also through WASAPI.
- Not done: an ARM64X file (aarch64 + arm64ec in one DLL, as Wine's own modules) so ARM64
  programs could use the staged DLL too; HRTF data files; `alsoft.ini`.

## 8. Files changed in the main repository

| File | Shared? | Change |
|---|---|---|
| `docs/m4/audio.md` | no (mine) | this file |
| `scripts/build-wine-ios.sh` | **shared** | `CA_ARG`: `--with-coreaudio` only for trees whose configure links AVFAudio (5 lines + the argument) |
| `scripts/stage-wine-runtime.sh` | **shared** | one line after the graphics line in the `--apps` block |
| `scripts/dll-sets/audio.txt` | new | the sound module set |
| `tests/audio/mixer_test.c`, `tests/audio/run.sh` | new | host tests |
| `tests/pe-audio/{common.h,wasapi.c,waveout.c,dsound.c,xaudio2.c,openal.c,build.sh}` | new | test programs |
| `scripts/bootstrap-openal-soft.sh`, `scripts/build-openal-soft.sh` | new | OpenAL Soft fetch (pinned) and build |
| `patches/openal-soft/{0001-alc-transform-lambda,0002-alnumeric-no-x87-asm-on-arm64ec}.patch`, `patches/openal-soft/winios-tls.c` | new | OpenAL Soft fixes for llvm-mingw and WiniOS |

Both shared scripts were replaced with `mv` from a finished copy, never edited in place.
Build output of mine: `build/wine-ios-audio`, `build/audio-test` (host test, private staging,
OpenAL builds, ~1 GB), `build/DD-audio` (app build). Download: `build/downloads/openal-soft-1.25.2.tar.gz`;
source: `vendor/openal-soft-1.25.2`.

## 9. Open problems and incidents

- **Incident (2026-12-21 ~18:50)**: a private staging test of mine wrote into
  `build/wine-runtime` (the stage script had meanwhile gained `WINE_RUNTIME`, so my copy with a
  rewritten `OUT=` line fell back to the default). I restaged it at once with the standard
  `scripts/stage-all.sh --x64 --apps` from `build/wine-ios`; a minute later the DotNet workstream
  staged it again from `build/wine-ios-dotnet`. **Whoever stages next should not trust the
  current content of `build/wine-runtime`**; restage before a device build. Since then I only
  stage with `WINE_RUNTIME=build/audio-test/runtime`.
- The app build in `build/DD-audio` bundled the then-current `build/wine-runtime`, not the audio
  staging (the bundle phase reads only that directory); the driver's own signing was checked
  separately with the build's identity.
- Everything about RemoteIO and AVAudioSession runs for the first time on the phone.
- `audio.txt` adds about 46 MB unpacked to the app (64 KB section alignment; every xaudio2_* and
  xactengine* has its own FAudio). If size matters: drop xaudio2_0..2_6 and xactengine2_*.
- OpenAL arm64ec: never run (no x86-64 emulator on the host).
- Free disk: 15 GB at checkpoint 4 (27 GB at the start of the day; other workstreams build too).
