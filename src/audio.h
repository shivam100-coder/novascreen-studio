#pragma once
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <deque>
// The output clock comes from the video. Keep a small amount of audio to
// cover the waveIn packet interval and use silence when an endpoint is idle.
struct Mixer {
    std::deque<short> voice, desktop;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    unsigned rate = 0, channels = 0, phase = 0;
    bool useMic = false, useDesktop = false;
    LONGLONG written = 0;
    static void push(std::deque<short> &q, short sample) {
        if (q.size() >= 44100)
            q.pop_front();
        q.push_back(sample);
    }
    static short pop(std::deque<short> &q) {
        if (q.empty())
            return 0;
        short v = q.front();
        q.pop_front();
        return v;
    }
    void pcm(void *bytes, DWORD n) {
        for (DWORD i = 0; i + 1 < n; i += 2) {
            short s;
            memcpy(&s, (BYTE *)bytes + i, 2);
            push(voice, s);
        }
    }
    void open() {
        ComPtr<IMMDeviceEnumerator> devices;
        ComPtr<IMMDevice> device;
        check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices)),
              "Audio devices");
        check(devices->GetDefaultAudioEndpoint(eRender, eConsole, &device),
              "No default speakers for system audio");
        check(
            device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)client.GetAddressOf()),
            "Open system audio");
        WAVEFORMATEX *mix = nullptr;
        check(client->GetMixFormat(&mix), "Speaker format");
        rate = mix->nSamplesPerSec;
        channels = mix->nChannels;
        bool floats =
            mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
            (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mix->cbSize >= 22 &&
             reinterpret_cast<WAVEFORMATEXTENSIBLE *>(mix)->SubFormat.Data1 == WAVE_FORMAT_IEEE_FLOAT);
        HRESULT hr = (floats && mix->wBitsPerSample == 32 && channels && rate)
                         ? client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                                              5000000, 0, mix, nullptr)
                         : E_INVALIDARG;
        CoTaskMemFree(mix);
        check(
            hr,
            "System audio unavailable. Use the default Windows speaker format or turn off system audio");
        check(client->GetService(IID_PPV_ARGS(&capture)), "Audio loopback");
        resume();
    }
    void resume() {
        if (client)
            check(client->Start(), "Start system audio");
    }
    void pause() {
        if (client) {
            client->Stop();
            client->Reset();
        }
        voice.clear();
        desktop.clear();
        phase = 0;
    }
    void feed(const float *p, UINT32 count) {
        for (UINT32 i = 0; i < count; i++) {
            float x = p ? p[i * channels] : 0;
            if (p && channels > 1)
                x = (x + p[i * channels + 1]) * 0.5f;
            phase += 44100;
            while (phase >= rate) {
                phase -= rate;
                push(desktop, (short)(std::clamp(x, -1.f, 1.f) * 32767));
            }
        }
    }
    void poll() {
        if (!capture)
            return;
        for (int i = 0; i < 100; i++) {
            UINT32 count = 0;
            DWORD flags = 0;
            BYTE *samples = nullptr;
            check(capture->GetNextPacketSize(&count), "Speaker disconnected");
            if (!count)
                break;
            check(capture->GetBuffer(&samples, &count, &flags, nullptr, nullptr), "Read speaker output");
            feed((flags & AUDCLNT_BUFFERFLAGS_SILENT) ? nullptr : (float *)samples, count);
            check(capture->ReleaseBuffer(count), "Release audio packet");
        }
    }
    void flush(Mp4 &writer, LONGLONG target) {
        short out[2205];
        while (written < target) {
            int count = (int)std::min<LONGLONG>(2205, target - written);
            for (int i = 0; i < count; i++) {
                int v = pop(voice), d = pop(desktop);
                out[i] = (short)(useMic && useDesktop ? (v * 3 + d * 2) / 5 : v + d);
            }
            writer.pcm(out, count * 2);
            written += count;
        }
    }
    ~Mixer() {
        if (client)
            client->Stop();
    }
};
