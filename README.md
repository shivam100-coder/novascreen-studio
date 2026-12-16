# NovaScreen Studio

Native, offline Windows screen recorder by Novacraft Technology. No AI, browser runtime, Python, logins, or network access during recording.

## 2.1 — Windows setup and support

- Choose the **NovaScreen-Setup-2.1** file matching your Windows architecture in Releases. Close the portable app before installing. Run Setup once. The installer adds NovaScreen Studio to Start and offers a desktop shortcut. It installs under your account in LocalAppData/Programs. The old standalone EXE remains separate.
- Open **About Us** to contact Novacraft Technology on WhatsApp at +916376612567. Clicking the contact button opens a wa.me link in your browser. No message is sent automatically.
- Finish recording, close the app, then use **Settings → Apps → NovaScreen Studio → Uninstall**. Recordings and drafts are retained.
- Use build.bat to compile the portable application. The Windows workflow compiles setup.iss with Inno Setup 6 and runs test-setup.ps1 on clean Windows runners to check both shortcuts, registration, installed app and removal.

## 2.0 — Recording tutorials

1. Select a source, folder and profile. Ultra Lite is the default. For clear text try Native 24 FPS if your PC can keep up. Enable smooth click zoom and pick 1.2×, 1.5× or 2×. Enlarging pixels cannot recover detail absent from the screen.
2. **System audio** records the default Windows playback endpoint using WASAPI loopback. Mic and system sound share one mono 44.1 kHz AAC track. Use headphones to avoid mic echo. Playback endpoints must support floating-point shared mix format. A device change can interrupt recording. Protected audio may be silent.
3. **Show Ctrl shortcuts** adds selected editing chords (C, V, X, Z, Y, S, A, P, F with Ctrl and optional Shift) to the output for about one second. This is off by default. It does not save typed text or create a key log.
4. With **Floating toolbar** enabled, drag the dark left edge to move it. F7 hides/shows it, F8 pauses and F9 stops. Draw with Pen, Arrow, Box or Circle. Pick a colour, undo, redo or clear. Right-click to return to Mouse. The toolbar tries to stay out of the recording. Check a test clip on your Windows version, especially with layered capture.
5. **Blur** softens a fixed screen rectangle. **Cover** fills it in the output. The live guide is an outline. Pause before revealing private data and draw the cover first. It applies once the drag ends. Neither follows a moving item or protects earlier frames. Confirm placement on a test recording. Clear removes covers too.
6. **History** shows MP4 files in the selected folder and NovaScreen Drafts, sorted by modification date with size. Double-click a row for preview. **In** and **Out** mark the playback positions. **Trim as...** exports the marked interval, **Cut as...** exports the rest. Pick a different path. Edits decode and re-encode locally, which takes time and may reduce quality. Ordinary **Save as...** retains the original stream. Editing targets NovaScreen recordings.
7. Recovery checkpoints are completed roughly every 30 seconds of capture. Normal Stop joins them without video re-encoding. Leave room for both the parts and the final file. If the app crashes, pick the same folder in **History** and open a completed **Recovery** part. Choose **Recover all...** to join the consecutive completed parts into a new MP4. The individual files stay in place. If a part is missing, use **Save a copy...** for later parts. The current partial file may not play. A crash in the first 30 seconds may leave no playable part. Only after successful publication are completed parts removed automatically.

The automated tests use synthetic media. They check preview and repeated takes, audio conversion, toolbar input, projected masks and ink, MP4 joining and decoded edited footage. Verify live capture, endpoint audio, F7, click zoom, pause, export and playback on your own hardware. Actual memory use on 2 GB hardware is unmeasured.

## 1.5 — Preview and Save as

- **Stop / F9** opens a preview of the finished MP4. Watch, pause, seek or replay. **Open in player** sends the MP4 to your Windows player if in-app playback is unavailable.
- **Save as...** lets you choose an MP4 name and folder. The app moves the original or copies it in the background with no re-encoding. **Preview last** reopens the latest take in this session. **Save a copy...** keeps an already saved original.
- **Keep draft** or closing the preview leaves the video in **NovaScreen Drafts** inside the recording folder. Older drafts remain there after the next recording or an app restart and take up disk space until you move or remove them. Cancelled or failed exports retain the source. **X → Yes** during capture still saves directly to the selected folder and exits.
- The Windows workflow tests Stop, F9, preview reopen, cancelling the choice, failed export, a Unicode file name, saving a copy and decoding the resulting MP4. It injects the file selection. Check native dialog interaction and audiovisual playback on a Windows desktop.

## 1.4 — Recording recovery and text clarity
- A fresh worker process handles each take. The main window shows the active save stage and never joins the camera thread. Once the MP4 has been finalized, released and renamed, a stuck cleanup worker gets a short grace period before it is stopped. The UI restores the controls or exits as requested.
- **F9 / Stop** finalizes the MP4 before preview. **X → Yes** saves and exits. If saving takes over 15 seconds, **Yes** continues waiting and **No** interrupts the worker, preserves any partial file and returns control to the recorder. Incomplete MP4 files may be unplayable. A failed save leaves the previous successful recording available under Preview last.
- **Native 24 FPS** uses the source dimensions up to 1920×1080. A 1366×768 desktop stays at 1366×768. The preset targets 8.5 Mbps before the zoom allowance. For 2 GB computers, Ultra Lite is still the default. Higher bitrates increase disk usage.
- Click zoom now reaches 1.18×, uses a native crop with cubic resampling for enlargement and reserves an additional third of the target bitrate while zoom is enabled. When dimensions match, pixels are copied directly. The output cannot create detail missing in the original.
- The Windows test runs consecutive sessions in the same UI with generated 1366×768 text, camera pixels and audio. It checks the normal stop, delayed device cleanup, writer timeout recovery and paused save-and-close. It decodes the finished MP4s and checks text contrast at peak zoom. It does not access a physical webcam or microphone.

## 1.3 — Save and close, maximize and full screen
- Press **X** or **Alt+F4** during recording. **Yes** stops capture, finishes the MP4 and exits. **No** leaves the recorder open. If capture has not started, Yes cancels the countdown. A save failure leaves the app open to report the error.
- **Stop / F9** saves and keeps the app open. Closing during finalization waits for the save without asking twice.
- Resize or maximize the window. Use **Full screen / F11** with NovaScreen focused to fill the current monitor. **Esc** or **F11** restores the previous window. The full-screen X button closes the app.
- To record the entire primary monitor choose **Full screen (primary monitor)** under Capture. Use **All monitors** for the whole desktop. The size of the studio window has no effect on the recording area.
- The Windows build runs a separate UI test with synthetic frames. It checks maximize, full-screen bounds and restore, clicks No and Yes in the close dialog, closes from pause and reopens the saved MP4.

## 1.2 — cursor stability
- Normal recording now uses SRCCOPY without CAPTUREBLT. Leave **Include layered windows** unchecked if the live pointer flickers. Enabling it restores the older capture path for transparent overlays that might otherwise be missing.
- **Show mouse cursor** controls the pointer drawn into the recording. It does not change the Windows pointer. NovaScreen keeps a private snapshot of the last shape, updates it on shape changes and bridges cursor query failures for up to 120 ms. Explicitly hidden or suppressed pointers disappear immediately. Animated cursor shapes are captured as a still image.
- Try **5s test recording** with **Show mouse cursor** on. Hold the pointer still, then move it over a link. Check both the live desktop and saved clip. If the problem persists, note whether it happens on the desktop, in playback or both.
- The Windows self-test checks the default raster operation, 120 offscreen frames with intermittent missing cursor samples, cursor shape changes, zoom, negative monitor coordinates, visibility and stale data, plus the previous video orientation tests. It cannot measure a physical monitor's flicker.

## 1.1 — recording orientation and sound
- The capture surface and encoder now both start from the top scanline. Camera pitch is normalized separately. Leave **Flip camera vertically** off unless your own camera driver needs it.
- Use **5s test recording** before a long take. It uses your selected settings, creates a draft, then opens the preview. Press F9 to stop a longer recording without bringing the studio into the video.
- Click zoom and ripple stay anchored at the click. The optional click sound is mixed directly into the file, including with the mic off. Existing recordings keep their original sound.
- The Balanced preset now targets 5.2 Mbps for clearer screen text. For a low-memory PC start with Ultra Lite. The timer shows elapsed capture time.
- The Windows test prepares a GDI frame with a bright top and dark bottom, composites a synthetic round camera at bottom right, encodes H.264/AAC and decodes the MP4 to check both orientations at 480p and 720p. It uses no private recordings.

## Download
Go to **Releases** for the portable x64 and x86 EXE files. The Windows build workflow compiles each architecture and runs an H.264/AAC encoder smoke test. The portable build can also run without Setup. Unsigned builds may trigger Windows SmartScreen; check the release provenance before running.

## Use
1. Choose Primary screen, All monitors, Custom region (pixel coordinates), or Selected window. Window mode records the visible rectangle, not an occluded or minimized window.
2. For a 2 GB PC, start with Ultra Lite (up to 480p at 15 fps), webcam and zoom disabled. Windows itself uses memory, so available resources matter.
3. Optionally turn on default microphone, webcam overlay (first camera), cursor, click ripple, smooth click zoom, soft recorded click, camera position and size. Microphone and webcam require access under Windows privacy settings.
4. Choose recording folder and Start. **F8** pauses or resumes; **F9** stops. The window can minimize while recording.
5. After stop, the portable app finalizes MP4 (H.264 video and optional AAC audio). Review your clip and select **Save as...** to choose its final name and folder.
6. If recording fails, a .partial.mp4 may be left in NovaScreen Drafts. do not assume a file interrupted before finalization is playable. Recording does not upload anything.

## Design and limits
* C++17, Win32, GDI capture, Windows Media Foundation H.264/AAC, waveIn microphone, optional Media Foundation webcam. No external DLLs or bundled model files.
* The screen buffer and optional zoom scratch buffer are bounded by the selected output resolution. The Windows encoder may use hardware acceleration if available; fallback behavior depends on Windows.
* Ultra Lite has low resolution and frame-rate targets, not a measured RAM guarantee. High-motion screens, webcam use, encoder availability, and CPU speed affect actual quality. MP4 output is capped at 1920 pixels wide, including all-monitor capture.
* Windows 10/11 desktop editions with Media Foundation are required (Windows N may need the Media Feature Pack). Both x86 and x64 builds are provided subject to CI success.
* Fixed rectangles do not track moving objects. No 4K support. Camera selection is first available camera; audio selection is Windows default microphone. No AI features.
* Passwords and sensitive data can be visible in recordings; ensure all content and people in the recording are authorized. No hidden recording.
* Interactive screen, microphone, camera and low-memory hardware tests still need a real Windows desktop; CI validates compilation and checks a decoded synthetic screen and camera composite.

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
