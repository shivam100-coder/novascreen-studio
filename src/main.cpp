#define _WIN32_WINNT 0x0A00
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mfplay.h>
#include <mmsystem.h>
#include <wrl/client.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <mutex>
#include <vector>
#include <string>
#include <algorithm>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <sstream>
#include <iomanip>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <initializer_list>
#include <cstdlib>
using Microsoft::WRL::ComPtr;
using namespace std::chrono;
namespace fs = std::filesystem;
static void check(HRESULT h, const char *context) {
    if (FAILED(h)) {
        std::ostringstream s;
        s << context << " (0x" << std::hex << (unsigned long)h << ")";
        throw std::runtime_error(s.str());
    }
}
static std::wstring wide(const std::string &s) { return std::wstring(s.begin(), s.end()); }

static HWND win = nullptr, statusBar = nullptr;
static std::atomic<bool> stopFlag{false}, pauseFlag{false}, working{false};
static std::atomic<int> frameCount{0}, secondsRecorded{0};

static std::wstring lastFile;
struct MFSession {
    HRESULT com;
    bool mf = false;
    MFSession() : com(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {
        if (FAILED(com))
            check(com, "COM");
        HRESULT hr = MFStartup(MF_VERSION);
        if (FAILED(hr)) {
            CoUninitialize();
            check(hr, "Media Foundation");
        }
        mf = true;
    }
    ~MFSession() {
        if (mf)
            MFShutdown();
        if (SUCCEEDED(com))
            CoUninitialize();
    }
};
class Mp4 {
    ComPtr<IMFSinkWriter> writer;
    DWORD video = 0, audio = 0;
    bool hasAudio = false, begun = false;
    int w, h, fps;
    LONGLONG audioFrames = 0;
    LONGLONG clickFrame = -10000;

  public:
    Mp4(const std::wstring &path, int width, int height, int rate, int bitrate, bool mic,
        IMFMediaType *decodedInput = nullptr)
        : hasAudio(mic), w(width), h(height), fps(rate) {
        ComPtr<IMFAttributes> opts;
        check(MFCreateAttributes(&opts, 2), "Writer attributes");
        opts->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        check(MFCreateSinkWriterFromURL(path.c_str(), nullptr, opts.Get(), &writer), "Create MP4");
        ComPtr<IMFMediaType> out, in;
        check(MFCreateMediaType(&out), "Video output type");
        out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        out->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
        out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(out.Get(), MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(out.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(out.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        check(writer->AddStream(out.Get(), &video), "H.264 encoder");
        check(MFCreateMediaType(&in), "Video input type");
        in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        in->SetUINT32(MF_MT_DEFAULT_STRIDE, w * 4);
        MFSetAttributeSize(in.Get(), MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(in.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(in.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        check(writer->SetInputMediaType(video, decodedInput ? decodedInput : in.Get(), nullptr),
              "RGB video input");
        if (mic) {
            out.Reset();
            in.Reset();
            check(MFCreateMediaType(&out), "AAC type");
            out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            out->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
            out->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 1);
            out->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 44100);
            out->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            out->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 12000);
            out->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
            check(writer->AddStream(out.Get(), &audio), "AAC encoder");
            check(MFCreateMediaType(&in), "PCM type");
            in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
            in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 1);
            in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 44100);
            in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 2);
            in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 88200);
            check(writer->SetInputMediaType(audio, in.Get(), nullptr), "PCM audio input");
        }
        check(writer->BeginWriting(), "Begin encoding");
        begun = true;
    }
    void sample(DWORD stream, const void *bytes, DWORD len, LONGLONG t, LONGLONG d) {
        ComPtr<IMFMediaBuffer> b;
        ComPtr<IMFSample> s;
        BYTE *p = nullptr;
        check(MFCreateMemoryBuffer(len, &b), "Buffer");
        check(b->Lock(&p, nullptr, nullptr), "Lock buffer");
        memcpy(p, bytes, len);
        b->Unlock();
        b->SetCurrentLength(len);
        check(MFCreateSample(&s), "Sample");
        s->AddBuffer(b.Get());
        s->SetSampleTime(t);
        s->SetSampleDuration(d);
        check(writer->WriteSample(stream, s.Get()), "Write recording");
    }
    void decoded(IMFSample *s, LONGLONG t) {
        s->SetSampleTime(t);
        s->DeleteItem(MFSampleExtension_DecodeTimestamp);
        s->SetUINT32(MFSampleExtension_Discontinuity, FALSE);
        check(writer->WriteSample(video, s), "Encode edit");
    }
    void frame(const void *p, LONGLONG t) { sample(video, p, w * h * 4, t, 10000000LL / fps); }
    void tick(LONGLONG timestamp) { clickFrame = timestamp * 44100 / 10000000; }
    void pcm(void *p, DWORD n) {
        if (!hasAudio || n < 2)
            return;
        n &= ~1u;
        LONGLONG next = audioFrames + n / 2;
        // Mix a short, low-volume tick only into the recorded audio. Never beep through speakers.
        auto bytes = static_cast<BYTE *>(p);
        for (LONGLONG j = std::max(audioFrames, clickFrame); j < std::min(next, clickFrame + 882); j++) {
            short v;
            auto addr = bytes + 2 * (j - audioFrames);
            memcpy(&v, addr, 2);
            double t = double(j - clickFrame) / 44100;
            int sound = (int)(3000 * std::sin(6.2831853 * 1450 * t) * std::exp(-t * 270));
            v = (short)std::clamp((int)v + sound, -32768, 32767);
            memcpy(addr, &v, 2);
        }
        sample(audio, p, n, audioFrames * 10000000 / 44100,
               (next * 10000000 / 44100) - (audioFrames * 10000000 / 44100));
        audioFrames = next;
    }
    void finish() {
        if (begun) {
            begun = false;
            check(writer->Finalize(), "Finalize MP4");
        }
    }
    ~Mp4() {
        if (begun)
            writer->Finalize();
    }
};
#include "media.h"
#include "audio.h"
struct MicInput {
    HWAVEIN handle = nullptr;
    struct Slot {
        WAVEHDR hdr{};
        std::vector<char> data;
        bool prepared = false;
    };
    Slot slots[6];
    bool running = false;
    int head = 0;
    void open() {
        WAVEFORMATEX f{};
        f.wFormatTag = WAVE_FORMAT_PCM;
        f.nChannels = 1;
        f.nSamplesPerSec = 44100;
        f.wBitsPerSample = 16;
        f.nBlockAlign = 2;
        f.nAvgBytesPerSec = 88200;
        if (waveInOpen(&handle, WAVE_MAPPER, &f, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)
            throw std::runtime_error(
                "Cannot open default microphone. Check Windows microphone permissions.");
        for (auto &s : slots) {
            s.data.resize(8820);
            s.hdr.lpData = s.data.data();
            s.hdr.dwBufferLength = (DWORD)s.data.size();
            if (waveInPrepareHeader(handle, &s.hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR)
                throw std::runtime_error("Prepare microphone");
            s.prepared = true;
        }
    }
    void start() {
        if (!handle || running)
            return;
        head = 0;
        for (auto &s : slots) {
            s.hdr.dwBytesRecorded = 0;
            if (waveInAddBuffer(handle, &s.hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR)
                throw std::runtime_error("Queue microphone");
        }
        if (waveInStart(handle) != MMSYSERR_NOERROR)
            throw std::runtime_error("Start microphone");
        running = true;
    }
    void drain(Mixer &writer, bool requeue) {
        if (!handle)
            return;
        for (int i = 0; i < 6; i++) {
            auto &s = slots[head];
            if (!s.prepared || !(s.hdr.dwFlags & WHDR_DONE))
                break;
            head = (head + 1) % 6;
            {
                if (s.hdr.dwBytesRecorded)
                    writer.pcm(s.data.data(), s.hdr.dwBytesRecorded);
                s.hdr.dwBytesRecorded = 0;
                if (requeue && waveInAddBuffer(handle, &s.hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR)
                    throw std::runtime_error("Microphone queue");
            }
        }
    }
    void pause(Mixer &w) {
        if (running) {
            waveInReset(handle);
            running = false;
            drain(w, false);
        }
    }
    ~MicInput() {
        if (handle) {
            waveInReset(handle);
            for (auto &s : slots)
                if (s.prepared)
                    waveInUnprepareHeader(handle, &s.hdr, sizeof(WAVEHDR));
            waveInClose(handle);
        }
    }
};
struct Surface {
    HDC screen = nullptr, dc = nullptr;
    HBITMAP bmp = nullptr, old = nullptr;
    void *bits = nullptr;
    int w, h;
    Surface(int width, int height) : w(width), h(height) {
        screen = GetDC(nullptr);
        dc = CreateCompatibleDC(screen);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = w; // Positive Media Foundation stride reads row zero as the top row.
        info.bmiHeader.biHeight = -h;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        bmp = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!screen || !dc || !bmp || !bits) {
            cleanup();
            throw std::runtime_error("Cannot allocate screen buffer");
        }
        old = (HBITMAP)SelectObject(dc, bmp);
        SetStretchBltMode(dc, h >= 720 ? HALFTONE : COLORONCOLOR);
        SetBrushOrgEx(dc, 0, 0, nullptr);
    }
    void cleanup() {
        if (dc && old)
            SelectObject(dc, old);
        if (bmp)
            DeleteObject(bmp);
        if (dc)
            DeleteDC(dc);
        if (screen)
            ReleaseDC(nullptr, screen);
    }
    ~Surface() { cleanup(); }
};
struct Camera {
    std::atomic<bool> quit{false}, ready{false}, failed{false};
    std::thread t;
    std::mutex mx;

    std::vector<BYTE> pixels;
    LONG w = 0, h = 0, stride = 0;
    void start() {
        t = std::thread([this] {
            try {
                MFSession mf;
                ComPtr<IMFAttributes> a;
                check(MFCreateAttributes(&a, 1), "Camera attributes");
                a->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                           MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
                IMFActivate **devices = nullptr;
                UINT32 count = 0;
                check(MFEnumDeviceSources(a.Get(), &devices, &count), "List cameras");
                ComPtr<IMFMediaSource> local;
                HRESULT act = count ? devices[0]->ActivateObject(IID_PPV_ARGS(&local)) : E_FAIL;
                for (UINT32 i = 0; i < count; i++)
                    devices[i]->Release();
                CoTaskMemFree(devices);
                check(act, "No camera or permission denied");
                if (quit) {
                    local->Shutdown();
                    return;
                }
                a.Reset();
                MFCreateAttributes(&a, 2);
                a->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
                ComPtr<IMFSourceReader> r;
                check(MFCreateSourceReaderFromMediaSource(local.Get(), a.Get(), &r), "Open camera");
                // Prefer a small native resolution to minimize memory and CPU use.
                DWORD best = 0;
                UINT32 bestScore = ~0u;
                for (DWORD i = 0;; i++) {
                    ComPtr<IMFMediaType> mt;
                    if (FAILED(r->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, i, &mt)))
                        break;
                    UINT32 x = 0, y = 0;
                    MFGetAttributeSize(mt.Get(), MF_MT_FRAME_SIZE, &x, &y);
                    if (!x || !y)
                        continue;
                    UINT32 score = (UINT32)(std::abs((int)x - 640) + std::abs((int)y - 480));
                    if (score < bestScore) {
                        best = i;
                        bestScore = score;
                    }
                }
                ComPtr<IMFMediaType> native;
                UINT32 cw = 640, ch = 480;
                if (SUCCEEDED(
                        r->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, best, &native))) {
                    MFGetAttributeSize(native.Get(), MF_MT_FRAME_SIZE, &cw, &ch);
                    r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, native.Get());
                }
                ComPtr<IMFMediaType> mt;
                MFCreateMediaType(&mt);
                mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
                MFSetAttributeSize(mt.Get(), MF_MT_FRAME_SIZE, cw, ch);
                check(r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, mt.Get()),
                      "Camera RGB conversion");
                mt.Reset();
                check(r->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &mt), "Camera format");
                MFGetAttributeSize(mt.Get(), MF_MT_FRAME_SIZE, &cw, &ch);
                UINT32 st = 0;
                if (FAILED(mt->GetUINT32(MF_MT_DEFAULT_STRIDE, &st)))
                    st = cw * 4;
                LONG pitch = (LONG)st;
                if (cw == 0 || ch == 0 || cw > 3840 || ch > 2160 || std::abs(pitch) < (LONG)(cw * 4))
                    throw std::runtime_error("Unsupported camera size");
                while (!quit) {
                    DWORD flags = 0;
                    ComPtr<IMFSample> sample;
                    HRESULT hr = r->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags,
                                               nullptr, &sample);
                    if (FAILED(hr) || flags & MF_SOURCE_READERF_ENDOFSTREAM)
                        break;
                    if (!sample)
                        continue;
                    ComPtr<IMFMediaBuffer> b;
                    if (FAILED(sample->ConvertToContiguousBuffer(&b)))
                        continue; // IMF2DBuffer reports a pointer to the visible top row even for
                                  // negative stride.
                    ComPtr<IMF2DBuffer> twoD;
                    BYTE *top = nullptr;
                    LONG step = pitch;
                    DWORD len = 0;
                    bool locked2D = SUCCEEDED(b.As(&twoD)) && SUCCEEDED(twoD->Lock2D(&top, &step));
                    if (!locked2D) {
                        if (FAILED(b->Lock(&top, nullptr, &len)))
                            continue;
                        if (len < (size_t)std::abs(step) * (ch - 1) + cw * 4) {
                            b->Unlock();
                            continue;
                        }
                        if (step < 0)
                            top += (size_t)(ch - 1) * std::abs(step);
                    }
                    if (std::abs(step) >= (LONG)cw * 4) {
                        std::lock_guard<std::mutex> l(mx);
                        w = (LONG)cw;
                        h = (LONG)ch;
                        stride = step;
                        pixels.resize((size_t)cw * ch * 4);
                        for (UINT32 y = 0; y < ch; y++)
                            memcpy(pixels.data() + (size_t)y * cw * 4, top + (ptrdiff_t)y * step, cw * 4);
                        ready = true;
                    }
                    if (locked2D)
                        twoD->Unlock2D();
                    else
                        b->Unlock();
                }
                r.Reset();
                local->Shutdown();
                if (!quit)
                    failed = true;
            } catch (...) {
                failed = true;
            }
        });
    }
    void draw(HDC dc, int x, int y, int size, bool round, bool flip = false) {
        std::lock_guard<std::mutex> l(mx);
        if (pixels.empty())
            return;
        int saved = SaveDC(dc);
        if (round) {
            HRGN clip = CreateEllipticRgn(x, y, x + size, y + size);
            SelectClipRgn(dc, clip);
            DeleteObject(clip);
        }
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        int crop = std::min(w, h);
        StretchDIBits(dc, x, flip ? y + size - 1 : y, size, flip ? -size : size, (w - crop) / 2,
                      (h - crop) / 2, crop, crop, pixels.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
        RestoreDC(dc, saved);
        if (round) {
            auto pen = CreatePen(PS_SOLID, 3, RGB(255, 255, 255));
            auto oldPen = SelectObject(dc, pen);
            auto oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Ellipse(dc, x, y, x + size, y + size);
            SelectObject(dc, oldBrush);
            SelectObject(dc, oldPen);
            DeleteObject(pen);
        }
    }
    void stop() {
        quit = true;
        if (t.joinable())
            t.join();
    }
    ~Camera() { stop(); }
};
// Only the offscreen capture DC is drawn to. Never change the user's system pointer.
class RecordedPointer {
    HCURSOR source = nullptr;
    HICON snapshot = nullptr;
    POINT hotspot{}, point{};
    ULONGLONG lastSeen = 0;
    bool visible = false;
    bool refresh(HCURSOR current) {
        if (current == source && snapshot)
            return true;
        HICON icon = CopyIcon(current);
        if (!icon)
            return false;
        ICONINFO info{};
        if (!GetIconInfo(icon, &info)) {
            DestroyIcon(icon);
            return false;
        }
        if (info.hbmMask)
            DeleteObject(info.hbmMask);
        if (info.hbmColor)
            DeleteObject(info.hbmColor);
        if (snapshot)
            DestroyIcon(snapshot);
        snapshot = icon;
        source = current;
        hotspot = {(LONG)info.xHotspot, (LONG)info.yHotspot};
        return true;
    }

  public:
    RecordedPointer() = default;
    RecordedPointer(const RecordedPointer &) = delete;
    RecordedPointer &operator=(const RecordedPointer &) = delete;
    ~RecordedPointer() {
        if (snapshot)
            DestroyIcon(snapshot);
    }
    void reset() {
        visible = false;
        source = nullptr;
    }
    // Ignore brief query failures, but honor deliberate hiding (typing or touch) immediately.
    bool update(const CURSORINFO *ci, ULONGLONG now) {
        if (ci && (!(ci->flags & CURSOR_SHOWING) || (ci->flags & 2u))) {
            reset();
            return false;
        }
        if (ci) {
            point = ci->ptScreenPos;
            if (ci->hCursor && refresh(ci->hCursor)) {
                lastSeen = now;
                visible = true;
            }
        }
        if (now - lastSeen > 120)
            visible = false;
        return visible;
    }
    bool draw(HDC dc, int sx, int sy, int vw, int vh, int w, int h) const {
        if (!visible || !snapshot || point.x < sx || point.x >= sx + vw || point.y < sy ||
            point.y >= sy + vh)
            return false;
        int x = MulDiv(point.x - sx, w, vw) - hotspot.x;
        int y = MulDiv(point.y - sy, h, vh) - hotspot.y;
        return DrawIconEx(dc, x, y, snapshot, 0, 0, 0, nullptr, DI_NORMAL) != FALSE;
    }
};
static LONG readValue(volatile LONG &x);
#include "ink.h"
struct Config {
    bool system = false, shortcuts = false;
    int zoomPercent = 20;
    RECT area{};
    int height = 480, fps = 15, bitrate = 1300000, countdown = 3, cameraSize = 22, camPosition = 0;
    bool layered = false, flipCam = false, mic = false, camera = false, round = true, cursor = true,
         ripple = true, zoom = false, clickSound = false;
    std::wstring path;
};
static DWORD captureOperation(const Config &c) { return SRCCOPY | (c.layered ? CAPTUREBLT : 0); }
static void drawHighlight(HDC dc, int x, int y, int radius, COLORREF color) {
    HPEN pen = CreatePen(PS_SOLID, 3, color);
    auto old = SelectObject(dc, pen), brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, x - radius, y - radius, x + radius, y + radius);
    SelectObject(dc, brush);
    SelectObject(dc, old);
    DeleteObject(pen);
}
enum FinishCode : WPARAM { Failed, Saved, Cancelled };
struct BeforeCaptureCancelled {};
static bool uiTest = false;
// One recording, one child process. A blocked camera or encoder must never
// own the UI, and a new take must not inherit state from the previous one.
enum Stage : LONG {
    Starting,
    Countdown,
    OpeningCamera,
    OpeningWriter,
    Capturing,
    Paused,
    Draining,
    Finalizing,
    Publishing,
    Cleaning
};
struct SessionData {
    LiveData live;
    DWORD magic, owner;
    RECT area;
    int height, fps, bitrate, countdown, cameraSize, camPosition;
    bool layered, flipCam, mic, camera, round, cursor, ripple, zoom, clickSound, synthetic, stuckCleanup,
        stuckWriter;
    wchar_t path[1024], detail[1600];
    volatile LONG stop, pause, frames, seconds, stage, remaining, done;
};
static SessionData *shared = nullptr;
static LONG readValue(volatile LONG &x) { return InterlockedCompareExchange(&x, 0, 0); }
static void stage(Stage v) { InterlockedExchange(&shared->stage, v); }
static bool stopped() { return readValue(shared->stop) != 0; }
static bool pausedByUser() { return readValue(shared->pause) != 0; }
static void complete(FinishCode result, const std::wstring &message) {
    wcsncpy_s(shared->detail, message.c_str(), _TRUNCATE);
    stage(Cleaning);
    InterlockedExchange(&shared->done, 1 + (LONG)result);
}
struct CaptureSession {
    HANDLE mapping = nullptr, process = nullptr, job = nullptr;
    SessionData *data = nullptr;
    std::wstring path;
    ULONGLONG stoppedAt = 0, completedAt = 0;
    bool prompted = false;
    void clean() {
        if (job)
            CloseHandle(job);
        if (process)
            CloseHandle(process);
        if (data)
            UnmapViewOfFile(data);
        if (mapping)
            CloseHandle(mapping);
        job = process = mapping = nullptr;
        data = nullptr;
        stoppedAt = completedAt = 0;
        prompted = false;
    }
    ~CaptureSession() { clean(); }
    void launch(const Config &c, bool synthetic, bool stuckCleanup = false, bool stuckWriter = false) {
        if (process)
            throw std::runtime_error("Recording already in progress");
        path = c.path;
        if (path.size() >= 1024)
            throw std::runtime_error("Please choose a shorter folder name");
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(SessionData),
                                     nullptr);
        if (!mapping)
            throw std::runtime_error("Create recording session");
        data = (SessionData *)MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SessionData));
        if (!data)
            throw std::runtime_error("Map recording session");
        ZeroMemory(data, sizeof(*data));
        data->magic = 0x4E533230;
        data->owner = GetCurrentProcessId();
        data->synthetic = synthetic;
        data->stuckCleanup = stuckCleanup;
        data->stuckWriter = stuckWriter;
        wcscpy_s(data->path, path.c_str());
        data->area = c.area;
        data->live.system = c.system;
        data->live.shortcuts = c.shortcuts;
        data->live.zoomPercent = c.zoomPercent;
        data->height = c.height;
        data->fps = c.fps;
        data->bitrate = c.bitrate;
        data->countdown = c.countdown;
        data->cameraSize = c.cameraSize;
        data->camPosition = c.camPosition;
        data->layered = c.layered;
        data->flipCam = c.flipCam;
        data->mic = c.mic;
        data->camera = c.camera;
        data->round = c.round;
        data->cursor = c.cursor;
        data->ripple = c.ripple;
        data->zoom = c.zoom;
        data->clickSound = c.clickSound;
        wchar_t exe[32768] = {};
        if (!GetModuleFileNameW(nullptr, exe, 32768))
            throw std::runtime_error("Find executable");
        std::wstring cmd =
            L"\"" + std::wstring(exe) + L"\" --capture-session " + std::to_wstring((uintptr_t)mapping);
        job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job ||
            !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
            throw std::runtime_error("Initialize session guard");
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        std::vector<BYTE> storage(bytes);
        si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)storage.data();
        if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &bytes))
            throw std::runtime_error("Initialize process settings");
        PROCESS_INFORMATION proc{};
        BOOL ok = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                            &mapping, sizeof(mapping), nullptr, nullptr) &&
                  CreateProcessW(exe, cmd.data(), nullptr, nullptr, TRUE,
                                 CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                                 &si.StartupInfo, &proc);
        DeleteProcThreadAttributeList(si.lpAttributeList);
        if (!ok)
            throw std::runtime_error("Start recording process");
        process = proc.hProcess;
        bool launched = AssignProcessToJobObject(job, process) && ResumeThread(proc.hThread) != DWORD(-1);
        CloseHandle(proc.hThread);
        if (!launched) {
            TerminateProcess(process, 1);
            throw std::runtime_error("Unable to start isolated recording");
        }
    }
} session;
// Interpolating cubic kernel: read only the native desktop crop, before
// camera and cursor compositing. Cache four horizontal rows, not a video queue.
struct ZoomSampler {
    struct Tap {
        int pos[4];
        int coeff[4];
    };
    std::unique_ptr<Surface> crop;
    std::vector<Tap> xs, ys;
    std::vector<short> rows;
    int prevW = 0, prevH = 0;
    static void taps(std::vector<Tap> &table, int n, int out) {
        table.resize(out);
        for (int x = 0; x < out; x++) {
            double p = (x + .5) * n / out - .5;
            int i = (int)std::floor(p);
            double t = p - i;
            auto &a = table[x];
            for (int k = 0; k < 4; k++)
                a.pos[k] = std::clamp(i + k - 1, 0, n - 1);
            a.coeff[0] = (int)std::lround(-128 * t * (1 - t) * (1 - t));
            a.coeff[2] = (int)std::lround(128 * t * (1 + 4 * t - 3 * t * t));
            a.coeff[3] = (int)std::lround(-128 * t * t * (1 - t));
            a.coeff[1] = 256 - a.coeff[0] - a.coeff[2] - a.coeff[3];
        }
    }
    void scale(Surface &out, int vw, int vh) {
        int w = out.w, h = out.h;
        if (prevW != vw || prevH != vh) {
            taps(xs, vw, w);
            taps(ys, vh, h);
            prevW = vw;
            prevH = vh;
        }
        rows.resize((size_t)w * 16);
        int tags[4] = {-1, -1, -1, -1};
        auto dst = (BYTE *)out.bits;
        GdiFlush();
        for (int y = 0; y < h; y++) {
            const auto &ty = ys[y];
            short *buf[4];
            for (int j = 0; j < 4; j++) {
                int line = ty.pos[j], slot = line % 4;
                short *row = buf[j] = rows.data() + slot * w * 4;
                if (tags[slot] == line)
                    continue;
                tags[slot] = line;
                const BYTE *src = (BYTE *)crop->bits + line * crop->w * 4;
                for (int x = 0; x < w; x++) {
                    const auto &tx = xs[x];
                    for (int b = 0; b < 3; b++) {
                        int sum = 0;
                        for (int k = 0; k < 4; k++)
                            sum += tx.coeff[k] * src[4 * tx.pos[k] + b];
                        row[x * 4 + b] = (short)((sum + 128) >> 8);
                    }
                    row[x * 4 + 3] = 255;
                }
            }
            for (int i = 0; i < w * 4; i++) {
                int sum = 0;
                for (int j = 0; j < 4; j++)
                    sum += ty.coeff[j] * buf[j][i];
                dst[i] = (BYTE)std::clamp((sum + 128) >> 8, 0, 255);
            }
            dst += w * 4;
        }
    }
    bool capture(Surface &out, HDC src, int sx, int sy, int vw, int vh, DWORD op, bool zoomed) {
        if (vw == out.w && vh == out.h)
            return BitBlt(out.dc, 0, 0, out.w, out.h, src, sx, sy, op) != FALSE;
        if (zoomed && vw <= out.w && vh <= out.h) {
            if (!crop)
                crop = std::make_unique<Surface>(out.w, out.h);
            if (!BitBlt(crop->dc, 0, 0, vw, vh, src, sx, sy, op))
                return false;
            scale(out, vw, vh);
            return true;
        }
        return StretchBlt(out.dc, 0, 0, out.w, out.h, src, sx, sy, vw, vh, op) != FALSE;
    }
};

static void record(Config c) {
    std::wstring message;
    FinishCode result = Failed;
    bool createdTemp = false;
    std::wstring temp = c.path + L".partial.mp4";
    try {
        MFSession mf;
        int captured = 0;
        for (int i = c.countdown; i > 0 && !stopped(); i--) {
            InterlockedExchange(&shared->remaining, i);
            stage(Countdown);
            for (int j = 0; j < 10 && !stopped(); j++)
                Sleep(100);
        }
        if (stopped())
            throw BeforeCaptureCancelled{};
        int sw = c.area.right - c.area.left, sh = c.area.bottom - c.area.top;
        if (sw <= 0 || sh <= 0)
            throw std::runtime_error("Invalid capture region");
        int h = std::min(c.height, sh) & ~1, w = (int)((double)sw * h / sh) & ~1;
        if (w > 1920) {
            w = 1920;
            h = (int)((double)sh * w / sw) & ~1;
        }
        if (w < 16 || h < 16)
            throw std::runtime_error("Capture area too small");
        Surface surface(w, h);
        ZoomSampler scaler;
        LiveRenderer renderer;
        std::vector<std::wstring> parts;
        std::unique_ptr<Surface> pattern;
        if (uiTest) {
            pattern = std::make_unique<Surface>(sw, sh);
            PatBlt(pattern->dc, 0, 0, sw, sh, WHITENESS);
            SetTextColor(pattern->dc, RGB(15, 25, 30));
            SetBkMode(pattern->dc, TRANSPARENT);
            for (int line = 0; line < sh; line += 26)
                TextOutW(pattern->dc, sw / 2 - 80, line, L"NovaScreen 123456", 17);
        }

        RecordedPointer pointer;
        Camera camera;
        if (uiTest && c.camera) {
            camera.w = camera.h = 80;
            camera.pixels.assign(80 * 80 * 4, 128);
            camera.ready = true;
        }
        if (c.camera && !uiTest) {
            stage(OpeningCamera);
            camera.start();
            for (int i = 0; i < 50 && !camera.ready && !camera.failed && !stopped(); i++)
                Sleep(100);
            if (stopped())
                throw BeforeCaptureCancelled{};
            if (!camera.ready)
                throw std::runtime_error(
                    "Camera unavailable. Check camera permission or switch overlay off.");
        }
        {
            stage(OpeningWriter);
            MicInput mic;
            {
                bool sound = c.mic || c.clickSound || c.system;
                auto createWriter = [&] {
                    return std::make_unique<Mp4>(temp, w, h, c.fps, c.bitrate, sound);
                };
                auto writer = createWriter();
                createdTemp = true;
                Mixer mix;
                mix.useMic = c.mic;
                mix.useDesktop = c.system;
                if (c.system && !uiTest)
                    mix.open();
                Tick base = 0;
                auto checkpoint = [&] {
                    writer->finish();
                    writer.reset();
                    auto name = partName(c.path, (int)parts.size() + 1);
                    if (!MoveFileExW(temp.c_str(), name.c_str(), MOVEFILE_WRITE_THROUGH))
                        throw std::runtime_error("Cannot save recovery part");
                    parts.push_back(name);
                };
                if (c.mic && !uiTest) {
                    mic.open();
                    mic.start();
                }
                stage(Capturing);
                auto start = steady_clock::now(), next = start, clickTime = start - seconds(10);
                auto paused = steady_clock::duration::zero();
                bool oldDown = false;
                POINT anchor{};
                double smooth = 0, from = 0;
                POINT previous{}, focus{};
                const auto interval = nanoseconds(1000000000LL / c.fps);
                LONGLONG last = -1;
                while (!stopped()) {
                    if (pausedByUser()) {
                        auto p = steady_clock::now();
                        stage(Paused);
                        mic.pause(mix);
                        mix.poll();
                        if (sound)
                            mix.flush(*writer, std::max<Tick>(0, last - base + secondTicks / c.fps) *
                                                   44100 / secondTicks);
                        mix.pause();
                        pointer.reset();
                        while (pausedByUser() && !stopped())
                            Sleep(40);
                        paused += steady_clock::now() - p;
                        next = steady_clock::now();
                        if (!stopped() && c.mic)
                            mic.start();
                        if (!stopped())
                            mix.resume();
                        stage(Capturing);
                        continue;
                    }
                    auto now = steady_clock::now();
                    if (now < next) {
                        mic.drain(mix, true);
                        mix.poll();
                        Sleep(2);
                        continue;
                    }
                    next = std::max(next + interval, now + interval / 4);
                    Tick ts = std::max<Tick>(
                        last + 1, duration_cast<nanoseconds>(now - start - paused).count() / 100);
                    if (ts - base >= (uiTest ? secondTicks : secondTicks * 30) && captured) {
                        if (sound)
                            mix.flush(*writer, (ts - base) * 44100 / secondTicks);
                        checkpoint();
                        base = ts;
                        mix.written = 0;
                        writer = createWriter();
                    }
                    renderer.update(shared->live);
                    if (c.shortcuts && !uiTest)
                        renderer.keys();
                    POINT mouse{};
                    CURSORINFO ci{};
                    ci.cbSize = sizeof(ci);
                    const bool gotPointer = c.cursor && GetCursorInfo(&ci);
                    if (gotPointer)
                        mouse = ci.ptScreenPos;
                    else
                        GetCursorPos(&mouse);
                    if (c.cursor)
                        pointer.update(gotPointer ? &ci : nullptr, GetTickCount64());
                    bool pressed = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0 ||
                                   (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
                    bool click = pressed && !oldDown;
                    oldDown = pressed;
                    if (uiTest)
                        click = false;
                    if (uiTest && captured == 0) {
                        mouse = {sw / 2, sh / 2};
                        click = true;
                    }
                    if (click && !uiTest) {
                        HWND pointed = WindowFromPoint(mouse);
                        if (pointed) {
                            DWORD owner = 0;
                            GetWindowThreadProcessId(pointed, &owner);
                            if (owner == shared->owner)
                                click = false;
                        }
                    }
                    if (click && PtInRect(&c.area, mouse)) {
                        clickTime = now;
                        previous = smooth > 0 ? focus : mouse;
                        from = smooth;
                        anchor = mouse;
                        if (c.clickSound)
                            writer->tick(ts - base);
                    }
                    double elapsed = duration<double>(now - clickTime).count();
                    auto ease = [](double t) {
                        t = std::clamp(t, 0., 1.);
                        return t * t * (3 - 2 * t);
                    };
                    double v = ease(elapsed / .28);
                    smooth = (from + (1 - from) * v) * (1 - ease((elapsed - 1.1) / .42));
                    focus = {(LONG)std::lround(previous.x + (anchor.x - previous.x) * v),
                             (LONG)std::lround(previous.y + (anchor.y - previous.y) * v)};
                    double z = c.zoom ? 1.0 + c.zoomPercent * .01 * smooth : 1.;
                    int vw = (int)std::lround(sw / z), vh = (int)std::lround(sh / z);
                    int sx = std::clamp(focus.x - vw / 2, c.area.left, c.area.right - vw),
                        sy = std::clamp(focus.y - vh / 2, c.area.top, c.area.bottom - vh);
                    if (!scaler.capture(surface, uiTest ? pattern->dc : surface.screen, sx, sy, vw, vh,
                                        captureOperation(c), z > 1.0))
                        throw std::runtime_error(
                            "Screen capture failed (secure desktop or display disconnected)");
                    renderer.paint(surface, sx, sy, vw, vh);
                    if (c.cursor)
                        pointer.draw(surface.dc, sx, sy, vw, vh, w, h);
                    if (c.ripple && elapsed < 0.45)
                        drawHighlight(surface.dc, (anchor.x - sx) * w / vw, (anchor.y - sy) * h / vh,
                                      10 + (int)(elapsed * 39), RGB(247, 168, 25));
                    if (c.camera) {
                        int size = std::min(std::min(w, h) - 8, std::max(48, h * c.cameraSize / 100));
                        int x = c.camPosition % 2 == 0 ? w - size - 14 : 14;
                        int y = c.camPosition < 2 ? h - size - 14 : 14;
                        camera.draw(surface.dc, std::clamp(x, 0, w - size), std::clamp(y, 0, h - size),
                                    size, c.round, c.flipCam);
                    }
                    GdiFlush();
                    writer->frame(surface.bits, ts - base);
                    last = ts;
                    InterlockedExchange(&shared->frames, ++captured);
                    InterlockedExchange(&shared->seconds, (int)(ts / 10000000));
                    mic.drain(mix, true);
                    mix.poll();
                    if (sound)
                        mix.flush(*writer, (ts - base) * 44100 / secondTicks - 5292);
                }
                camera.quit = true;
                stage(Draining);
                mic.pause(mix);
                mix.poll();
                if (sound && captured)
                    mix.flush(*writer, (last - base + secondTicks / c.fps) * 44100 / secondTicks);
                mix.pause();
                if (!captured)
                    throw BeforeCaptureCancelled{};
                stage(Finalizing);
                if (uiTest && shared->stuckWriter)
                    Sleep(25000);
                if (parts.empty())
                    writer->finish();
                else {
                    checkpoint();
                    joinParts(parts, temp);
                }
            } // Release the writer before closing drivers.
            stage(Publishing);
            if (!MoveFileExW(temp.c_str(), c.path.c_str(), MOVEFILE_WRITE_THROUGH))
                throw std::runtime_error(
                    "Could not rename recording. The temporary MP4 may be recoverable.");
            for (auto &name : parts)
                DeleteFileW(name.c_str());
            complete(Saved, L"Saved: " + c.path);
            if (uiTest && shared->stuckCleanup)
                Sleep(25000);
            return;
        }
    } catch (const BeforeCaptureCancelled &) {
        result = Cancelled;
        if (createdTemp && readValue(shared->frames) == 0)
            DeleteFileW(temp.c_str());
        message = L"Cancelled before recording started.";
    } catch (const std::exception &e) {
        message = L"Recording stopped: " + wide(e.what());
        if (GetFileAttributesW(temp.c_str()) != INVALID_FILE_ATTRIBUTES)
            message += L"\nTemporary file: " + temp;
    }
    complete(result, message);
}
static int childSession(LPWSTR arg) {
    wchar_t *tail = nullptr;
    auto value = wcstoull(arg, &tail, 10);
    if (!value || *tail)
        return 2;
    HANDLE mem = (HANDLE)(uintptr_t)value;
    shared = (SessionData *)MapViewOfFile(mem, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SessionData));
    if (!shared || shared->magic != 0x4E533230 || !shared->owner || shared->path[1023])
        return 3;
    Config c;
    c.area = shared->area;
    c.system = shared->live.system;
    c.shortcuts = shared->live.shortcuts;
    c.zoomPercent = shared->live.zoomPercent;
    c.height = shared->height;
    c.fps = shared->fps;
    c.bitrate = shared->bitrate;
    c.countdown = shared->countdown;
    c.cameraSize = shared->cameraSize;
    c.camPosition = shared->camPosition;
    c.layered = shared->layered;
    c.flipCam = shared->flipCam;
    c.mic = shared->mic;
    c.camera = shared->camera;
    c.round = shared->round;
    c.cursor = shared->cursor;
    c.ripple = shared->ripple;
    c.zoom = shared->zoom;
    c.clickSound = shared->clickSound;
    c.path = shared->path;
    uiTest = shared->synthetic;
    record(c);
    UnmapViewOfFile(shared);
    CloseHandle(mem);
    return 0;
}
enum {
    ID_MODE = 100,
    ID_PROFILE,
    ID_MIC,
    ID_CAMERA,
    ID_ROUND,
    ID_CURSOR,
    ID_RIPPLE,
    ID_ZOOM,
    ID_SOUND,
    ID_COUNT,
    ID_POSITION,
    ID_SIZE,
    ID_X,
    ID_Y,
    ID_W,
    ID_H,
    ID_WINDOW,
    ID_MINIMIZE,
    ID_START,
    ID_PAUSE,
    ID_STOP,
    ID_OPEN,
    ID_FOLDER,
    ID_BROWSE,
    ID_DEST,
    ID_REFRESH,
    ID_FLIP,
    ID_TRIAL,
    ID_LAYERED,
    ID_FULL,
    ID_EXIT,
    ID_SYSTEM,
    ID_KEYS,
    ID_SCALE,
    ID_TOOLS,
    ID_ABOUT,
    ID_HISTORY,
    ID_RECOVER,
    ID_TIMER = 301
};
static HFONT sectionFont = nullptr, regular = nullptr, big = nullptr, smallFont = nullptr;
static HBRUSH bg = nullptr, brand = nullptr;
static std::vector<HWND> mutableControls;
static std::vector<HWND> windowList;
static HWND timerLabel = nullptr, infoLabel = nullptr;
static HWND control(int id) { return GetDlgItem(win, id); }
static std::wstring getText(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring s(n + 1, L'\0');
    GetWindowTextW(h, s.data(), n + 1);
    s.resize(n);
    return s;
}
static void put(int id, const std::wstring &s) { SetWindowTextW(control(id), s.c_str()); }
static int selection(int id) { return (int)SendMessageW(control(id), CB_GETCURSEL, 0, 0); }
static bool checked(int id) { return SendMessageW(control(id), BM_GETCHECK, 0, 0) == BST_CHECKED; }
static int number(int id, int lo, int hi) {
    auto s = getText(control(id));
    size_t n = 0;
    int v = std::stoi(s, &n);
    if (n != s.size() || v < lo || v > hi)
        throw std::runtime_error("Region value out of range");
    return v;
}
struct LayoutItem {
    HWND child;
    int x, y, w, h;
};
static std::vector<LayoutItem> items;
static bool fullScreen = false, exitAfterSave = false, closePrompt = false;
static WINDOWPLACEMENT previousPlacement{sizeof(WINDOWPLACEMENT)};
static LONG_PTR previousStyle = 0;
static int panelLeft = 0, headerHeight = 79;
static constexpr DWORD studioStyle = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
static void layout(HWND hwnd) {
    if (items.empty() || IsIconic(hwnd))
        return;
    RECT area{};
    GetClientRect(hwnd, &area);
    int width = area.right, height = area.bottom;
    if (width <= 0 || height <= 0)
        return;
    int panelWidth = std::min(width, 1120);
    panelLeft = (width - panelWidth) / 2;
    int panelHeight = std::min(height, 850);
    headerHeight = std::clamp(MulDiv(79, panelHeight, 660), 63, 90);
    HDWP batch = BeginDeferWindowPos((int)items.size());
    for (const auto &i : items) {
        const int x = panelLeft + MulDiv(i.x, panelWidth, 780);
        int y = MulDiv(i.y, panelHeight, 660);
        int w = MulDiv(i.x + i.w, panelWidth, 780) - (x - panelLeft);
        int h = i.h;
        if (i.y < 79)
            y = (headerHeight - h) / 2;
        else if (i.h != 180)
            h = std::max(20, std::min(i.h, MulDiv(i.h, panelHeight, 660)));
        if (batch)
            batch = DeferWindowPos(batch, i.child, nullptr, x, y, w, h, SWP_NOACTIVATE | SWP_NOZORDER);
        else
            MoveWindow(i.child, x, y, w, h, TRUE);
    }
    if (batch)
        EndDeferWindowPos(batch);
    InvalidateRect(hwnd, nullptr, TRUE);
}
static void toggleFull(HWND hwnd) {
    if (IsIconic(hwnd))
        return;
    if (!fullScreen) {
        MONITORINFO mi{sizeof(mi)};
        if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi) ||
            !GetWindowPlacement(hwnd, &previousPlacement))
            return;
        if (IsZoomed(hwnd))
            ShowWindow(hwnd, SW_RESTORE);
        previousStyle = GetWindowLongPtrW(hwnd, GWL_STYLE);
        fullScreen = true;
        SetWindowLongPtrW(hwnd, GWL_STYLE, (previousStyle & ~(LONG_PTR)WS_OVERLAPPEDWINDOW) | WS_POPUP);
        const RECT &r = mi.rcMonitor;
        SetWindowPos(hwnd, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    } else {
        fullScreen = false;
        SetWindowLongPtrW(hwnd, GWL_STYLE, previousStyle);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER);
        SetWindowPlacement(hwnd, &previousPlacement);
    }
    put(ID_FULL, fullScreen ? L"Exit full screen" : L"Full screen  F11");
    ShowWindow(control(ID_EXIT), fullScreen ? SW_SHOWNA : SW_HIDE);
    layout(hwnd);
}
static bool handleScreenKey(HWND hwnd, const MSG &m) {
    if (m.message != WM_KEYDOWN || !IsWindowEnabled(hwnd))
        return false;
    if (m.wParam != VK_F11 && !(fullScreen && m.wParam == VK_ESCAPE))
        return false;
    if (!(m.lParam & (1LL << 30)))
        toggleFull(hwnd);
    return true;
}
static HWND add(const wchar_t *klass, const wchar_t *text, DWORD style, int x, int y, int w, int h,
                int id = 0, bool mutableItem = false) {
    HWND hnd = CreateWindowExW((wcscmp(klass, L"EDIT") == 0 ? WS_EX_CLIENTEDGE : 0), klass, text,
                               WS_CHILD | WS_VISIBLE | style, x, y, w, h, win, (HMENU)(INT_PTR)id,
                               GetModuleHandleW(nullptr), nullptr);
    items.push_back({hnd, x, y, w, h});
    SendMessageW(hnd, WM_SETFONT, (WPARAM)regular, TRUE);
    if (mutableItem)
        mutableControls.push_back(hnd);
    return hnd;
}
static void label(const wchar_t *s, int x, int y, int w = 180, int h = 21) {
    auto controlLabel = add(L"STATIC", s, SS_NOPREFIX, x, y, w, h);
    if (s[0] == L'0')
        SendMessageW(controlLabel, WM_SETFONT, (WPARAM)sectionFont, TRUE);
}
static void combo(int id, int x, int y, int w, std::initializer_list<const wchar_t *> items,
                  int sel = 0) {
    HWND h = add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, x, y, w, 180, id, true);
    for (auto s : items)
        SendMessageW(h, CB_ADDSTRING, 0, (LPARAM)s);
    SendMessageW(h, CB_SETCURSEL, sel, 0);
}
static void checkBox(int id, const wchar_t *s, int x, int y, int w, bool on) {
    HWND h = add(L"BUTTON", s, BS_AUTOCHECKBOX | WS_TABSTOP, x, y, w, 25, id, true);
    SendMessageW(h, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
}
static void button(int id, const wchar_t *s, int x, int y, int w, int h = 34, bool mut = false) {
    add(L"BUTTON", s, BS_OWNERDRAW | WS_TABSTOP, x, y, w, h, id, mut);
}
static void edit(int id, const wchar_t *s, int x, int y, int w) {
    add(L"EDIT", s, WS_TABSTOP | ES_AUTOHSCROLL, x, y, w, 27, id, true);
}
static BOOL CALLBACK enumWindow(HWND h, LPARAM) {
    if (h == win || !IsWindowVisible(h) || GetWindow(h, GW_OWNER) || !GetWindowTextLengthW(h))
        return TRUE;
    std::wstring s = getText(h);
    if (s.empty())
        return TRUE;
    windowList.push_back(h);
    SendMessageW(control(ID_WINDOW), CB_ADDSTRING, 0, (LPARAM)s.c_str());
    return TRUE;
}
static void refreshWindows() {
    windowList.clear();
    SendMessageW(control(ID_WINDOW), CB_RESETCONTENT, 0, 0);
    EnumWindows(enumWindow, 0);
    if (!windowList.empty())
        SendMessageW(control(ID_WINDOW), CB_SETCURSEL, 0, 0);
}
static void modeChanged() {
    int mode = selection(ID_MODE);
    for (int id : {ID_X, ID_Y, ID_W, ID_H})
        EnableWindow(control(id), !working && mode == 2);
    EnableWindow(control(ID_WINDOW), !working && mode == 3);
    EnableWindow(control(ID_REFRESH), !working && mode == 3);
}
static std::wstring defaultFolder() {
    PWSTR p = nullptr;
    std::wstring path;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &p))) {
        path = p;
        CoTaskMemFree(p);
    } else {
        wchar_t buf[MAX_PATH];
        GetTempPathW(MAX_PATH, buf);
        path = buf;
    }
    return (fs::path(path) / L"NovaScreen").wstring();
}
static void browseFolder() {
    IFileDialog *d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d))))
        return;
    DWORD f = 0;
    d->GetOptions(&f);
    d->SetOptions(f | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    if (SUCCEEDED(d->Show(win))) {
        IShellItem *item = nullptr;
        if (SUCCEEDED(d->GetResult(&item))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                put(ID_DEST, p);
                CoTaskMemFree(p);
            }
            item->Release();
        }
    }
    d->Release();
}
static void setRecordingUi(bool active) {
    for (HWND h : mutableControls)
        EnableWindow(h, !active);
    EnableWindow(control(ID_START), !active);
    EnableWindow(control(ID_PAUSE), active);
    EnableWindow(control(ID_STOP), active);
    EnableWindow(control(ID_OPEN), !active && !lastFile.empty());
    EnableWindow(control(ID_FOLDER), !active);
    if (!active)
        modeChanged();
}
#include "toolbar.h"
static Config configFromUi() {
    Config c;
    int mode = selection(ID_MODE);
    RECT r{};
    if (mode == 0) {
        r = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    } else if (mode == 1)
        r = {GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
             GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
             GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
    else if (mode == 2) {
        int x = number(ID_X, -32768, 32768), y = number(ID_Y, -32768, 32768), w = number(ID_W, 32, 16384),
            h = number(ID_H, 32, 16384);
        r = {x, y, x + w, y + h};
    } else {
        int i = selection(ID_WINDOW);
        if (i < 0 || i >= (int)windowList.size() || !IsWindow(windowList[i]))
            throw std::runtime_error("Select an available window");
        if (IsIconic(windowList[i]))
            ShowWindow(windowList[i], SW_RESTORE);
        GetWindowRect(windowList[i], &r);
        SetForegroundWindow(windowList[i]);
    }
    RECT bounds = {GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
                   GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
                   GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
    if (!IntersectRect(&c.area, &r, &bounds) || c.area.right - c.area.left < 32 ||
        c.area.bottom - c.area.top < 32)
        throw std::runtime_error("Choose a visible screen region");
    switch (selection(ID_PROFILE)) {
    case 0:
        c.height = 480;
        c.fps = 15;
        c.bitrate = 850000;
        break;
    case 1:
        c.height = 720;
        c.fps = 20;
        c.bitrate = 1500000;
        break;
    case 2:
        c.height = 720;
        c.fps = 30;
        c.bitrate = 5200000;
        break;
    case 3:
        c.height = 1080;
        c.fps = 30;
        c.bitrate = 9000000;
        break;
    case 5:
        c.height = 1080;
        c.fps = 24;
        c.bitrate = 8500000;
        break;
    default:
        c.height = 1080;
        c.fps = 60;
        c.bitrate = 14000000;
    }
    c.layered = checked(ID_LAYERED);
    c.flipCam = checked(ID_FLIP);
    c.mic = checked(ID_MIC);
    c.system = checked(ID_SYSTEM);
    c.shortcuts = checked(ID_KEYS);
    c.zoomPercent = selection(ID_SCALE) == 2 ? 100 : selection(ID_SCALE) == 1 ? 50 : 20;
    c.camera = checked(ID_CAMERA);
    c.round = checked(ID_ROUND);
    c.cursor = checked(ID_CURSOR);
    c.ripple = checked(ID_RIPPLE);
    c.zoom = checked(ID_ZOOM);
    if (c.zoom)
        c.bitrate += c.bitrate / 3;
    c.clickSound = checked(ID_SOUND);
    c.camPosition = std::max(0, selection(ID_POSITION));
    c.cameraSize = selection(ID_SIZE) == 0 ? 16 : selection(ID_SIZE) == 2 ? 30 : 22;
    c.countdown = selection(ID_COUNT) == 0 ? 0 : selection(ID_COUNT) == 2 ? 5 : 3;
    std::wstring dir = getText(control(ID_DEST));
    if (dir.empty())
        throw std::runtime_error("Select a destination");
    fs::create_directories(dir);
    auto space = fs::space(dir);
    if (space.available < 128ULL * 1024 * 1024)
        throw std::runtime_error("Less than 128 MB free in destination");
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t name[100];
    swprintf_s(name, L"NovaScreen_%04u%02u%02u_%02u%02u%02u_%03u.mp4", now.wYear, now.wMonth, now.wDay,
               now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
    c.path = (fs::path(dir) / name).wstring();
    return c;
}
static bool trialRun = false;
static bool simulateStuckCleanup = false, simulateStuckWriter = false;
static std::wstring testFolder;
// Capture writes to a durable draft. Only a completed file enters the review window.
namespace review {
enum {
    Video = 701,
    Play,
    Seek,
    Time,
    Note,
    External,
    Back,
    Save,
    InPoint,
    OutPoint,
    Trim,
    Cut,
    Reset,
    Range,
    Recover,
    MediaEvent = WM_APP + 53
};
static HWND window = nullptr;
static std::wstring suggested, nextTarget, testSelection, destination;
static bool draft = false, dragging = false, ended = false, choosing = false;
static ComPtr<IMFPMediaPlayer> player;
static unsigned generation = 0;
static LONGLONG length = 0;
static ULONGLONG opened = 0;
static HWND item(int id) { return GetDlgItem(window, id); }
static void label(int id, const std::wstring &text) { SetWindowTextW(item(id), text.c_str()); }
static void note() {
    label(Note, draft ? L"Draft  •  Close to keep it in NovaScreen Drafts, or save the original MP4."
                      : L"Saved  •  " + lastFile);
}
static EditRange edit;
static std::vector<std::wstring> recoveryParts;
static bool editing = false;
static std::wstring stamp(Tick t) {
    wchar_t b[40];
    swprintf_s(b, L"%02lld:%02lld.%01lld", t / 600000000, t / 10000000 % 60, t / 1000000 % 10);
    return b;
}
static void marks() {
    label(Range, stamp(edit.start) + L"   –   " + (edit.end ? stamp(edit.end) : L"End"));
}
static void releasePlayer() {
    ++generation;
    if (player) {
        auto closing = std::move(player);
        closing->Shutdown();
    }
    length = 0;
    dragging = ended = false;
    opened = 0;
}
class Events final : public IMFPMediaPlayerCallback {
    std::atomic<ULONG> refs{1};
    HWND target;
    unsigned token;

  public:
    Events(HWND w, unsigned n) : target(w), token(n) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != __uuidof(IMFPMediaPlayerCallback))
            return E_NOINTERFACE;
        *out = static_cast<IMFPMediaPlayerCallback *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        auto n = --refs;
        if (!n)
            delete this;
        return n;
    }
    void STDMETHODCALLTYPE OnMediaPlayerEvent(MFP_EVENT_HEADER *e) override {
        if (FAILED(e->hrEvent) || e->eEventType == MFP_EVENT_TYPE_ERROR)
            PostMessageW(target, MediaEvent, token, MFP_EVENT_TYPE_ERROR);
        else if (e->eEventType == MFP_EVENT_TYPE_PLAYBACK_ENDED || e->eEventType == MFP_EVENT_TYPE_PLAY)
            PostMessageW(target, MediaEvent, token, e->eEventType);
    }
};
static void fallback() {
    releasePlayer();
    label(Play, L"Play");
    EnableWindow(item(Play), FALSE);
    EnableWindow(item(Seek), FALSE);
    label(Time, L"MP4");
    label(Note, L"Preview unavailable here. Use Open in player or save the MP4.");
    InvalidateRect(item(Video), nullptr, TRUE);
}
static void loadPlayer() {
    releasePlayer();
    EnableWindow(item(Play), FALSE);
    EnableWindow(item(Seek), FALSE);
    label(Play, L"Play");
    label(Time, L"Loading...");
    SendMessageW(item(Seek), TBM_SETPOS, TRUE, 0);
    static HMODULE module = LoadLibraryExW(L"mfplay.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    static auto create = module ? reinterpret_cast<decltype(&MFPCreateMediaPlayer)>(
                                      GetProcAddress(module, "MFPCreateMediaPlayer"))
                                : nullptr;
    if (!create) {
        fallback();
        return;
    }
    ComPtr<Events> events;
    events.Attach(new Events(window, generation));
    opened = GetTickCount64();
    if (FAILED(create(lastFile.c_str(), TRUE, MFP_OPTION_NONE, events.Get(), item(Video),
                      player.GetAddressOf())))
        fallback();
}
static LONGLONG ticks(bool total) {
    PROPVARIANT v{};
    HRESULT hr = total ? player->GetDuration(GUID_NULL, &v) : player->GetPosition(GUID_NULL, &v);
    LONGLONG n = SUCCEEDED(hr) && (v.vt == VT_I8 || v.vt == VT_UI8) ? v.hVal.QuadPart : 0;
    PropVariantClear(&v);
    return std::max<LONGLONG>(0, n);
}
static bool seekTo(LONGLONG t) {
    PROPVARIANT v{};
    v.vt = VT_I8;
    v.hVal.QuadPart = t;
    ended = false;
    return SUCCEEDED(player->SetPosition(GUID_NULL, &v));
}
static void refresh() {
    if (!player)
        return;
    MFP_MEDIAPLAYER_STATE state{};
    if (FAILED(player->GetState(&state))) {
        fallback();
        return;
    }
    if (!length)
        length = ticks(true);
    if (!length) {
        if (GetTickCount64() - opened > 8000)
            fallback();
        return;
    }
    EnableWindow(item(Play), TRUE);
    EnableWindow(item(Seek), TRUE);
    bool playing = state == MFP_MEDIAPLAYER_STATE_PLAYING;
    label(Play, ended ? L"Replay" : playing ? L"Pause" : L"Play");
    auto t = dragging ? length * SendMessageW(item(Seek), TBM_GETPOS, 0, 0) / 10000
             : ended  ? length
                      : ticks(false);
    if (!dragging)
        SendMessageW(item(Seek), TBM_SETPOS, TRUE, (LPARAM)(10000 * t / length));
    auto clockText = [](LONGLONG v) {
        int s = (int)(v / 10000000);
        wchar_t b[32];
        swprintf_s(b, L"%02d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
        return std::wstring(b);
    };
    label(Time, clockText(t) + L" / " + clockText(length));
}
static std::wstring chooseFile() {
    if (uiTest)
        return testSelection;
    ComPtr<IFileSaveDialog> dialog;
    check(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)),
          "Save dialog");
    COMDLG_FILTERSPEC type{L"MP4 video", L"*.mp4"};
    FILEOPENDIALOGOPTIONS flags{};
    check(dialog->GetOptions(&flags), "Save options");
    check(dialog->SetOptions(flags | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_OVERWRITEPROMPT |
                             FOS_STRICTFILETYPES | FOS_NOREADONLYRETURN),
          "Save options");
    dialog->SetTitle(L"Save recording as");
    dialog->SetFileTypes(1, &type);
    dialog->SetDefaultExtension(L"mp4");
    fs::path name(suggested);
    if (!recoveryParts.empty())
        name = name.parent_path().parent_path() / L"Recovered recording.mp4";
    if (editing)
        name = name.parent_path() / (name.stem().wstring() + L"_edited.mp4");
    dialog->SetFileName(name.filename().c_str());
    ComPtr<IShellItem> folder;
    if (SUCCEEDED(
            SHCreateItemFromParsingName(name.parent_path().c_str(), nullptr, IID_PPV_ARGS(&folder))))
        dialog->SetFolder(folder.Get());
    HRESULT hr = dialog->Show(window);
    if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED))
        return {};
    check(hr, "Save dialog");
    ComPtr<IShellItem> result;
    check(dialog->GetResult(&result), "Save location");
    PWSTR p = nullptr;
    check(result->GetDisplayName(SIGDN_FILESYSPATH, &p), "File name");
    std::wstring path = p;
    CoTaskMemFree(p);
    if (_wcsicmp(fs::path(path).extension().c_str(), L".mp4"))
        throw std::runtime_error("Choose an MP4 file name.");
    return path;
}
// A rename is normally enough. For another drive or a locked source, stage
// a copy beside the destination so a cancelled transfer cannot damage it.
static std::thread exporter;
static std::atomic<int> progress{0};
static std::atomic<bool> cancel{false}, finished{false};
static DWORD result = 0;
static bool extraDraft = false;
static DWORD CALLBACK copying(LARGE_INTEGER total, LARGE_INTEGER done, LARGE_INTEGER, LARGE_INTEGER,
                              DWORD, DWORD, HANDLE, HANDLE, LPVOID) {
    if (total.QuadPart)
        progress = (int)(100 * done.QuadPart / total.QuadPart);
    return cancel ? PROGRESS_CANCEL : PROGRESS_CONTINUE;
}
static void transfer(std::wstring source, std::wstring dest, bool move) {
    DWORD flags = MOVEFILE_WRITE_THROUGH;
    if (GetFileAttributesW(dest.c_str()) != INVALID_FILE_ATTRIBUTES)
        flags |= MOVEFILE_REPLACE_EXISTING;
    if (move && MoveFileExW(source.c_str(), dest.c_str(), flags))
        return;
    std::wstring temp = dest + L".copy-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                        std::to_wstring(GetTickCount64());
    if (!CopyFileExW(source.c_str(), temp.c_str(), copying, nullptr, nullptr, COPY_FILE_FAIL_IF_EXISTS)) {
        result = GetLastError();
        if (result != ERROR_FILE_EXISTS && result != ERROR_ALREADY_EXISTS)
            DeleteFileW(temp.c_str());
        return;
    }
    if (cancel || !MoveFileExW(temp.c_str(), dest.c_str(), flags)) {
        result = cancel ? ERROR_REQUEST_ABORTED : GetLastError();
        DeleteFileW(temp.c_str());
        return;
    }
    if (move && !DeleteFileW(source.c_str()))
        extraDraft = true;
}
static void exportUi(bool active) {
    for (int id : {Play, Seek, External, Save, Recover, InPoint, OutPoint, Trim, Cut, Reset})
        EnableWindow(item(id), !active);
    label(Back, active ? L"Cancel save" : draft ? L"Keep draft" : L"Done");
}
static void closeReview() {
    if (choosing)
        return;
    if (exporter.joinable()) {
        cancel = true;
        return;
    }
    EnableWindow(win, TRUE);
    DestroyWindow(window);
    SetForegroundWindow(win);
}
static void save(bool apply = false, bool remove = false) {
    if (choosing || exporter.joinable())
        return;
    if (apply) {
        if (!length) {
            label(Note, L"Wait for playback before marking the edit.");
            return;
        }
        if (!edit.end)
            edit.end = length;
        edit.cut = remove;
        if (edit.end - edit.start < 1000000 || (remove && length - (edit.end - edit.start) < 1000000)) {
            label(Note, L"Set In before Out. Select at least 0.1 seconds and leave some video.");
            return;
        }
    }
    editing = apply;
    choosing = true;
    if (player)
        player->Pause();
    try {
        destination = chooseFile();
        choosing = false;
        if (destination.empty())
            return;
        std::error_code ec;
        for (auto &part : recoveryParts) {
            if (fs::equivalent(part, destination, ec)) {
                label(Note, L"Please choose a new name to keep the recovery files.");
                return;
            }
        }
        if (fs::equivalent(lastFile, destination, ec) ||
            !_wcsicmp(lastFile.c_str(), destination.c_str())) {
            label(Note, L"Choose a different file name or location.");
            return;
        }
        releasePlayer();
        exportUi(true);
        label(Note, editing ? L"Exporting edit. Original kept." : L"Saving original MP4...");
        finished = false;
        cancel = false;
        progress = 0;
        result = 0;
        extraDraft = false;
        exporter = std::thread([] {
            try {
                if (editing || !recoveryParts.empty()) {
                    MFSession mf;
                    auto tmp = destination + L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
                               std::to_wstring(GetTickCount64()) + L".edit.mp4";
                    try {
                        if (recoveryParts.empty())
                            renderEdit(lastFile, tmp, edit, cancel, progress);
                        else
                            joinParts(recoveryParts, tmp, &cancel, &progress);
                        if (cancel)
                            result = ERROR_REQUEST_ABORTED;
                        else if (!MoveFileExW(tmp.c_str(), destination.c_str(),
                                              MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                            result = GetLastError();
                    } catch (...) {
                        result = ERROR_WRITE_FAULT;
                    }
                    if (result)
                        DeleteFileW(tmp.c_str());
                } else
                    transfer(lastFile, destination, draft);
            } catch (...) {
                result = ERROR_WRITE_FAULT;
            }
            finished = true;
        });
    } catch (const std::exception &e) {
        choosing = false;
        exportUi(false);
        if (!player)
            loadPlayer();
        label(Note, L"Could not save. " + wide(e.what()));
    }
}
static void tick() {
    if (!exporter.joinable()) {
        refresh();
        return;
    }
    if (!finished) {
        label(Note, cancel ? L"Cancelling..."
                           : std::wstring(editing ? L"Exporting edit... " : L"Saving MP4... ") +
                                 std::to_wstring(progress.load()) + L"%");
        return;
    }
    exporter.join();
    recoveryParts.clear();
    exportUi(false);
    if (!result) {
        lastFile = suggested = destination;
        draft = false;
        put(ID_DEST, fs::path(lastFile).parent_path().wstring());
        SetWindowTextW(
            statusBar,
            ((extraDraft ? L"Saved. Draft also retained.  " : L"Saved  •  ") + lastFile).c_str());
        closeReview();
        return;
    }
    loadPlayer();
    label(Note, result == ERROR_REQUEST_ABORTED ? L"Save cancelled. Original kept."
                                                : L"Save failed (Windows " + std::to_wstring(result) +
                                                      L"). Original kept. Try another folder.");
}
static LRESULT CALLBACK display(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        auto dc = BeginPaint(h, &ps);
        if (!player || FAILED(player->UpdateVideo())) {
            RECT rc{};
            GetClientRect(h, &rc);
            FillRect(dc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(224, 233, 247));
            SelectObject(dc, regular);
            DrawTextW(dc,
                      exporter.joinable() ? L"Saving MP4"
                      : player            ? L"Opening recording..."
                                          : L"Open in player to review this video",
                      -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        EndPaint(h, &ps);
        return 0;
    }
    if (msg == WM_SIZE && player)
        player->UpdateVideo();
    return DefWindowProcW(h, msg, w, l);
}
static void arrange() {
    RECT r{};
    GetClientRect(window, &r);
    int w = r.right, h = r.bottom;
    if (w < 400 || h < 200)
        return;
    auto place = [](int id, int x, int y, int width, int height) {
        MoveWindow(item(id), x, y, width, height, TRUE);
    };
    place(Video, 0, 0, w, h - 190);
    place(InPoint, 16, h - 136, 56, 32);
    place(OutPoint, 76, h - 136, 56, 32);
    place(Range, 137, h - 130, w - 416, 25);
    place(Reset, w - 276, h - 136, 62, 32);
    place(Trim, w - 210, h - 136, 95, 32);
    place(Cut, w - 111, h - 136, 95, 32);
    place(Play, 16, h - 180, 84, 34);
    place(Seek, 111, h - 176, w - 306, 30);
    place(Time, w - 190, h - 174, 182, 23);
    place(Note, 18, h - 90, w - 36, 23);
    place(External, 16, h - 55, 140, 39);
    place(Recover, 164, h - 55, 128, 39);
    place(Back, w - 326, h - 55, 126, 39);
    place(Save, w - 188, h - 55, 172, 39);
}
static LRESULT CALLBACK handler(HWND h, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
    case WM_CREATE: {
        window = h;
        auto addControl = [h](int id, const wchar_t *type, const wchar_t *text, DWORD style) {
            auto c = CreateWindowExW(0, type, text, WS_VISIBLE | WS_CHILD | style, 0, 0, 10, 10, h,
                                     (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
            SendMessageW(c, WM_SETFONT, (WPARAM)regular, FALSE);
            return c;
        };
        addControl(Video, L"NovaReviewVideo", L"", WS_CLIPSIBLINGS);
        addControl(Play, L"BUTTON", L"Play", WS_TABSTOP | BS_OWNERDRAW);
        addControl(Seek, TRACKBAR_CLASSW, L"", WS_TABSTOP | TBS_NOTICKS);
        SendMessageW(item(Seek), TBM_SETRANGE, FALSE, MAKELPARAM(0, 10000));
        SendMessageW(item(Seek), TBM_SETLINESIZE, 0, 100);
        SendMessageW(item(Seek), TBM_SETPAGESIZE, 0, 500);
        addControl(Time, L"STATIC", L"", SS_CENTER);
        addControl(Note, L"STATIC", L"", SS_PATHELLIPSIS | SS_NOPREFIX);
        addControl(External, L"BUTTON", L"Open in player", BS_OWNERDRAW | WS_TABSTOP);
        addControl(Back, L"BUTTON", draft ? L"Keep draft" : L"Done", BS_OWNERDRAW | WS_TABSTOP);
        addControl(Save, L"BUTTON", draft ? L"Save as..." : L"Save a copy...", BS_OWNERDRAW | WS_TABSTOP);
        edit = {};
        editing = false;
        auto recoveryMarker = lastFile.rfind(L".mp4.part-");
        if (recoveryMarker != std::wstring::npos && lastFile.size() == recoveryMarker + 20)
            addControl(Recover, L"BUTTON", L"Recover all...", BS_OWNERDRAW | WS_TABSTOP);
        addControl(InPoint, L"BUTTON", L"In", BS_OWNERDRAW | WS_TABSTOP);
        addControl(OutPoint, L"BUTTON", L"Out", BS_OWNERDRAW | WS_TABSTOP);
        addControl(Range, L"STATIC", L"", SS_CENTER);
        addControl(Reset, L"BUTTON", L"Reset", BS_OWNERDRAW | WS_TABSTOP);
        addControl(Trim, L"BUTTON", L"Trim as...", BS_OWNERDRAW | WS_TABSTOP);
        addControl(Cut, L"BUTTON", L"Cut as...", BS_OWNERDRAW | WS_TABSTOP);
        marks();
        note();
        SetTimer(h, 1, 150, nullptr);
        return 0;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_DRAWITEM:
        return SendMessageW(win, msg, w, l);
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO *>(l)->ptMinTrackSize = {640, 420};
        return 0;
    case WM_SIZE:
        arrange();
        return 0;
    case WM_TIMER:
        tick();
        return 0;
    case MediaEvent:
        if (w == generation && player) {
            if (l == MFP_EVENT_TYPE_ERROR)
                fallback();
            else
                ended = l == MFP_EVENT_TYPE_PLAYBACK_ENDED;
        }
        return 0;
    case WM_HSCROLL:
        if (player && length) {
            dragging = LOWORD(w) == TB_THUMBTRACK;
            if (!dragging && LOWORD(w) != TB_ENDTRACK) {
                auto t = length * SendMessageW(item(Seek), TBM_GETPOS, 0, 0) / 10000;
                if (!seekTo(std::min(length - 1, t)))
                    label(Note, L"Unable to seek. Try Open in player.");
            }
        }
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(w);
        if (id == Back || id == IDCANCEL) {
            closeReview();
            return 0;
        }
        if (choosing || exporter.joinable())
            return 0;
        if (id == Reset) {
            edit = {};
            marks();
            note();
        } else if (id == InPoint || id == OutPoint) {
            if (!player || !length)
                return 0;
            Tick pos = ended ? length : ticks(false);
            player->Pause();
            if (id == InPoint)
                edit.start = pos;
            else
                edit.end = pos;
            marks();
            label(Note, L"Trim keeps the marked range. Cut removes it. Both export a new video.");
        } else if (id == Recover) {
            if (exporter.joinable())
                return 0;
            auto source = lastFile.substr(0, lastFile.rfind(L".mp4.part-") + 4);
            for (int i = 1; i <= 99999; i++) {
                auto part = partName(source, i);
                if (GetFileAttributesW(part.c_str()) == INVALID_FILE_ATTRIBUTES)
                    break;
                recoveryParts.push_back(part);
            }
            if (recoveryParts.empty() ||
                std::find(recoveryParts.begin(), recoveryParts.end(), lastFile) == recoveryParts.end()) {
                recoveryParts.clear();
                label(Note, L"Missing an earlier part. Use Save a copy for this clip.");
                return 0;
            }
            save();
            if (!exporter.joinable())
                recoveryParts.clear();
        } else if (id == Trim || id == Cut)
            save(true, id == Cut);
        else if (id == Save)
            save();
        else if (id == External) {
            if (player)
                player->Pause();
            if ((INT_PTR)ShellExecuteW(h, L"open", lastFile.c_str(), nullptr, nullptr, SW_SHOWNORMAL) <=
                32)
                label(Note, L"Cannot open your MP4 player. You can still save this recording.");
        } else if ((id == Play || id == IDOK) && player) {
            MFP_MEDIAPLAYER_STATE state{};
            player->GetState(&state);
            if (ended)
                seekTo(0);
            if (FAILED(state == MFP_MEDIAPLAYER_STATE_PLAYING ? player->Pause() : player->Play()))
                fallback();
        }
        return 0;
    }
    case WM_CLOSE:
        closeReview();
        return 0;
    case WM_DESTROY:
        KillTimer(h, 1);
        releasePlayer();
        if (exporter.joinable()) {
            cancel = true;
            exporter.join();
        }
        window = nullptr;
        recoveryParts.clear();
        return 0;
    }
    return DefWindowProcW(h, msg, w, l);
}
static void show() {
    if (window || working || lastFile.empty())
        return;
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = display;
    wc.lpszClassName = L"NovaReviewVideo";
    RegisterClassW(&wc);
    wc.lpfnWndProc = handler;
    wc.lpszClassName = L"NovaReview";
    wc.hbrBackground = bg;
    RegisterClassW(&wc);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(win, MONITOR_DEFAULTTONEAREST), &mi);
    RECT r = mi.rcWork;
    int width = std::min<int>(928, r.right - r.left), height = std::min<int>(700, r.bottom - r.top);
    HWND h = CreateWindowExW(
        WS_EX_CONTROLPARENT, L"NovaReview", L"Recording preview  |  NovaScreen Studio",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, (r.left + r.right - width) / 2,
        (r.top + r.bottom - height) / 2, width, height, win, nullptr, wc.hInstance, nullptr);
    if (!h) {
        if (!uiTest)
            MessageBoxW(win, lastFile.c_str(), L"Recording available here", MB_OK);
        return;
    }
    EnableWindow(win, FALSE);
    ShowWindow(h, SW_SHOW);
    SetForegroundWindow(h);
    SetFocus(item(Save));
    loadPlayer();
}
} // namespace review
#include "history.h"

static void startRecord(bool test = false) {
    if (working || review::window || library::view)
        return;
    try {
        Config c = configFromUi();
        if (uiTest) {
            c.area = {0, 0, 1366, 768};
            c.countdown = 0;
            c.cursor = false;
            c.camera = c.mic = c.zoom = c.clickSound = true;
            c.path = (fs::path(testFolder) / fs::path(c.path).filename()).wstring();
        }
        auto target = fs::absolute(c.path);
        auto folder = target.parent_path() / L"NovaScreen Drafts";
        fs::create_directories(folder);
        review::nextTarget = target.wstring();
        c.path = (folder / target.filename()).wstring();
        if (fs::exists(target) || fs::exists(partName(c.path, 1)) || fs::exists(c.path) ||
            fs::exists(c.path + L".partial.mp4"))
            throw std::runtime_error("Output already exists. Please retry.");

        trialRun = test;
        exitAfterSave = false;
        stopFlag = false;
        pauseFlag = false;
        frameCount = 0;
        secondsRecorded = 0;
        working = true;
        setRecordingUi(true);
        SetWindowTextW(statusBar, L"Starting recording...");
        SetWindowTextW(control(ID_PAUSE), L"Pause  F8");
        if (checked(ID_MINIMIZE)) {
            ShowWindow(win, SW_MINIMIZE);
            UpdateWindow(win);
        }
        session.launch(c, uiTest, simulateStuckCleanup, simulateStuckWriter);
        if (checked(ID_TOOLS) && !uiTest) {
            live::start(c.area);
            RegisterHotKey(win, ID_TOOLS, MOD_NOREPEAT, VK_F7);
        }
    } catch (const std::exception &e) {
        session.clean();
        working = false;
        if (IsIconic(win))
            ShowWindow(win, SW_RESTORE);
        setRecordingUi(false);
        if (uiTest)
            return;
        MessageBoxW(win, wide(e.what()).c_str(), L"Cannot start recording", MB_OK | MB_ICONERROR);
    }
}
static void pauseRecord() {
    if (!working || stopFlag || !session.data)
        return;
    bool p = !pauseFlag.load();
    pauseFlag = p;
    InterlockedExchange(&session.data->pause, p ? 1 : 0);
    SetWindowTextW(control(ID_PAUSE), p ? L"Resume  F8" : L"Pause  F8");
    SetWindowTextW(statusBar, p ? L"Paused - F8 resume / F9 stop" : L"Recording - F8 pause / F9 stop");
}
static void stopRecord() {
    if (working && session.data) {
        if (!stopFlag)
            session.stoppedAt = GetTickCount64();
        stopFlag = true;
        InterlockedExchange(&session.data->stop, 1);
        live::stop();
        UnregisterHotKey(win, ID_TOOLS);
        SetWindowTextW(statusBar, exitAfterSave ? L"Saving recording and closing NovaScreen..."
                                                : L"Finalizing MP4 - please wait...");
        EnableWindow(control(ID_STOP), FALSE);
        EnableWindow(control(ID_PAUSE), FALSE);
    }
}
static void makeUi() {
    regular =
        CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                    CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    big = CreateFontW(-31, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                      CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    smallFont =
        CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                    CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    sectionFont = CreateFontW(-17, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                              CLEARTYPE_QUALITY, 0, L"Segoe UI");
    bg = CreateSolidBrush(RGB(245, 248, 252));
    brand = CreateSolidBrush(RGB(13, 29, 51));
    button(ID_TRIAL, L"5s test", 310, 19, 76, 39, true);
    button(ID_HISTORY, L"History", 393, 19, 79, 39, true);
    button(ID_ABOUT, L"About Us", 479, 19, 88, 39, true);
    button(ID_FULL, L"Full screen  F11", 574, 19, 125, 39);
    button(ID_EXIT, L"X", 706, 19, 45, 39);
    ShowWindow(control(ID_EXIT), SW_HIDE);
    label(L"01    Capture source", 24, 94, 240);
    label(L"02    Recording quality", 391, 94, 280);
    combo(ID_MODE, 24, 120, 340,
          {L"Full screen (primary monitor)", L"All monitors", L"Custom region", L"Selected window"});
    combo(ID_PROFILE, 391, 120, 360,
          {L"Ultra Lite  •  480p / 15 FPS", L"Eco  •  720p / 20 FPS", L"Balanced  •  720p / 30 FPS",
           L"Full HD  •  1080p / 30 FPS", L"Performance  •  1080p / 60 FPS",
           L"Native 24 FPS  •  up to 1080p"});
    label(L"Region  X", 24, 157, 70);
    edit(ID_X, L"0", 94, 153, 65);
    label(L"Y", 171, 157, 20);
    edit(ID_Y, L"0", 190, 153, 65);
    label(L"W", 266, 157, 22);
    edit(ID_W, L"1280", 286, 153, 80);
    label(L"H", 377, 157, 24);
    edit(ID_H, L"720", 400, 153, 79);
    checkBox(ID_LAYERED, L"Include layered windows", 505, 153, 250, false);
    label(L"Window", 24, 194, 68);
    combo(ID_WINDOW, 94, 190, 559, {});
    button(ID_REFRESH, L"Refresh", 663, 189, 88, 29, true);
    label(L"03    Camera and audio", 24, 230, 300);
    label(L"04    Tutorial tools", 391, 230, 320);
    checkBox(ID_MIC, L"Microphone", 24, 257, 157, false);
    checkBox(ID_SYSTEM, L"System audio", 189, 257, 171, false);
    checkBox(ID_CAMERA, L"Webcam", 24, 285, 157, false);
    checkBox(ID_ROUND, L"Round frame", 189, 285, 171, true);
    checkBox(ID_FLIP, L"Flip vertically", 24, 313, 157, false);
    checkBox(ID_SOUND, L"Click sound", 189, 313, 171, false);
    label(L"Position", 24, 350, 97);
    combo(ID_POSITION, 125, 345, 222, {L"Bottom right", L"Bottom left", L"Top right", L"Top left"});
    label(L"Size", 24, 384, 100);
    combo(ID_SIZE, 125, 379, 222, {L"Small", L"Medium", L"Large"}, 1);
    checkBox(ID_MINIMIZE, L"Minimize when recording", 24, 419, 333, true);
    checkBox(ID_CURSOR, L"Show cursor", 391, 257, 157, true);
    checkBox(ID_RIPPLE, L"Click ripple", 562, 257, 176, true);
    checkBox(ID_KEYS, L"Show Ctrl shortcuts", 391, 285, 343, false);
    checkBox(ID_TOOLS, L"Floating toolbar   /   Draw and blur   F7", 391, 313, 360, true);
    checkBox(ID_ZOOM, L"Click zoom", 391, 345, 145, false);
    combo(ID_SCALE, 548, 345, 203, {L"1.2x  •  Gentle", L"1.5x  •  Focus", L"2x  •  Close up"});
    label(L"Countdown", 391, 384, 138);
    combo(ID_COUNT, 548, 379, 203, {L"None", L"3 seconds", L"5 seconds"}, 1);
    add(L"STATIC", L"Recovery checkpoints every 30 seconds", SS_NOPREFIX, 391, 421, 358, 25);
    label(L"05    Recording folder", 24, 461, 250);
    edit(ID_DEST, defaultFolder().c_str(), 24, 489, 615);
    button(ID_BROWSE, L"Browse...", 650, 488, 101, 29, true);
    button(ID_START, L"●   Start recording", 24, 536, 195, 43);
    button(ID_PAUSE, L"Pause  F8", 230, 536, 121, 43);
    button(ID_STOP, L"Stop  F9", 361, 536, 121, 43);
    button(ID_OPEN, L"Preview last", 492, 536, 120, 43);
    button(ID_FOLDER, L"Folder", 622, 536, 129, 43);
    statusBar = add(L"STATIC", L"Ready. Choose 5s test recording to check picture and sound.", 0, 24, 595,
                    727, 25);
    timerLabel = add(L"STATIC", L"00:00:00", 0, 24, 624, 270, 22);
    infoLabel = add(L"STATIC", L"MP4   /   H.264     •     v2.1", SS_RIGHT, 360, 624, 391, 22);
    SendMessageW(infoLabel, WM_SETFONT, (WPARAM)smallFont, TRUE);
    EnableWindow(control(ID_OPEN), FALSE);
    setRecordingUi(false);
    refreshWindows();
    modeChanged();
    BOOL pauseKey = RegisterHotKey(win, ID_PAUSE, MOD_NOREPEAT, VK_F8);
    BOOL stopKey = RegisterHotKey(win, ID_STOP, MOD_NOREPEAT, VK_F9);
    if (!pauseKey || !stopKey)
        SetWindowTextW(statusBar, L"One or more hotkeys unavailable. Use window controls.");
    SetTimer(win, ID_TIMER, 180, nullptr);
}
static bool shouldExit(bool closing, WPARAM result) {
    return closing && (result == Saved || result == Cancelled);
}
static void finishRecording(HWND hwnd, WPARAM code, std::unique_ptr<std::wstring> message) {
    stopFlag = false;
    working = false;
    pauseFlag = false;
    bool exitNow = shouldExit(exitAfterSave, code);
    exitAfterSave = false;
    bool preview = code == Saved && !exitNow;
    trialRun = false;
    if (exitNow) {
        DestroyWindow(hwnd);
        return;
    }
    setRecordingUi(false);
    SetWindowTextW(hwnd, L"NovaScreen Studio  2.1");
    if (IsIconic(hwnd))
        ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
    SetWindowTextW(statusBar, message->c_str());
    if (preview) {
        SetWindowTextW(statusBar, L"Draft kept in NovaScreen Drafts. Use Preview last to save it.");
        review::show();
    }
    if (code == Failed && !uiTest)
        MessageBoxW(hwnd, message->c_str(), L"Recording could not be saved", MB_OK | MB_ICONWARNING);
}
static void pollSession(HWND hwnd) {
    if (!working || !session.data || closePrompt)
        return;
    auto d = session.data;
    frameCount = readValue(d->frames);
    secondsRecorded = readValue(d->seconds);
    ULONGLONG now = GetTickCount64();
    bool ended = WaitForSingleObject(session.process, 0) == WAIT_OBJECT_0;
    auto done = readValue(d->done);
    if (done && !ended) {
        if (!session.completedAt)
            session.completedAt = now;
        if (now - session.completedAt < (uiTest ? 300 : 1800)) {
            SetWindowTextW(statusBar, done == 1 + Saved ? L"MP4 saved. Releasing camera and microphone..."
                                                        : L"Releasing devices...");
            return;
        }
        // File publication precedes the done signal. Only the isolated
        // capture child is stopped here, after it has released the writer.
        TerminateProcess(session.process, 0);
        WaitForSingleObject(session.process, 100);
        ended = true;
    }
    if (!ended) {
        static const wchar_t *stages[] = {L"Starting...",
                                          L"Countdown",
                                          L"Opening webcam...",
                                          L"Opening MP4...",
                                          L"Recording   F8 pause / F9 stop",
                                          L"Paused   F8 resume / F9 stop",
                                          L"Finishing microphone audio...",
                                          L"Finalizing MP4...",
                                          L"Saving file...",
                                          L"Releasing devices..."};
        LONG n = readValue(d->stage);
        std::wstring label = stages[std::clamp<LONG>(n, Starting, Cleaning)];
        if (n == Countdown)
            label = L"Starting in " + std::to_wstring(readValue(d->remaining)) + L" seconds";
        if (stopFlag) {
            if (n < Draining)
                label = L"Stopping recording...";
            if (!session.stoppedAt)
                session.stoppedAt = now;
            label += L"   " + std::to_wstring((now - session.stoppedAt) / 1000) + L"s";
            if (!session.prompted && now - session.stoppedAt >= (uiTest ? 1200 : 15000)) {
                session.prompted = true;
                closePrompt = true;
                int answer =
                    uiTest ? IDNO
                           : MessageBoxW(hwnd,
                                         L"Saving is taking longer than usual. Keep waiting?\n\nYes "
                                         L"waits another 15 seconds. No stops this recording process and "
                                         L"leaves a partial file in NovaScreen Drafts. It may not play.",
                                         L"Recording still saving",
                                         MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON1);
                closePrompt = false;
                session.prompted = false;
                session.stoppedAt = GetTickCount64();
                if (answer == IDNO && !readValue(d->done)) {
                    TerminateProcess(session.process, 8);
                    WaitForSingleObject(session.process, 200);
                    ended = true;
                }
            }
        }
        SetWindowTextW(statusBar, label.c_str());
        if (!ended)
            return;
    }
    done = readValue(d->done);
    WPARAM code = done ? done - 1 : Failed;
    std::wstring message = done ? std::wstring(d->detail)
                                : L"Recording interrupted. Check the save folder for a partial file:\n" +
                                      session.path + L".partial.mp4";
    if (code == Failed &&
        GetFileAttributesW(partName(session.path, 1).c_str()) != INVALID_FILE_ATTRIBUTES)
        message += L"\nOpen History and select a Recovery part, then Recover all.";
    if (code == Saved) {
        lastFile = session.path;
        review::draft = true;
        review::suggested = review::nextTarget;
        if (exitAfterSave) {
            if (MoveFileExW(lastFile.c_str(), review::suggested.c_str(), MOVEFILE_WRITE_THROUGH)) {
                lastFile = review::suggested;
                review::draft = false;
            } else {
                exitAfterSave = false;
                if (!uiTest)
                    MessageBoxW(hwnd, lastFile.c_str(), L"Could not move recording. Draft retained here",
                                MB_ICONWARNING);
            }
        }
    }
    live::stop();
    UnregisterHotKey(win, ID_TOOLS);
    session.clean();
    finishRecording(hwnd, code, std::make_unique<std::wstring>(message));
}

static void requestClose(HWND hwnd) {
    if (closePrompt || exitAfterSave || review::window || library::view)
        return;
    if (!working) {
        DestroyWindow(hwnd);
        return;
    }
    if (!stopFlag) {
        closePrompt = true;
        int answer = MessageBoxW(
            hwnd,
            L"Stop and close NovaScreen?\n\nYes saves the recording before closing. If capture has not "
            L"started, the countdown will be cancelled.\nNo keeps NovaScreen open.",
            L"Close NovaScreen", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
        closePrompt = false;
        exitAfterSave = answer == IDYES;
    } else
        exitAfterSave = true;
    if (exitAfterSave)
        stopRecord();
}
#include "about.h"
static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        win = hwnd;
        makeUi();
        layout(hwnd);
        return 0;
    case WM_GETMINMAXINFO: {
        if (!fullScreen) {
            auto mm = reinterpret_cast<MINMAXINFO *>(lp);
            RECT minSize{0, 0, 720, 535};
            AdjustWindowRect(&minSize, studioStyle, FALSE);
            mm->ptMinTrackSize = {minSize.right - minSize.left, minSize.bottom - minSize.top};
        }
        return 0;
    }
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED)
            layout(hwnd);
        return 0;
    case WM_DRAWITEM: {
        auto &item = *reinterpret_cast<DRAWITEMSTRUCT *>(lp);
        if (item.CtlType != ODT_BUTTON)
            return FALSE;
        HDC dc = item.hDC;
        int old = SaveDC(dc);
        RECT a = item.rcItem;
        bool off = item.itemState & ODS_DISABLED, down = item.itemState & ODS_SELECTED;
        bool primary = item.CtlID == review::Save || item.CtlID == ID_START || item.CtlID == ID_TRIAL ||
                       item.CtlID == ID_STOP;
        COLORREF color = off                                                    ? RGB(230, 234, 241)
                         : item.CtlID == ID_START || item.CtlID == ID_STOP      ? RGB(213, 39, 74)
                         : item.CtlID == ID_TRIAL || item.CtlID == review::Save ? RGB(0, 112, 111)
                                                                                : RGB(218, 231, 241);
        if (down)
            color = RGB(38, 63, 97);
        FillRect(dc, &a,
                 (item.CtlID == ID_TRIAL || item.CtlID == ID_FULL || item.CtlID == ID_HISTORY || item.CtlID == ID_ABOUT ||
                  item.CtlID == ID_EXIT)
                     ? brand
                     : bg);
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SetDCBrushColor(dc, color);
        SelectObject(dc, GetStockObject(NULL_PEN));
        RoundRect(dc, 0, 0, a.right, a.bottom, 12, 12);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, off               ? RGB(111, 123, 142)
                         : primary || down ? RGB(255, 255, 255)
                                           : RGB(24, 54, 90));
        SelectObject(dc, regular);
        auto name = getText(item.hwndItem);
        DrawTextW(dc, name.c_str(), -1, &a, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        if (item.itemState & ODS_FOCUS) {
            InflateRect(&a, -4, -4);
            DrawFocusRect(dc, &a);
        }
        RestoreDC(dc, old);
        return TRUE;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT a{};
        GetClientRect(hwnd, &a);
        a.bottom = headerHeight;
        FillRect(dc, &a, brand);
        auto teal = CreateSolidBrush(RGB(0, 184, 164));
        RECT accent{0, headerHeight - 3, a.right, headerHeight};
        FillRect(dc, &accent, teal);
        RECT client{};
        GetClientRect(hwnd, &client);
        int ph = std::min<int>(client.bottom, 850), pw = std::min<int>(client.right, 1120);
        auto divider = CreateSolidBrush(RGB(213, 224, 236));
        for (int y : {222, 451, 527, 587}) {
            int yy = MulDiv(y, ph, 660);
            RECT line{panelLeft + 22, yy, panelLeft + pw - 22, yy + 1};
            FillRect(dc, &line, divider);
        }
        int xx = panelLeft + MulDiv(369, pw, 780);
        RECT split{xx, MulDiv(235, ph, 660), xx + 1, MulDiv(438, ph, 660)};
        FillRect(dc, &split, divider);
        DeleteObject(teal);
        DeleteObject(divider);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        SelectObject(dc, big);
        TextOutW(dc, panelLeft + 24, (headerHeight - 60) / 2, L"NovaScreen Studio",
                 (int)wcslen(L"NovaScreen Studio"));
        SelectObject(dc, regular);
        SetTextColor(dc, RGB(187, 205, 227));
        TextOutW(dc, panelLeft + 26, (headerHeight - 60) / 2 + 36, L"Novacraft Technology",
                 (int)wcslen(L"Novacraft Technology"));
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, RGB(34, 49, 72));
        SetBkColor(dc, RGB(245, 248, 252));
        return (LRESULT)bg;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == ID_ABOUT) {
            if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101), hwnd, about::dialog, 0) == -1 && !uiTest)
                MessageBoxW(hwnd, L"Contact Us   +916376612567", L"About Us", MB_OK);
        } else if (id == ID_HISTORY)
            library::show();
        else if (id == ID_FULL)
            toggleFull(hwnd);
        else if (id == ID_EXIT)
            requestClose(hwnd);
        else if (id == ID_MODE && HIWORD(wp) == CBN_SELCHANGE)
            modeChanged();
        else if (id == ID_REFRESH)
            refreshWindows();
        else if (id == ID_BROWSE)
            browseFolder();
        else if (id == ID_TRIAL)
            startRecord(true);
        else if (id == ID_START)
            startRecord();
        else if (id == ID_PAUSE)
            pauseRecord();
        else if (id == ID_STOP)
            stopRecord();
        else if (id == ID_OPEN && !lastFile.empty())
            review::show();
        else if (id == ID_FOLDER) {
            auto p = getText(control(ID_DEST));
            try {
                fs::create_directories(p);
                ShellExecuteW(hwnd, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            } catch (...) {
                MessageBoxW(hwnd, L"Cannot open destination", L"NovaScreen", MB_OK);
            }
        }
        return 0;
    }
    case WM_HOTKEY:
        if (wp == ID_TOOLS)
            live::toggle();
        if (wp == ID_PAUSE)
            pauseRecord();
        if (wp == ID_STOP)
            stopRecord();
        return 0;
    case WM_TIMER:
        if (wp == ID_TIMER) {
            if (closePrompt)
                return 0;
            pollSession(hwnd);
            if (!IsWindow(hwnd))
                return 0;
            wchar_t buf[100];
            int t = secondsRecorded.load();
            live::tick(t);
            if (trialRun && working && !stopFlag && t >= 5)
                stopRecord();
            swprintf_s(buf, L"%02d:%02d:%02d     %d frames", t / 3600, (t / 60) % 60, t % 60,
                       frameCount.load());
            SetWindowTextW(timerLabel, buf);
            if (working) {
                std::wstring title = stopFlag     ? L"Saving"
                                     : pauseFlag  ? L"Paused"
                                     : frameCount ? L"Recording"
                                                  : L"Preparing";
                SetWindowTextW(hwnd, (title + L"  " + buf + L"  |  NovaScreen").c_str());
            }
        }
        return 0;
    case WM_CLOSE:
        requestClose(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, ID_TIMER);
        UnregisterHotKey(hwnd, ID_PAUSE);
        UnregisterHotKey(hwnd, ID_STOP);
        DeleteObject(sectionFont);
        if (regular)
            DeleteObject(regular);
        if (big)
            DeleteObject(big);
        if (smallFont)
            DeleteObject(smallFont);
        if (bg)
            DeleteObject(bg);
        if (brand)
            DeleteObject(brand);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
// Check decoded pixels, not just a container header. NV12 has a top-down luma plane.
static void verifySavedVideo(const std::wstring &path, int width, int height) {
    ComPtr<IMFSourceReader> reader;
    check(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader), "Open encoded MP4");
    const DWORD stream = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    ComPtr<IMFMediaType> type;
    check(MFCreateMediaType(&type), "Create decoder format");
    type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    check(reader->SetCurrentMediaType(stream, nullptr, type.Get()), "Decode H.264 to NV12");
    ComPtr<IMFSample> decoded;
    for (int i = 0; i < 40 && !decoded; i++) {
        DWORD flags = 0;
        check(reader->ReadSample(stream, 0, nullptr, &flags, nullptr, &decoded), "Decode test frame");
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
            break;
    }
    if (!decoded)
        throw std::runtime_error("No decoded test frame");
    ComPtr<IMFMediaBuffer> buf;
    check(decoded->ConvertToContiguousBuffer(&buf), "Decoded buffer");
    ComPtr<IMF2DBuffer> two;
    BYTE *top = nullptr;
    DWORD len = 0;
    LONG pitch = width;
    bool locked = SUCCEEDED(buf.As(&two)) && SUCCEEDED(two->Lock2D(&top, &pitch));
    if (!locked) {
        check(buf->Lock(&top, nullptr, &len), "Read Y plane");
        if (len < (DWORD)(width * height)) {
            buf->Unlock();
            throw std::runtime_error("Short Y plane");
        }
    }
    auto luma = [&](int x, int y) { return (int)top[(ptrdiff_t)y * pitch + x]; };
    int a = luma(45, 40), b = luma(45, height - 40), c = luma(width - 54, height - 74),
        d = luma(width - 54, height - 34);
    if (locked)
        two->Unlock2D();
    else
        buf->Unlock();
    if (a < 180 || b > 65 || c < 180 || d > 65)
        throw std::runtime_error("Incorrect desktop or camera orientation: " + std::to_string(a) + "," +
                                 std::to_string(b) + "," + std::to_string(c) + "," + std::to_string(d));
}
static void testPointer() {
    Config cfg;
    if (captureOperation(cfg) != SRCCOPY)
        throw std::runtime_error("Unexpected default capture operation");
    cfg.layered = true;
    if (!(captureOperation(cfg) & CAPTUREBLT))
        throw std::runtime_error("Layered capture option failed");
    Surface test(320, 240);
    RecordedPointer cursor;
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    ci.flags = CURSOR_SHOWING;
    ci.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    ci.ptScreenPos = {-160, 120};
    if (!ci.hCursor)
        throw std::runtime_error("Load test pointer");
    std::vector<BYTE> first;
    const size_t bytes = 320 * 240 * 4;
    for (int i = 0; i < 120; i++) {
        PatBlt(test.dc, 0, 0, 320, 240, BLACKNESS);
        bool live = cursor.update(i % 3 == 1 ? nullptr : &ci, 1000 + i * 67);
        if (!live || !cursor.draw(test.dc, -320, 0, 320, 240, 320, 240))
            throw std::runtime_error("Intermittent cursor draw");
        GdiFlush();
        auto data = static_cast<BYTE *>(test.bits);
        if (i == 0)
            first.assign(data, data + bytes);
        if (memcmp(first.data(), data, bytes) != 0)
            throw std::runtime_error("Stationary cursor changed");
    }
    if (cursor.draw(test.dc, 0, 0, 320, 240, 320, 240) || cursor.update(nullptr, 10000))
        throw std::runtime_error("Offscreen or stale cursor");
    ci.hCursor = LoadCursorW(nullptr, IDC_HAND);
    if (!cursor.update(&ci, 10100) || !cursor.draw(test.dc, -240, 60, 160, 120, 320, 240))
        throw std::runtime_error("Zoomed cursor change");
    ci.flags = 0;
    if (cursor.update(&ci, 10101) || cursor.update(nullptr, 10102))
        throw std::runtime_error("Hidden cursor reappeared");
}
static int selfTest() {
    try {
        MFSession mf;
        testPointer();
        {
            Mixer m;
            m.channels = 2;
            m.rate = 48000;
            std::vector<float> pcm(960, .25f);
            m.feed(pcm.data(), 480);
            if (m.desktop.size() != 441 || m.desktop[0] < 8100)
                throw std::runtime_error("Loopback resampling");
            Surface f(200, 100);
            PatBlt(f.dc, 0, 0, 100, 100, BLACKNESS);
            PatBlt(f.dc, 100, 0, 100, 100, WHITENESS);
            obscure(f, {{60, 0}, {140, 100}, Blur, 0, 1});
            auto pix = (DWORD *)f.bits;
            if ((pix[100] & 255) < 80 || (pix[100] & 255) > 190)
                throw std::runtime_error("Live blur");
            auto data = std::make_unique<LiveData>();
            data->marks.count = 2;
            data->marks.lines[0] = {{45, 25}, {65, 45}, Cover, 0, 1};
            data->marks.lines[1] = {{15, 25}, {90, 25}, Arrow, RGB(255, 0, 0), 2};
            LiveRenderer paint;
            paint.update(*data);
            paint.paint(f, 15, 15, 100, 50);
            GdiFlush();
            if (pix[35 * 200 + 85] != 0xff152337 || (pix[20 * 200 + 40] & 0xffffff) != 0xff0000)
                throw std::runtime_error("Projected marks");
        }
        for (int height : {480, 720}) {
            const int width = height == 480 ? 854 : 1280, rate = height == 480 ? 15 : 30;
            auto p = (fs::temp_directory_path() /
                      (L"NovaScreen-test-" + std::to_wstring(GetCurrentProcessId()) + L".mp4"))
                         .wstring();
            Surface frame(width, height);
            Camera cam;
            cam.w = cam.h = 80;
            cam.pixels.assign(80 * 80 * 4, 0);
            std::fill_n(cam.pixels.begin(), 80 * 40 * 4, 255);
            {
                Mp4 mp(p, width, height, rate, 1800000, true);
                std::vector<short> silence(44100 / rate);
                mp.tick(0);
                for (int i = 0; i < rate; i++) {
                    PatBlt(frame.dc, 0, 0, width, height / 2, WHITENESS);
                    PatBlt(frame.dc, 0, height / 2, width, height / 2, BLACKNESS);
                    cam.draw(frame.dc, width - 94, height - 94, 80, true);
                    GdiFlush();
                    mp.frame(frame.bits, i * 10000000LL / rate);
                    std::fill(silence.begin(), silence.end(), 0);
                    mp.pcm(silence.data(), (DWORD)silence.size() * 2);
                }
                mp.finish();
            }
            verifySavedVideo(p, width, height);
            if (height == 480) {
                auto combined = p + L".combined.mp4";
                joinParts({p, p}, combined);
                verifySavedVideo(combined, width, height);
                auto original = readerFor(combined);
                auto total = durationOf(original.Get());
                if (total < 18000000 || total > 23000000)
                    throw std::runtime_error("Recovery duration");
                original.Reset();
                for (bool remove : {false, true}) {
                    auto editPath = p + L".export.mp4";
                    std::atomic<bool> stop{false};
                    std::atomic<int> progress{0};
                    renderEdit(combined, editPath, {2000000, 9000000, remove}, stop, progress);
                    verifySavedVideo(editPath, width, height);
                    auto edited = readerFor(editPath);
                    Tick span = durationOf(edited.Get());
                    if (std::abs(span - (remove ? total - 7000000 : 7000000)) > 2000000)
                        throw std::runtime_error("Wrong edited duration");
                    ComPtr<IMFMediaType> audio;
                    check(edited->GetNativeMediaType(aStream, 0, &audio), "Missing edited audio");
                    edited.Reset();
                    DeleteFileW(editPath.c_str());
                }
                DeleteFileW(combined.c_str());
            }
            DeleteFileW(p.c_str());
        }
        return 0;
    } catch (const std::exception &e) {
        FILE *f = nullptr;
        fopen_s(&f, "encoder-test-error.txt", "w");
        if (f) {
            fprintf(f, "%s\n", e.what());
            fclose(f);
        }
        return 3;
    }
}
// Exercise the application's own windows on a Windows runner. The recording
// process generates text, camera pixels and sound without accessing live devices.
static int expectedButton = 0;
static BOOL CALLBACK answerTestDialog(HWND dlg, LPARAM parent) {
    if (GetWindow(dlg, GW_OWNER) != (HWND)parent || getText(dlg) != L"Close NovaScreen")
        return TRUE;
    HWND btn = GetDlgItem(dlg, expectedButton);
    if (btn) {
        PostMessageW(btn, BM_CLICK, 0, 0);
        return FALSE;
    }
    return TRUE;
}
static void CALLBACK testDialogTimer(HWND hwnd, UINT, UINT_PTR, DWORD) {
    EnumThreadWindows(GetCurrentThreadId(), answerTestDialog, (LPARAM)hwnd);
}
static int runWindowTest(HWND hwnd) {
    auto fail = [](const char *why) {
        FILE *log = nullptr;
        fopen_s(&log, "encoder-test-error.txt", "w");
        if (log) {
            fprintf(log, "Window test failed: %s\n", why);
            fclose(log);
        }
        ExitProcess(5);
    };
    if (shouldExit(true, Failed) || shouldExit(false, Saved) || !shouldExit(true, Cancelled))
        fail("exit policy");
    ShowWindow(hwnd, SW_MAXIMIZE);
    SendMessageW(control(ID_ABOUT), BM_CLICK, 0, 0);
    if (!about::verified || !IsWindowEnabled(hwnd)) fail("About Us dialog");
    if (!IsZoomed(hwnd))
        fail("maximize");
    MSG key{};
    key.message = WM_KEYDOWN;
    key.wParam = VK_F11;
    handleScreenKey(hwnd, key);
    RECT wr{};
    GetWindowRect(hwnd, &wr);
    MONITORINFO mon{sizeof(mon)};
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mon);
    if (!fullScreen || !EqualRect(&wr, &mon.rcMonitor) || !IsWindowVisible(control(ID_EXIT)))
        fail("F11 bounds");
    key.wParam = VK_ESCAPE;
    handleScreenKey(hwnd, key);
    if (fullScreen || !IsZoomed(hwnd))
        fail("Esc restore");
    ShowWindow(hwnd, SW_RESTORE);
    SendMessageW(control(ID_FULL), BM_CLICK, 0, 0);
    if (!fullScreen)
        fail("full screen button");
    SendMessageW(control(ID_FULL), BM_CLICK, 0, 0);
    if (fullScreen || IsZoomed(hwnd))
        fail("normal restore");
    auto tmp =
        fs::temp_directory_path() / (L"NovaScreen-window-" + std::to_wstring(GetCurrentProcessId()));
    fs::create_directories(tmp);
    testFolder = tmp.wstring();
    put(ID_DEST, testFolder);
    live::start({0, 0, 480, 300});
    if (!live::bar || !live::canvas)
        fail("toolbar windows");
    live::change(100 + Cover);
    SendMessageW(live::canvas, WM_LBUTTONDOWN, 0, MAKELPARAM(12, 22));
    SendMessageW(live::canvas, WM_LBUTTONUP, 0, MAKELPARAM(90, 72));
    if (live::drawing.count != 1)
        fail("toolbar draw");
    live::change(live::Undo);
    if (live::drawing.count)
        fail("undo");
    live::change(live::Redo);
    if (live::drawing.count != 1)
        fail("redo");
    live::stop();
    SendMessageW(control(ID_MINIMIZE), BM_SETCHECK, BST_UNCHECKED, 0);
    SendMessageW(control(ID_PROFILE), CB_SETCURSEL, 5, 0);
    SendMessageW(control(ID_ZOOM), BM_SETCHECK, BST_CHECKED, 0);
    auto pump = [&](auto predicate, const char *why) {
        auto begin = GetTickCount64();
        while (!predicate()) {
            if (GetTickCount64() - begin > 20000)
                fail(why);
            MSG msg{};
            if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            } else
                Sleep(5);
        }
    };
    auto startTake = [&]() {
        SendMessageW(control(ID_START), BM_CLICK, 0, 0);
        if (!working || !session.process)
            fail("launch recording child");
        pump(
            [] {
                return !working ||
                       frameCount >= 10 && readValue(session.data->frames) >= (session.data->fps / 2);
            },
            "first 10 frames");
        if (!working)
            fail("recording exited too soon");
        return session.path;
    };
    auto checkReady = [&]() {
        pump([] { return !working; }, "stop timeout");
        if (!IsWindow(hwnd) || session.process || stopFlag || pauseFlag ||
            !IsWindowEnabled(control(ID_START)) || !IsWindowEnabled(control(ID_PROFILE)) ||
            !IsWindowEnabled(control(ID_TRIAL)))
            fail("controls not restored");
    };
    if (FAILED(MFStartup(MF_VERSION)))
        fail("load saved recording");
    auto decode = [&](const std::wstring &p) {
        if (!fs::exists(p) || fs::file_size(p) < 100 || lastFile != p)
            fail("MP4 missing or wrong last path");
        ComPtr<IMFSourceReader> reader;
        if (FAILED(MFCreateSourceReaderFromURL(p.c_str(), nullptr, &reader)))
            fail("reopen MP4");
        DWORD stream = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;
        ComPtr<IMFMediaType> mt;
        MFCreateMediaType(&mt);
        mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        if (FAILED(reader->SetCurrentMediaType(stream, nullptr, mt.Get())))
            fail("request NV12");
        mt.Reset();
        reader->GetCurrentMediaType(stream, &mt);
        UINT32 w = 0, h = 0;
        if (!mt || FAILED(MFGetAttributeSize(mt.Get(), MF_MT_FRAME_SIZE, &w, &h)) || w != 1366 ||
            h != 768)
            fail("native resolution");
        int samples = 0;
        bool readable = false;
        for (int i = 0; i < 90; i++) {
            DWORD flags = 0;
            LONGLONG pts = 0;
            ComPtr<IMFSample> f;
            if (FAILED(reader->ReadSample(stream, 0, nullptr, &flags, &pts, &f)))
                fail("decode MP4");
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
                break;
            if (!f)
                continue;
            ++samples;
            if (pts < 2300000 || pts > 11000000)
                continue;
            ComPtr<IMFMediaBuffer> buf;
            if (FAILED(f->ConvertToContiguousBuffer(&buf)))
                fail("zoom buffer");
            ComPtr<IMF2DBuffer> planar;
            BYTE *top = nullptr;
            LONG pitch = (LONG)w;
            DWORD bytes = 0;
            bool locked = SUCCEEDED(buf.As(&planar)) && SUCCEEDED(planar->Lock2D(&top, &pitch));
            if (!locked && (FAILED(buf->Lock(&top, nullptr, &bytes)) || bytes < w * h))
                fail("zoom luma");
            int dark = 0, light = 0;
            for (int y = 230; y < 530; y++)
                for (int x = 603; x < 739; x++) {
                    int v = top[(ptrdiff_t)y * pitch + x];
                    dark += v < 90;
                    light += v > 190;
                }
            if (locked)
                planar->Unlock2D();
            else
                buf->Unlock();
            if (dark > 180 && light > 4000)
                readable = true;
        }
        if (samples < 8 || !readable)
            fail("zoomed text contrast or frame count");
    };
    auto first = startTake();
    SendMessageW(control(ID_STOP), BM_CLICK, 0, 0);
    checkReady();
    if (!review::window || IsWindowEnabled(hwnd) || !review::draft || fs::exists(review::suggested))
        fail("missing draft preview");
    decode(first);
    auto originalSize = fs::file_size(first);
    if (!review::item(review::Trim) || !review::item(review::Cut))
        fail("missing edit buttons");
    auto clickReview = [](int id) { SendMessageW(review::item(id), BM_CLICK, 0, 0); };
    clickReview(review::Save);
    if (!review::window || review::exporter.joinable() || !fs::exists(first))
        fail("save cancellation");
    SendMessageW(review::window, WM_CLOSE, 0, 0);
    if (review::window || !IsWindowEnabled(hwnd) || !fs::exists(first))
        fail("keep draft");
    SendMessageW(control(ID_OPEN), BM_CLICK, 0, 0);
    if (!review::window)
        fail("reopen preview");
    review::testSelection = (tmp / L"missing folder" / L"failed.mp4").wstring();
    clickReview(review::Save);
    pump([] { return !review::exporter.joinable(); }, "failed export timeout");
    if (!review::window || !review::result || !fs::exists(first))
        fail("failed export lost draft");
    review::testSelection = (tmp / L"Recording 01 \u0939\u093f\u0902\u0926\u0940.mp4").wstring();
    clickReview(review::Save);
    pump([] { return !review::exporter.joinable(); }, "save as timeout");
    if (review::window || review::draft || !IsWindowEnabled(hwnd) ||
        fs::file_size(review::testSelection) != originalSize)
        fail("save as");
    decode(review::testSelection);
    SendMessageW(control(ID_OPEN), BM_CLICK, 0, 0);
    if (!review::window || review::draft)
        fail("review saved");
    auto copy = (tmp / L"Copy.mp4").wstring();
    review::testSelection = copy;
    clickReview(review::Save);
    pump([] { return !review::exporter.joinable(); }, "save copy timeout");
    if (review::window || !fs::exists(copy) || fs::file_size(copy) != originalSize)
        fail("copy output");
    decode(copy);
    DeleteFileW(copy.c_str());
    simulateStuckCleanup = true;
    SendMessageW(control(ID_PROFILE), CB_SETCURSEL, 4, 0);
    auto second = startTake();
    if (second == first)
        fail("reused file");
    SendMessageW(hwnd, WM_HOTKEY, ID_STOP, 0);
    checkReady();
    decode(second);
    if (!review::window || !review::draft)
        fail("F9 preview");
    clickReview(review::Back);
    if (!IsWindowEnabled(hwnd) || !fs::exists(second))
        fail("draft after F9");
    SendMessageW(control(ID_PROFILE), CB_SETCURSEL, 5, 0);
    simulateStuckCleanup = false;
    library::show();
    if (!library::view || library::files.size() < 2)
        fail("history missing clips");
    DestroyWindow(library::view);
    simulateStuckWriter = true;
    auto partial = startTake();
    auto keptPart = partName(partial, 1);
    pump([&] { return !working || fs::exists(keptPart) && readValue(session.data->frames) > 35; },
         "checkpoint not written");
    if (!working)
        fail("early recovery exit");
    stopRecord();
    checkReady();
    if (lastFile != second || fs::exists(partial) || !fs::exists(partial + L".partial.mp4"))
        fail("failed save recovery");
    library::load(testFolder);
    if (std::none_of(library::files.begin(), library::files.end(),
                     [&](auto &f) { return f.file == keptPart && f.kind == L"Recovery"; }))
        fail("missing history recovery");
    lastFile = keptPart;
    decode(keptPart);
    review::draft = false;
    review::suggested = keptPart;
    review::show();
    if (!review::item(review::Recover))
        fail("missing recover button");
    review::testSelection = (tmp / L"Recovered.mp4").wstring();
    clickReview(review::Recover);
    pump([] { return !review::exporter.joinable(); }, "recovery timeout");
    if (review::window || !fs::exists(keptPart))
        fail("restore lost original");
    decode(review::testSelection);
    DeleteFileW(review::testSelection.c_str());
    DeleteFileW(keptPart.c_str());
    simulateStuckWriter = false;
    auto rolling = startTake();
    pump([&] { return !working || readValue(session.data->seconds) >= 2; }, "rolling checkpoints");
    if (!working)
        fail("rolling exit");
    stopRecord();
    checkReady();
    if (fs::exists(partName(rolling, 1)))
        fail("orphaned checkpoint");
    decode(rolling);
    auto span = durationOf(readerFor(rolling).Get());
    if (span < 18000000)
        fail("missing segments");
    clickReview(review::Back);
    DeleteFileW(rolling.c_str());
    simulateStuckCleanup = true;
    startTake();
    auto last = review::nextTarget;
    SetTimer(hwnd, 802, 40, testDialogTimer);
    expectedButton = IDNO;
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    if (!IsWindow(hwnd) || stopFlag || !working || exitAfterSave)
        fail("No should continue");
    pauseRecord();
    Sleep(90);
    expectedButton = IDYES;
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    KillTimer(hwnd, 802);
    if (!stopFlag)
        fail("Yes should save");
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    pump([&] { return !IsWindow(hwnd); }, "save and exit");
    if (session.process || working)
        fail("child retained after exit");
    decode(last);
    MFShutdown();
    for (const auto &name : {first, second, partial + L".partial.mp4", last})
        DeleteFileW(name.c_str());
    DeleteFileW((tmp / L"Recording 01 \u0939\u093f\u0902\u0926\u0940.mp4").c_str());
    RemoveDirectoryW((tmp / L"NovaScreen Drafts").c_str());
    RemoveDirectoryW(tmp.c_str());
    return 0;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR cmd, int show) {
    constexpr wchar_t childArg[] = L"--capture-session ";
    if (wcsncmp(cmd, childArg, wcslen(childArg)) == 0) {
        SetProcessDPIAware();
        return childSession(cmd + wcslen(childArg));
    }
    if (wcsstr(cmd, L"--self-test"))
        return selfTest();
    uiTest = wcscmp(cmd, L"--window-test") == 0;
    SetProcessDPIAware();
    HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX ic{sizeof(ic), ICC_STANDARD_CLASSES | ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&ic);
    WNDCLASSW wc{};
    wc.lpfnWndProc = proc;
    wc.hInstance = instance;
    wc.lpszClassName = L"NovaScreenStudioWindow";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hbrBackground = CreateSolidBrush(RGB(245, 248, 252));
    RegisterClassW(&wc);
    RECT r{0, 0, 900, 660};
    DWORD style = studioStyle;
    AdjustWindowRect(&r, style, FALSE);
    RECT work{};
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0))
        r.bottom = std::min(r.bottom, work.bottom - work.top + r.top);
    HWND hwnd =
        CreateWindowW(wc.lpszClassName, L"NovaScreen Studio  2.1", style, CW_USEDEFAULT, CW_USEDEFAULT,
                      r.right - r.left, r.bottom - r.top, nullptr, nullptr, instance, nullptr);
    if (!hwnd) {
        if (SUCCEEDED(com))
            CoUninitialize();
        return 1;
    }
    if (uiTest) {
        int result = runWindowTest(hwnd);
        if (SUCCEEDED(com))
            CoUninitialize();
        return result;
    }
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (!handleScreenKey(hwnd, m) && !IsDialogMessageW(review::window  ? review::window
                                                           : library::view ? library::view
                                                                           : hwnd,
                                                           &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    if (SUCCEEDED(com))
        CoUninitialize();
    return (int)m.wParam;
}
