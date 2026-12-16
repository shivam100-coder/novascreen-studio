# NovaScreen Studio

Native, offline Windows screen recorder by Novacraft Technology. No AI, browser runtime, Python, logins, or network access during recording.

## Download
Go to **Releases** for the portable x64 and x86 EXE files. The Windows build workflow compiles each architecture and runs an H.264/AAC encoder smoke test. No installer is needed. Unsigned builds may trigger Windows SmartScreen; check the release provenance before running.

## Use
1. Choose Primary screen, All monitors, Custom region (pixel coordinates), or Selected window. Window mode records the visible rectangle, not an occluded or minimized window.
2. For a 2 GB PC, start with Ultra Lite (up to 480p at 15 fps), webcam and zoom disabled. Windows itself uses memory, so available resources matter.
3. Optionally turn on default microphone, webcam overlay (first camera), cursor, click ripple, smooth click zoom, speaker click sound, camera position and size. Microphone and webcam require access under Windows privacy settings.
4. Choose recording folder and Start. **F8** pauses or resumes; **F9** stops. The window can minimize while recording.
5. After stop, the portable app finalizes MP4 (H.264 video and optional AAC audio). Play last and Folder open the relevant file or destination using Windows.
6. If recording fails, a .partial.mp4 may be left behind; do not assume a file interrupted before finalization is playable. Recording does not upload anything.

## Design and limits
* C++17, Win32, GDI capture, Windows Media Foundation H.264/AAC, waveIn microphone, optional Media Foundation webcam. No external DLLs or bundled model files.
* Real-time screen buffers are allocated only at the selected output resolution. The Windows encoder may use hardware acceleration if available; fallback behavior depends on Windows.
* Ultra Lite has low resolution and frame-rate targets, not a measured RAM guarantee. High-motion screens, webcam use, encoder availability, and CPU speed affect actual quality. MP4 output is capped at 1920 pixels wide, including all-monitor capture.
* Windows 10/11 desktop editions with Media Foundation are required (Windows N may need the Media Feature Pack). Both x86 and x64 builds are provided subject to CI success.
* This first release does not record system/desktop audio, include a video editor, annotation drawing or manual motion tracking. No 4K support. Camera selection is first available camera; audio selection is Windows default microphone. No AI features.
* Passwords and sensitive data can be visible in recordings; ensure all content and people in the recording are authorized. No hidden recording.
* Interactive screen, microphone, camera and low-memory hardware tests still need a real Windows desktop; CI only validates compilation and a generated video/audio sample.

## Build
Open an x64 or x86 Developer Command Prompt for Visual Studio 2022 and run:
```bat
build.bat
```
The GitHub Actions workflow builds both, runs a synthetic encoder smoke test and publishes portable binaries as GitHub Releases.

## Test checklist (real PC)
- Verify MP4 playback and visual orientation on a 480p recording.
- Confirm mic audio is audible, synchronized and paused with video.
- Verify webcam position, crop, camera permissions and round frame.
- Try custom region, multiple monitors, window occlusion, cursor, ripple, zoom.
- Verify F8/F9 while the application is minimized and close prompts while recording.
- Test a 10-minute 480p recording on a 2 GB machine; observe memory, CPU, frame drops and disk use.
