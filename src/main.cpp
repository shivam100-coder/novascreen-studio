#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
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
static constexpr UINT WM_FINISH = WM_APP + 1, WM_STATUS = WM_APP + 2;
static HWND win = nullptr, statusBar = nullptr;
static std::atomic<bool> stopFlag{false}, pauseFlag{false}, working{false};
static std::atomic<int> frameCount{0}, secondsRecorded{0};
static std::thread worker;
static std::wstring lastFile;
static void report(const std::wstring &s) {
    PostMessageW(win, WM_STATUS, 0, (LPARAM) new std::wstring(s));
}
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
    Mp4(const std::wstring &path, int width, int height, int rate, int bitrate, bool mic)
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
        check(writer->SetInputMediaType(video, in.Get(), nullptr), "RGB video input");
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
struct Microphone {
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
    void drain(Mp4 &writer, bool requeue) {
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
    void pause(Mp4 &w) {
        if (running) {
            waveInReset(handle);
            running = false;
            drain(w, false);
        }
    }
    ~Microphone() {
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
    std::mutex mx, srcMx;
    ComPtr<IMFMediaSource> source;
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
                {
                    std::lock_guard<std::mutex> l(srcMx);
                    source = local;
                }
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
        {
            std::lock_guard<std::mutex> l(srcMx);
            if (source)
                source->Shutdown();
        }
        if (t.joinable())
            t.join();
        {
            std::lock_guard<std::mutex> l(srcMx);
            source.Reset();
        }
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
struct Config {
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
static void record(Config c) {
    std::wstring message;
    FinishCode result = Failed;
    bool createdTemp = false;
    std::wstring temp = c.path + L".partial.mp4";
    try {
        MFSession mf;
        for (int i = c.countdown; i > 0 && !stopFlag; i--) {
            report(L"Recording starts in " + std::to_wstring(i) + L" seconds. F9 to stop.");
            for (int j = 0; j < 10 && !stopFlag; j++)
                Sleep(100);
        }
        if (stopFlag)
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
        RecordedPointer pointer;
        Camera camera;
        if (c.camera) {
            camera.start();
            for (int i = 0; i < 50 && !camera.ready && !camera.failed && !stopFlag; i++)
                Sleep(100);
            if (stopFlag)
                throw BeforeCaptureCancelled{};
            if (!camera.ready)
                throw std::runtime_error(
                    "Camera unavailable. Check camera permission or switch overlay off.");
        }
        {
            Mp4 writer(temp, w, h, c.fps, c.bitrate, c.mic || c.clickSound);
            createdTemp = true;
            std::vector<short> silent(4410);
            LONGLONG tickSamples = 0;
            Microphone mic;
            if (c.mic) {
                mic.open();
                mic.start();
            }
            report(L"Recording - F8 pause / F9 stop");
            auto start = steady_clock::now(), next = start, clickTime = start - seconds(10);
            auto paused = steady_clock::duration::zero();
            bool oldDown = false;
            POINT anchor{};
            const auto interval = nanoseconds(1000000000LL / c.fps);
            LONGLONG last = -1;
            while (!stopFlag) {
                if (pauseFlag) {
                    auto p = steady_clock::now();
                    mic.pause(writer);
                    pointer.reset();
                    while (pauseFlag && !stopFlag)
                        Sleep(40);
                    paused += steady_clock::now() - p;
                    next = steady_clock::now();
                    if (!stopFlag && c.mic)
                        mic.start();
                    continue;
                }
                auto now = steady_clock::now();
                if (now < next) {
                    mic.drain(writer, true);
                    Sleep(2);
                    continue;
                }
                next = std::max(next + interval, now + interval / 4);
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
                if (click && PtInRect(&c.area, mouse)) {
                    clickTime = now;
                    anchor = mouse;
                    if (c.clickSound)
                        writer.tick(duration_cast<nanoseconds>(now - start - paused).count() / 100);
                }
                double elapsed = duration<double>(now - clickTime).count();
                double v = std::clamp(std::min(elapsed / 0.23, (1.45 - elapsed) / 0.36), 0.0, 1.0);
                double z = c.zoom ? 1.0 + 0.24 * v * v * (3 - 2 * v) : 1.0;
                int vw = (int)(sw / z), vh = (int)(sh / z);
                int sx = std::clamp(anchor.x - vw / 2, c.area.left, c.area.right - vw),
                    sy = std::clamp(anchor.y - vh / 2, c.area.top, c.area.bottom - vh);
                if (uiTest) {
                    PatBlt(surface.dc, 0, 0, w, h, WHITENESS);
                } else if (!StretchBlt(surface.dc, 0, 0, w, h, surface.screen, sx, sy, vw, vh,
                                       captureOperation(c)))
                    throw std::runtime_error(
                        "Screen capture failed (secure desktop or display disconnected)");
                if (c.cursor)
                    pointer.draw(surface.dc, sx, sy, vw, vh, w, h);
                if (c.ripple && elapsed < 0.45)
                    drawHighlight(surface.dc, (anchor.x - sx) * w / vw, (anchor.y - sy) * h / vh,
                                  10 + (int)(elapsed * 39), RGB(247, 168, 25));
                if (c.camera) {
                    int size = std::min(std::min(w, h) - 8, std::max(48, h * c.cameraSize / 100));
                    int x = c.camPosition % 2 == 0 ? w - size - 14 : 14;
                    int y = c.camPosition < 2 ? h - size - 14 : 14;
                    camera.draw(surface.dc, std::clamp(x, 0, w - size), std::clamp(y, 0, h - size), size,
                                c.round, c.flipCam);
                }
                GdiFlush();
                LONGLONG ts = duration_cast<nanoseconds>(now - start - paused).count() / 100;
                ts = std::max(ts, last + 1);
                writer.frame(surface.bits, ts);
                last = ts;
                frameCount++;
                secondsRecorded = (int)(ts / 10000000);
                mic.drain(writer, true);
                if (!c.mic && c.clickSound) {
                    LONGLONG end = ts * 44100 / 10000000 + 44100 / c.fps;
                    while (tickSamples < end) {
                        int n = (int)std::min<LONGLONG>(4410, end - tickSamples);
                        std::fill_n(silent.data(), n, 0);
                        writer.pcm(silent.data(), n * 2);
                        tickSamples += n;
                    }
                }
            }
            mic.pause(writer);
            if (frameCount.load() == 0)
                throw BeforeCaptureCancelled{};
            writer.finish();
            camera.stop();
        }
        if (!MoveFileExW(temp.c_str(), c.path.c_str(), MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error(
                "Could not rename recording. Your temporary MP4 may be recoverable.");
        result = Saved;
        message = L"Saved: " + c.path;
    } catch (const BeforeCaptureCancelled &) {
        result = Cancelled;
        if (createdTemp && frameCount == 0)
            DeleteFileW(temp.c_str());
        message = L"Cancelled before recording started.";
    } catch (const std::exception &e) {
        message = L"Recording stopped: " + wide(e.what());
        if (GetFileAttributesW(temp.c_str()) != INVALID_FILE_ATTRIBUTES)
            message += L"\nTemporary file: " + temp;
    }
    if (result == Saved)
        lastFile = c.path;
    PostMessageW(win, WM_FINISH, result, (LPARAM) new std::wstring(message));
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
    ID_TIMER = 301
};
static HFONT regular = nullptr, big = nullptr, smallFont = nullptr;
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
    add(L"STATIC", s, 0, x, y, w, h);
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
        c.bitrate = 3800000;
        break;
    case 3:
        c.height = 1080;
        c.fps = 30;
        c.bitrate = 6200000;
        break;
    default:
        c.height = 1080;
        c.fps = 60;
        c.bitrate = 7500000;
    }
    c.layered = checked(ID_LAYERED);
    c.flipCam = checked(ID_FLIP);
    c.mic = checked(ID_MIC);
    c.camera = checked(ID_CAMERA);
    c.round = checked(ID_ROUND);
    c.cursor = checked(ID_CURSOR);
    c.ripple = checked(ID_RIPPLE);
    c.zoom = checked(ID_ZOOM);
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
static void startRecord(bool test = false) {
    if (working)
        return;
    try {
        Config c = configFromUi();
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
        worker = std::thread(record, c);
    } catch (const std::exception &e) {
        working = false;
        setRecordingUi(false);
        MessageBoxW(win, wide(e.what()).c_str(), L"Cannot start recording", MB_OK | MB_ICONERROR);
    }
}
static void pauseRecord() {
    if (!working || stopFlag)
        return;
    bool p = !pauseFlag.load();
    pauseFlag = p;
    SetWindowTextW(control(ID_PAUSE), p ? L"Resume  F8" : L"Pause  F8");
    SetWindowTextW(statusBar, p ? L"Paused - F8 resume / F9 stop" : L"Recording - F8 pause / F9 stop");
}
static void stopRecord() {
    if (working) {
        stopFlag = true;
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
    bg = CreateSolidBrush(RGB(247, 249, 252));
    brand = CreateSolidBrush(RGB(19, 35, 60));
    button(ID_TRIAL, L"5s test recording", 355, 19, 176, 41, true);
    button(ID_FULL, L"Full screen  F11", 542, 19, 151, 41);
    button(ID_EXIT, L"X", 704, 19, 47, 41);
    ShowWindow(control(ID_EXIT), SW_HIDE);
    label(L"CAPTURE", 24, 96);
    label(L"RECORDING QUALITY", 391, 96);
    combo(ID_MODE, 24, 120, 340,
          {L"Full screen (primary monitor)", L"All monitors", L"Custom region", L"Selected window"});
    combo(ID_PROFILE, 391, 120, 360,
          {L"Ultra Lite  •  480p / 15 FPS", L"Eco  •  720p / 20 FPS", L"Balanced  •  720p / 30 FPS",
           L"Full HD  •  1080p / 30 FPS", L"Performance  •  1080p / 60 FPS"});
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
    label(L"VIDEO & AUDIO", 24, 239);
    label(L"CURSOR EFFECTS", 391, 239);
    checkBox(ID_MIC, L"Microphone", 24, 264, 340, false);
    checkBox(ID_CAMERA, L"Webcam overlay", 24, 292, 340, false);
    checkBox(ID_ROUND, L"Round camera frame", 24, 320, 340, true);
    checkBox(ID_CURSOR, L"Show mouse cursor", 391, 264, 350, true);
    checkBox(ID_RIPPLE, L"Click ripple animation", 391, 292, 350, true);
    checkBox(ID_ZOOM, L"Smooth click zoom", 391, 320, 350, false);
    checkBox(ID_SOUND, L"Soft click in recording", 391, 348, 350, false);
    label(L"Camera position", 24, 353, 125);
    combo(ID_POSITION, 152, 349, 195, {L"Bottom right", L"Bottom left", L"Top right", L"Top left"});
    label(L"Camera size", 24, 387, 125);
    combo(ID_SIZE, 152, 383, 195, {L"Small", L"Medium", L"Large"}, 1);
    label(L"Countdown", 391, 387, 115);
    combo(ID_COUNT, 505, 383, 246, {L"None", L"3 seconds", L"5 seconds"}, 1);
    checkBox(ID_MINIMIZE, L"Minimize when recording", 24, 424, 350, true);
    checkBox(ID_FLIP, L"Flip camera vertically", 391, 424, 340, false);
    label(L"SAVE LOCATION", 24, 464, 180);
    edit(ID_DEST, defaultFolder().c_str(), 24, 489, 615);
    button(ID_BROWSE, L"Browse...", 650, 488, 101, 29, true);
    button(ID_START, L"Start recording", 24, 536, 195, 43);
    button(ID_PAUSE, L"Pause  F8", 230, 536, 121, 43);
    button(ID_STOP, L"Stop  F9", 361, 536, 121, 43);
    button(ID_OPEN, L"Play last", 492, 536, 120, 43);
    button(ID_FOLDER, L"Folder", 622, 536, 129, 43);
    statusBar = add(L"STATIC", L"Ready. Choose 5s test recording to check picture and sound.", 0, 24, 595,
                    727, 25);
    timerLabel = add(L"STATIC", L"00:00:00", 0, 24, 624, 270, 22);
    infoLabel = add(L"STATIC", L"MP4   /   H.264     •     v1.3", SS_RIGHT, 360, 624, 391, 22);
    SendMessageW(infoLabel, WM_SETFONT, (WPARAM)smallFont, TRUE);
    EnableWindow(control(ID_OPEN), FALSE);
    setRecordingUi(false);
    refreshWindows();
    modeChanged();
    BOOL pauseKey = RegisterHotKey(win, ID_PAUSE, MOD_NOREPEAT, VK_F8);
    BOOL stopKey = RegisterHotKey(win, ID_STOP, MOD_NOREPEAT, VK_F9);
    if (!pauseKey || !stopKey)
        SetWindowTextW(statusBar, L"One or more hotkeys unavailable. Use window controls.");
    SetTimer(win, ID_TIMER, 500, nullptr);
}
// A modal confirmation can dispatch WM_FINISH while the prompt is still open.
static std::unique_ptr<std::wstring> deferredMessage;
static WPARAM deferredCode = Failed;
static bool shouldExit(bool closing, WPARAM result) {
    return closing && (result == Saved || result == Cancelled);
}
static void finishRecording(HWND hwnd, WPARAM code, std::unique_ptr<std::wstring> message) {
    if (worker.joinable())
        worker.join();
    working = false;
    pauseFlag = false;
    bool exitNow = shouldExit(exitAfterSave, code);
    exitAfterSave = false;
    bool preview = trialRun && code == Saved && !exitNow;
    trialRun = false;
    if (exitNow) {
        DestroyWindow(hwnd);
        return;
    }
    setRecordingUi(false);
    SetWindowTextW(hwnd, L"NovaScreen Studio  1.3");
    if (IsIconic(hwnd))
        ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
    SetWindowTextW(statusBar, message->c_str());
    if (preview)
        ShellExecuteW(hwnd, L"open", lastFile.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (code == Failed && !uiTest)
        MessageBoxW(hwnd, message->c_str(), L"Recording could not be saved", MB_OK | MB_ICONWARNING);
}
static void requestClose(HWND hwnd) {
    if (closePrompt || exitAfterSave)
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
        if (deferredMessage) {
            finishRecording(hwnd, deferredCode, std::move(deferredMessage));
            return;
        }
    } else
        exitAfterSave = true;
    if (exitAfterSave)
        stopRecord();
}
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
        bool primary = item.CtlID == ID_START || item.CtlID == ID_TRIAL || item.CtlID == ID_STOP;
        COLORREF color = off                                               ? RGB(230, 234, 241)
                         : item.CtlID == ID_START || item.CtlID == ID_STOP ? RGB(200, 39, 67)
                         : item.CtlID == ID_TRIAL                          ? RGB(34, 104, 167)
                                                                           : RGB(218, 231, 247);
        if (down)
            color = RGB(38, 63, 97);
        FillRect(dc, &a,
                 (item.CtlID == ID_TRIAL || item.CtlID == ID_FULL || item.CtlID == ID_EXIT) ? brand : bg);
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
        SetBkColor(dc, RGB(247, 249, 252));
        return (LRESULT)bg;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == ID_FULL)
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
            ShellExecuteW(hwnd, L"open", lastFile.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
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
        if (wp == ID_PAUSE)
            pauseRecord();
        if (wp == ID_STOP)
            stopRecord();
        return 0;
    case WM_TIMER:
        if (wp == ID_TIMER) {
            wchar_t buf[100];
            int t = secondsRecorded.load();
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
    case WM_STATUS: {
        std::unique_ptr<std::wstring> s((std::wstring *)lp);
        if (!stopFlag)
            SetWindowTextW(statusBar, s->c_str());
        return 0;
    }
    case WM_FINISH: {
        std::unique_ptr<std::wstring> note(reinterpret_cast<std::wstring *>(lp));
        if (closePrompt) {
            deferredCode = wp;
            deferredMessage = std::move(note);
        } else
            finishRecording(hwnd, wp, std::move(note));
        return 0;
    }
    case WM_CLOSE:
        requestClose(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, ID_TIMER);
        UnregisterHotKey(hwnd, ID_PAUSE);
        UnregisterHotKey(hwnd, ID_STOP);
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
// thread uses a white synthetic frame and no camera or microphone in this test.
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
    auto path = fs::temp_directory_path() /
                (L"NovaScreen-window-" + std::to_wstring(GetCurrentProcessId()) + L".mp4");
    Config cfg;
    cfg.area = {0, 0, 320, 240};
    cfg.countdown = 0;
    cfg.path = path.wstring();
    cfg.cursor = false;
    cfg.ripple = false;
    working = true;
    setRecordingUi(true);
    worker = std::thread(record, cfg);
    auto waitStart = GetTickCount64();
    while (frameCount < 5 && GetTickCount64() - waitStart < 15000)
        Sleep(10);
    if (frameCount < 5)
        fail("synthetic capture");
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
    // Repeated close during finalization should have no further effect.
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    waitStart = GetTickCount64();
    while (IsWindow(hwnd) && GetTickCount64() - waitStart < 15000) {
        MSG m{};
        if (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        } else
            Sleep(5);
    }
    if (IsWindow(hwnd) || worker.joinable() || lastFile != cfg.path || !fs::exists(path) ||
        fs::file_size(path) < 100)
        fail("save and close");
    if (FAILED(MFStartup(MF_VERSION)))
        fail("load saved recording");
    {
        ComPtr<IMFSourceReader> r;
        if (FAILED(MFCreateSourceReaderFromURL(cfg.path.c_str(), nullptr, &r)))
            fail("open saved recording");
        ComPtr<IMFSample> frame;
        for (int i = 0; i < 20 && !frame; i++) {
            DWORD flags = 0;
            if (FAILED(r->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags,
                                     nullptr, &frame)))
                fail("read saved recording");
        }
        if (!frame)
            fail("empty recording");
    }
    MFShutdown();
    DeleteFileW(path.c_str());
    return 0;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR cmd, int show) {
    if (wcsstr(cmd, L"--self-test"))
        return selfTest();
    uiTest = wcscmp(cmd, L"--window-test") == 0;
    SetProcessDPIAware();
    HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX ic{sizeof(ic), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&ic);
    WNDCLASSW wc{};
    wc.lpfnWndProc = proc;
    wc.hInstance = instance;
    wc.lpszClassName = L"NovaScreenStudioWindow";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hbrBackground = CreateSolidBrush(RGB(247, 249, 252));
    RegisterClassW(&wc);
    RECT r{0, 0, 780, 660};
    DWORD style = studioStyle;
    AdjustWindowRect(&r, style, FALSE);
    RECT work{};
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0))
        r.bottom = std::min(r.bottom, work.bottom - work.top + r.top);
    HWND hwnd =
        CreateWindowW(wc.lpszClassName, L"NovaScreen Studio  1.3", style, CW_USEDEFAULT, CW_USEDEFAULT,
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
        if (!handleScreenKey(hwnd, m) && !IsDialogMessageW(hwnd, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    if (SUCCEEDED(com))
        CoUninitialize();
    return (int)m.wParam;
}
