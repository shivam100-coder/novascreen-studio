#pragma once
using Tick = LONGLONG;
constexpr Tick secondTicks = 10000000;
constexpr DWORD vStream = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;
constexpr DWORD aStream = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM;
static ComPtr<IMFSourceReader> readerFor(const std::wstring &path) {
    ComPtr<IMFSourceReader> r;
    check(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &r), "Open MP4");
    return r;
}
static Tick durationOf(IMFSourceReader *r) {
    PROPVARIANT p{};
    check(r->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &p),
          "Video duration");
    auto n = p.hVal.QuadPart;
    PropVariantClear(&p);
    return n;
}
static std::wstring partName(const std::wstring &file, int index) {
    wchar_t suffix[40];
    swprintf_s(suffix, L".part-%06d.mp4", index);
    return file + suffix;
}
// Pass the compressed H.264 and AAC packets to the MP4 sink unchanged.
// The first video frame in each segment comes from a fresh encoder.
static void joinParts(const std::vector<std::wstring> &files, const std::wstring &output,
                      std::atomic<bool> *stop = nullptr, std::atomic<int> *report = nullptr) {
    ComPtr<IMFSinkWriter> sink;
    check(MFCreateSinkWriterFromURL(output.c_str(), nullptr, nullptr, &sink), "Prepare joined file");
    DWORD tracks[2]{};
    Tick base = 0, lastTime[2] = {-1, -1};
    bool first = true, hasSound = false;
    int step = 0;
    for (auto &path : files) {
        if (report)
            *report = (int)(100 * step++ / files.size());
        auto r = readerFor(path);
        ComPtr<IMFMediaType> video, audio;
        check(r->GetNativeMediaType(vStream, 0, &video), "Read H264");
        bool sound = SUCCEEDED(r->GetNativeMediaType(aStream, 0, &audio));
        if (first) {
            hasSound = sound;
            check(sink->AddStream(video.Get(), &tracks[0]), "Join video stream");
            check(sink->SetInputMediaType(tracks[0], video.Get(), nullptr), "Join video type");
            if (sound) {
                check(sink->AddStream(audio.Get(), &tracks[1]), "Join audio stream");
                check(sink->SetInputMediaType(tracks[1], audio.Get(), nullptr), "Join audio type");
            }
            check(sink->BeginWriting(), "Start join");
            first = false;
        }
        if (sound != hasSound)
            throw std::runtime_error("Incompatible recovery clips");
        Tick end = base;
        bool seen[2]{};
        bool eof[2] = {false, !sound};
        while (!eof[0] || !eof[1]) {
            if (stop && stop->load()) {
                sink->Finalize();
                return;
            }
            DWORD actual = 0, flags = 0;
            Tick t = 0;
            ComPtr<IMFSample> s;
            check(r->ReadSample((DWORD)MF_SOURCE_READER_ANY_STREAM, 0, &actual, &flags, &t, &s),
                  "Read segment");
            GUID kind{};
            ComPtr<IMFMediaType> type;
            check(r->GetCurrentMediaType(actual, &type), "Packet format");
            type->GetGUID(MF_MT_MAJOR_TYPE, &kind);
            int k = kind == MFMediaType_Audio ? 1 : 0;
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                eof[k] = true;
                r->SetStreamSelection(actual, FALSE);
            }
            if (!s)
                continue;
            Tick dur = 0;
            s->GetSampleDuration(&dur);
            Tick pts = std::max(base + t, lastTime[k] + 1);
            s->SetSampleTime(pts);
            UINT64 decode = 0;
            if (SUCCEEDED(s->GetUINT64(MFSampleExtension_DecodeTimestamp, &decode)))
                s->SetUINT64(MFSampleExtension_DecodeTimestamp, decode + base);
            if (seen[k] || base > 0)
                s->SetUINT32(MFSampleExtension_Discontinuity, FALSE);
            check(sink->WriteSample(tracks[k], s.Get()), "Write segment");
            seen[k] = true;
            lastTime[k] = pts;
            if (!k)
                end = std::max(end, pts + dur);
        }
        if (!seen[0] || end <= base)
            throw std::runtime_error("Invalid recovery video");
        base = end;
    }
    check(sink->Finalize(), "Finish joined recording");
}
struct EditRange {
    Tick start = 0, end = 0;
    bool cut = false;
    Tick map(Tick t) const {
        if (cut)
            return t < start ? t : t < end ? -1 : t - (end - start);
        return t >= start && t < end ? t - start : -1;
    }
};
static void renderEdit(const std::wstring &file, const std::wstring &output, EditRange range,
                       std::atomic<bool> &stop, std::atomic<int> &progress) {
    auto r = readerFor(file);
    Tick duration = durationOf(r.Get());
    ComPtr<IMFMediaType> video, audio, type;
    check(r->GetNativeMediaType(vStream, 0, &video), "Video track");
    bool sound = SUCCEEDED(r->GetNativeMediaType(aStream, 0, &audio));
    UINT32 w = 0, h = 0, n = 30, d = 1, bitrate = 0;
    check(MFGetAttributeSize(video.Get(), MF_MT_FRAME_SIZE, &w, &h), "Clip size");
    if (FAILED(MFGetAttributeRatio(video.Get(), MF_MT_FRAME_RATE, &n, &d)) || !d || !n) {
        n = 30;
        d = 1;
    }
    video->GetUINT32(MF_MT_AVG_BITRATE, &bitrate);
    int fps = std::clamp<int>((int)std::lround(double(n) / d), 1, 60);
    check(MFCreateMediaType(&type), "Decode format");
    type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    check(r->SetCurrentMediaType(vStream, nullptr, type.Get()), "Decode for edit");
    type.Reset();
    check(r->GetCurrentMediaType(vStream, &type), "Decoded format");
    if (sound) {
        UINT32 ch = 0, hz = 0;
        audio->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
        audio->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &hz);
        if (ch != 1 || hz != 44100)
            throw std::runtime_error("Edit supports NovaScreen audio only");
        ComPtr<IMFMediaType> pcm;
        check(MFCreateMediaType(&pcm), "PCM");
        pcm->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        pcm->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        pcm->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        check(r->SetCurrentMediaType(aStream, nullptr, pcm.Get()), "Decode audio for edit");
    }
    Mp4 out(output, w, h, fps, std::clamp<int>((int)bitrate, 3500000, 18000000), sound, type.Get());
    bool eof[2] = {false, !sound};
    Tick last = -1;
    while (!stop && (!eof[0] || !eof[1])) {
        DWORD actual = 0, flags = 0;
        Tick t = 0;
        ComPtr<IMFSample> s;
        check(r->ReadSample((DWORD)MF_SOURCE_READER_ANY_STREAM, 0, &actual, &flags, &t, &s),
              "Decode clip");
        ComPtr<IMFMediaType> mt;
        GUID major{};
        check(r->GetCurrentMediaType(actual, &mt), "Decoded media type");
        mt->GetGUID(MF_MT_MAJOR_TYPE, &major);
        int k = major == MFMediaType_Audio ? 1 : 0;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            eof[k] = true;
            r->SetStreamSelection(actual, FALSE);
        }
        if (!s)
            continue;
        progress = (int)std::clamp<Tick>(t * 100 / std::max<Tick>(1, duration), 0, 99);
        if (!range.cut && t >= range.end)
            continue;
        if (!k) {
            Tick pos = range.map(t);
            if (pos >= 0 && pos > last) {
                out.decoded(s.Get(), pos);
                last = pos;
            }
        } else {
            ComPtr<IMFMediaBuffer> b;
            check(s->ConvertToContiguousBuffer(&b), "Edit PCM");
            BYTE *data = nullptr;
            DWORD bytes = 0;
            check(b->Lock(&data, nullptr, &bytes), "Read decoded audio");
            std::vector<short> samples;
            for (DWORD j = 0; j < bytes / 2; j++) {
                if (range.map(t + j * secondTicks / 44100) >= 0) {
                    short x;
                    memcpy(&x, data + j * 2, 2);
                    samples.push_back(x);
                }
            }
            b->Unlock();
            if (!samples.empty())
                out.pcm(samples.data(), (DWORD)samples.size() * 2);
        }
    }
    if (!stop && last < 0)
        throw std::runtime_error("Empty edit");
    out.finish();
}
