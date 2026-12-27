// MP4 through Media Foundation, for the Lite edition on Windows.
#include "recording.h"
#include <QDir>
#include <cmath>
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <wrl/client.h>

namespace flux {
namespace {
using Microsoft::WRL::ComPtr;
class SystemFile final : public MovieFile {
    ComPtr<IMFSinkWriter> writer;
    DWORD video=0,audio=0;
    Plan plan;
    ComPtr<IMFMediaBuffer> last;
    LONGLONG lastAt=-1,heard=0,kept=16;
    bool system=false;
    bool card=false; // The encoder of the graphics card may be at work.
    bool failed(const char *what,HRESULT hr) {
        problem=QString("%1 (0x%2)").arg(QString::fromLatin1(what)).arg(quint32(hr),8,16,QChar('0'));
        again=hr!=HRESULT_FROM_WIN32(ERROR_DISK_FULL) && hr!=HRESULT_FROM_WIN32(ERROR_HANDLE_DISK_FULL);
        // The recording goes on in another file, and not with this one again and again.
        // It says what is wrong a few pictures late. Within the first second it never worked.
        if (again && std::exchange(card,false)) plan.blame("card",lastAt<10000000?2:1);
        return false;
    }
    bool open(bool hardware) {
        ComPtr<IMFAttributes> how;
        HRESULT hr=MFCreateAttributes(&how,4);
        if (FAILED(hr)) return failed("No attributes",hr);
        // In pieces, so that what is there plays if the end never comes.
        how->SetGUID(MF_TRANSCODE_CONTAINERTYPE,MFTranscodeContainerType_FMPEG4);
        how->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS,hardware?TRUE:FALSE);
        // It would make a picture wait for sound that this very thread brings. See behind().
        how->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING,TRUE);
        const auto path=QDir::toNativeSeparators(plan.path);
        hr=MFCreateSinkWriterFromURL(reinterpret_cast<const wchar_t *>(path.utf16()),nullptr,how.Get(),&writer);
        if (FAILED(hr)) return failed("The file could not be opened",hr);
        const UINT32 w=UINT32(plan.size.width()),h=UINT32(plan.size.height());
        const auto rate=UINT32(std::lround(10e6*std::pow(double(w)*h/(1920.*1080),0.75)));
        ComPtr<IMFMediaType> out,in;
        if (FAILED(hr=MFCreateMediaType(&out)) || FAILED(hr=MFCreateMediaType(&in))) return failed("No media type",hr);
        out->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);out->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_H264);
        out->SetUINT32(MF_MT_AVG_BITRATE,rate);out->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
        out->SetUINT32(MF_MT_MPEG2_PROFILE,eAVEncH264VProfile_High);
        out->SetUINT32(MF_MT_VIDEO_PRIMARIES,MFVideoPrimaries_BT709);out->SetUINT32(MF_MT_TRANSFER_FUNCTION,MFVideoTransFunc_709);
        out->SetUINT32(MF_MT_YUV_MATRIX,MFVideoTransferMatrix_BT709);out->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE,MFNominalRange_16_235);
        MFSetAttributeSize(out.Get(),MF_MT_FRAME_SIZE,w,h);MFSetAttributeRatio(out.Get(),MF_MT_FRAME_RATE,60,1);
        MFSetAttributeRatio(out.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1);
        if (FAILED(hr=writer->AddStream(out.Get(),&video))) return failed("The video track was refused",hr);
        // The writer converts the colors of the desktop itself.
        in->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);in->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_RGB32);
        in->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);in->SetUINT32(MF_MT_DEFAULT_STRIDE,w*4);
        MFSetAttributeSize(in.Get(),MF_MT_FRAME_SIZE,w,h);MFSetAttributeRatio(in.Get(),MF_MT_FRAME_RATE,60,1);
        MFSetAttributeRatio(in.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1);
        ComPtr<IMFAttributes> encoder;
        if (SUCCEEDED(MFCreateAttributes(&encoder,3))) {
            encoder->SetUINT32(CODECAPI_AVEncCommonRateControlMode,eAVEncCommonRateControlMode_UnconstrainedVBR);
            encoder->SetUINT32(CODECAPI_AVEncCommonMeanBitRate,rate);
            encoder->SetUINT32(CODECAPI_AVEncMPVGOPSize,600);
        }
        if (FAILED(hr=writer->SetInputMediaType(video,in.Get(),encoder.Get())) && FAILED(hr=writer->SetInputMediaType(video,in.Get(),nullptr)))
            return failed("No encoder takes the pictures",hr);
        if (plan.sound) {
            ComPtr<IMFMediaType> aac,pcm;
            if (FAILED(hr=MFCreateMediaType(&aac)) || FAILED(hr=MFCreateMediaType(&pcm))) return failed("No media type",hr);
            for (auto *type:{aac.Get(),pcm.Get()}) {
                type->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio);type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,16);
                type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,48000);type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,2);
            }
            aac->SetGUID(MF_MT_SUBTYPE,MFAudioFormat_AAC);aac->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,24000);
            pcm->SetGUID(MF_MT_SUBTYPE,MFAudioFormat_PCM);pcm->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT,4);pcm->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,192000);
            if (FAILED(hr=writer->AddStream(aac.Get(),&audio)) || FAILED(hr=writer->SetInputMediaType(audio,pcm.Get(),nullptr))) return failed("The sound track was refused",hr);
        }
        if (FAILED(hr=writer->BeginWriting())) return failed("The file could not be started",hr);
        return true;
    }
    bool send(DWORD track,IMFMediaBuffer *buffer,LONGLONG at,LONGLONG length) {
        ComPtr<IMFSample> sample;
        HRESULT hr=MFCreateSample(&sample);
        if (SUCCEEDED(hr)) hr=sample->AddBuffer(buffer);
        if (SUCCEEDED(hr)) hr=sample->SetSampleTime(at);
        if (SUCCEEDED(hr)) hr=sample->SetSampleDuration(length);
        if (SUCCEEDED(hr)) hr=writer->WriteSample(track,sample.Get());
        return SUCCEEDED(hr) || failed(track==video?"A picture was refused":"Sound was refused",hr);
    }
    // Whether so many pictures wait for the encoder that one more only takes
    // memory, which is 33 MB at 4K. Some encoders always keep a few inside, up
    // to `kept`. One a second goes there in any case, should it wait for that.
    bool behind(LONGLONG at) {
        MF_SINK_WRITER_STATISTICS now{};
        now.cb=sizeof(now);
        if (lastAt<0 || at-lastAt>=10000000 || FAILED(writer->GetStatistics(video,&now))) return false;
        const auto done=qMax(now.qwNumSamplesEncoded,now.qwNumSamplesProcessed);
        const auto inside=LONGLONG(now.qwNumSamplesReceived)-LONGLONG(done);
        if (done) kept=qBound<LONGLONG>(0,inside,kept);
        return inside>kept+4;
    }
    bool show(qint64 us,bool surely=false) {
        const LONGLONG at=qMax<LONGLONG>(us*10,lastAt+10000);
        // This one is left out. It is in `last`, and shown again soon if nothing newer comes.
        if (!surely && behind(at)) return true;
        if (!send(video,last.Get(),at,166667)) return false;
        lastAt=at;empty=false;
        return true;
    }
public:
    ~SystemFile() override {
        writer.Reset();last.Reset();
        if (system) {MFShutdown();CoUninitialize();}
    }
    bool start(const Plan &wanted) override {
        plan=wanted;coding=plan.sound?"H.264 and AAC":"H.264";maker="Media Foundation";
        // Nothing of it may be called then. See systemKnown().
        if (!systemKnown()) {problem="Media Foundation is not there";return false;}
        if (!system) {
            CoInitializeEx(nullptr,COINIT_MULTITHREADED);
            const HRESULT hr=MFStartup(MF_VERSION,MFSTARTUP_LITE);
            if (FAILED(hr)) {CoUninitialize();return failed("Media Foundation did not start",hr);}
            system=true;
        }
        for (const bool hardware:{true,false}) {
            if (hardware && plan.given("card")) continue;
            if (open(hardware)) {card=hardware;return true;}
            writer.Reset();
        }
        return false;
    }
    bool picture(const QImage &image,qint64 us) override {
        if (image.isNull()) return !last || show(us);
        // The encoder may still read the last one, so each picture has memory of its own.
        ComPtr<IMFMediaBuffer> next;
        const DWORD line=DWORD(plan.size.width())*4,bytes=line*DWORD(plan.size.height());
        BYTE *to=nullptr;
        HRESULT hr=MFCreateMemoryBuffer(bytes,&next);
        if (FAILED(hr) || FAILED(hr=next->Lock(&to,nullptr,nullptr))) return failed("There is no memory for a picture",hr);
        const int rows=qMin(image.height(),plan.size.height());
        const auto width=size_t(qMin(image.width(),plan.size.width()))*4;
        for (int y=0;y<rows;++y) memcpy(to+size_t(y)*line,image.constScanLine(y),width);
        next->Unlock();next->SetCurrentLength(bytes);
        last=next;
        return show(us);
    }
    bool sound(const QByteArray &samples) override {
        const LONGLONG count=samples.size()/4;
        if (!plan.sound || !count) return true;
        // More than ever comes at once, and more than the size of a buffer can say.
        if (samples.size()>1<<30) {problem="Too much sound came at once";return false;}
        ComPtr<IMFMediaBuffer> buffer;
        BYTE *to=nullptr;
        HRESULT hr=MFCreateMemoryBuffer(DWORD(samples.size()),&buffer);
        if (FAILED(hr) || FAILED(hr=buffer->Lock(&to,nullptr,nullptr))) return failed("There is no memory for sound",hr);
        memcpy(to,samples.constData(),size_t(samples.size()));
        buffer->Unlock();buffer->SetCurrentLength(DWORD(samples.size()));
        const LONGLONG at=heard*10000000/48000;
        heard+=count;
        return send(audio,buffer.Get(),at,heard*10000000/48000-at);
    }
    bool finish(qint64 us) override {
        if (lastAt<0) {problem="It has no picture.";return false;}
        // The last picture once more, so that the video is as long as the recording.
        const bool shown=us*10-166667<=lastAt || show(us-16667,true);
        const HRESULT hr=writer->Finalize();
        writer.Reset();
        if (FAILED(hr)) return failed("The file could not be completed",hr);
        return shown;
    }
};
}
std::unique_ptr<MovieFile> systemFile() {return std::make_unique<SystemFile>();}
// Editions of Windows without media features lack it, and so does Windows
// Server until someone adds it. The program starts there all the same, because
// it loads these only with their first use (/DELAYLOAD in CMakeLists.txt).
bool systemKnown() {
    static const bool there=LoadLibraryExW(L"mfplat.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32) &&
                            LoadLibraryExW(L"mfreadwrite.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    return there;
}
}
