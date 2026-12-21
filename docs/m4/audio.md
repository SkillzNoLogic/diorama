# M4 audio: Wine audio driver for iOS (Audio-Driver)

Status file, kept current after every finished step. Last update: 2026-12-21, checkpoint 1
(investigation and design done, **no driver code written yet, nothing built, nothing tested**).

## 1. State at a glance

| Item | State |
|---|---|
| Wine worktree `vendor/wine-audio`, branch `winios/audio` (from `winios/apps` af60c16) | created, **no commits yet** (nothing to commit: no source change so far) |
| Build dir `build/wine-ios-audio` | APFS clone of `build/wine-ios` (`cp -Rcp`), source mtimes in the worktree set to those of `vendor/wine` so that only changed files rebuild. Not reconfigured yet, nothing built in it yet |
| Driver (`dlls/winecoreaudio.drv`, iOS port) | designed (section 3), not written |
| `scripts/build-wine-ios.sh`, `scripts/stage-wine-runtime.sh`, `scripts/dll-sets/audio.txt` | not changed / not created yet |
| Test programs `tests/pe-audio/`, host tests `tests/audio/run.sh` | not written |
| Files changed in the main repository | only this file (`docs/m4/audio.md`, new, mine) |
| Device test commands | do not exist yet (section 6 has what is known) |

## 2. Findings (read from the sources, not run)

- Wine 12.0-rc3 has **no PE side for audio drivers any more**. `mmdevapi.dll` loads the Unix library
  directly: `__wine_load_unix_lib("wine<name>.drv")` -> ntdll `load_unixlib_by_name()` ->
  `dlopen(<bundle>/wine/lib/wine/aarch64-unix/wine<name>.so)` (`dlls/mmdevapi/main.c` `load_driver`,
  `dlls/ntdll/unix/loader.c`). The driver is one `.so` exporting `__wine_unix_call_funcs`.
- **Driver selection**: `HKCU\Software\Wine\Drivers`, value `Audio`. When the key or value is missing
  (the case in the prefix template and in every existing bottle: checked, the template has no
  `Software\Wine\Drivers` key) mmdevapi tries `pulse,alsa,oss,coreaudio` in that order and keeps the
  one that loads. So a driver that keeps the name `winecoreaudio.so` is picked up with **no registry
  change, no template change, existing bottles work as they are**. An empty `Audio` value means "no
  driver".
- The COM classes are already registered in the template (made by the host Wine's wineboot):
  MMDeviceEnumerator `{BCDE0395-...}`, DirectSound `{47D4D946-...}`, XAudio2 2.7 `{5A508685-...}`,
  and the ACM codecs under `Drivers32`.
- All PE modules needed (mmdevapi, dsound, xaudio2_*, x3daudio*, xapofx*, xactengine*, msacm32.drv,
  the `.acm` codecs, avrt) are already built in `build/wine-ios` (PE side does not depend on the
  sound system); only the driver's Unix library is new. `winmm.dll` and `msacm32.dll` are already
  staged by `apps.txt`. `winmm` uses `mmdevapi.dll` as its MIDI/aux driver and `msacm32.drv` as wave
  mapper.
- mmdevapi's WASAPI client (`dlls/mmdevapi/client.c`): default period is forced to at least 10 ms;
  shared-mode streams must match the mix format unless `AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM` is given,
  which winmm, dsound and FAudio (xaudio2) all pass. So the driver must take any PCM 8/16/24/32-bit or
  float32 format at any rate and channel count.
- The app's "Bundle Wine runtime" build phase signs every `*.so` under `wine/`, and
  `wi_wine_prepare_prefix` copies every bundled `.dll/.drv` into `system32` of an existing bottle when
  missing. No `project.yml` change is needed for a new Unix library or new PE DLLs.
- `scripts/stage-wine-runtime.sh` needs a PE file for every name in a dll-set, and the driver has
  none; other people stage from build dirs without the driver. So the driver's `.so` must be an
  optional, Unix-only entry (planned: a `#unix: winecoreaudio.so` line in `audio.txt` plus a short
  loop in the script, next to the one-line addition of `audio.txt` to the list).

## 3. Design (decided, not implemented)

- **Name**: stays `winecoreaudio.drv` / `winecoreaudio.so` (see driver selection above). macOS sources
  `coreaudio.c`, `coremidi.c` compile to nothing under `__WINIOS__`; new files next to them.
- **One RemoteIO unit for the process, software mixer in the driver.** Each WASAPI stream keeps its
  ring buffer in its own format (as upstream). In the render callback every playing stream is
  converted to float32 stereo with its volumes (endpoint/session master x session channel x stream
  channel; mono to both, more than 2 channels downmixed), rate-converted to the mix rate when it
  differs (AudioToolbox `AudioConverter`, bypassed at equal rates), summed, clamped, measured, and
  handed to iOS. Mix format reported to Windows: 48000 Hz, 2 channels, float32, fixed. RemoteIO's
  client format is that format, so hardware rate changes (Bluetooth, HFP) are absorbed by RemoteIO's
  own converter and the Windows program never sees its mix format change.
- **Session code lives in the Unix library** (Objective-C file in the driver), not in the app:
  the session has to be configured and re-activated in step with the unit's state machine
  (interruption ended -> setActive -> start unit); the driver is only loaded when a Windows program
  opens audio, so starting Notepad never interrupts the user's music; and no shared app file has to
  change. Policy knobs are environment variables (`-wine-env=`): planned `WINIOS_AUDIO_CATEGORY`
  (`playback` default, `ambient`, `solo`), `WINIOS_AUDIO_MIX=1` (mix with other apps),
  `WINIOS_AUDIO_RATE`, `WINIOS_AUDIO_IOFRAMES` (default 256 at 48 kHz = 5.3 ms),
  `WINIOS_AUDIO_MUTE=1` (measure, then deliver silence).
- **Session**: `AVAudioSessionCategoryPlayback`, preferred rate 48000, preferred IO buffer duration
  256 frames, activated when the first stream is created (not at device enumeration). No background
  audio mode is added: in the background the app is suspended and sound stops.
- **Stops and recoveries**: interruption began/ended, route change, media services reset, app
  background/foreground are observed in the driver. A fallback clock thread consumes the streams at
  real-time pace whenever the unit should run but does not (interrupted, backgrounded but not yet
  suspended, unit failed to start), so positions advance, buffers drain and events keep firing: the
  Windows program sees a gap, not a stalled device. The same thread restarts the unit when callbacks
  stay away, and stops the unit a few seconds after the last stream closed (PlaySound opens and closes
  a stream per sound).
- **Volume**: applied in the driver's float path. Hardware volume stays with the phone's buttons.
- **Capture: left out** for now (no capture endpoint is reported). A microphone needs
  `NSMicrophoneUsageDescription` in `Info.plist` (shared file), a permission prompt, and the
  PlayAndRecord category, which changes the output route and latency for everybody.
- **MIDI: left out** (`coremidi.c` not ported; the driver reports 0 MIDI devices). iOS has no DLS
  synth unit; a software synth would need a sound font.
- **32-bit (WoW64) thunks: left out** until the WoW64 workstream has an address design.
- **Measurement** (always on): per stream, at the mix rate after volume and resampling: frames, peak,
  RMS, zero-crossing frequency of the left channel, underruns (a gap inside the stream: starved, then
  fed again), IO buffer size. One `audio: stream N: ...` line when a stream is stopped or released and
  at exit. Written to stderr (the app's Wine log), not through Wine debug channels, because the audio
  thread is not a Wine thread.
- **Host testing**: the mixer and measurement code has no Wine or iOS dependency and gets host tests;
  the unit code differs between iOS (RemoteIO + AVAudioSession) and macOS (default output unit, no
  session) only in one place, so the whole driver can be built for macOS and loaded by the existing
  host Wine (`build/wine-host`, read only, with `WINEDLLPATH`) to run the four test programs through
  the real mmdevapi/winmm/dsound/xaudio2 with the output muted after measuring.

## 4. Next steps (in order)

1. Driver sources in `vendor/wine-audio/dlls/winecoreaudio.drv/` (`ios_mixer.[ch]`, `ios_audio.c`,
   `ios_output.c`, `ios_session.m`), `Makefile.in`, `configure.ac` (iOS frameworks: AudioToolbox,
   AVFAudio, CoreAudioTypes, Foundation), regenerate `configure`; commit.
2. `scripts/build-wine-ios.sh`: drop `--without-coreaudio` (harmless for trees without the port:
   their `configure.ac` defaults it to `no` under `--enable-winios`). Build in `build/wine-ios-audio`.
3. `scripts/dll-sets/audio.txt` from `scripts/dll-closure.py`, wire into `stage-wine-runtime.sh`.
4. `tests/pe-audio/` (wasapi, waveout, dsound, xaudio2; x86_64 and aarch64), `tests/audio/run.sh`
   (host tests of the mixer; the driver under the host Wine).
5. App build with `xcodebuild -derivedDataPath build/DD-audio` (no install).
6. Device test commands and expected log lines (section 6), OpenAL notes, final table.

## 5. Files changed in the main repository

| File | Shared? | Change |
|---|---|---|
| `docs/m4/audio.md` | no (mine) | this file |

Planned, not done: `scripts/build-wine-ios.sh` (shared, one line), `scripts/stage-wine-runtime.sh`
(shared, two small edits), `scripts/dll-sets/audio.txt` (new), `tests/pe-audio/*` (new),
`tests/audio/*` (new).

## 6. Device tests (for the main session)

Not available yet: the test programs do not exist. What is fixed already:

- Stage from the audio build: `WINE_BUILD=build/wine-ios-audio scripts/stage-all.sh --x64 --apps`,
  then build and install the app as usual.
- The lines to look for in `build/wine.log` will start with `audio: ` (session, route, one summary
  per stream) and each test program ends with one line `[name] ok ...` or the failing call.

## 7. Open problems

- Everything about RemoteIO and AVAudioSession can only be compiled here; it runs for the first time
  on the phone.
