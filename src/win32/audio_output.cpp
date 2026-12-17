// WASAPI endpoint and render-buffer setup follows acesms (see docs/REUSE.md).
#include "audio_output.h"

#include <mmdeviceapi.h>

#include <algorithm>
#include <cstring>
#include <sstream>
#include <stdexcept>

namespace acemd::win32 {
namespace {

void check(HRESULT result, const char* operation)
{
    if (FAILED(result)) {
        std::ostringstream message;
        message << operation << " (HRESULT 0x" << std::hex << static_cast<unsigned long>(result) << ')';
        throw std::runtime_error(message.str());
    }
}

} // namespace

AudioOutput::AudioOutput()
{
    using Microsoft::WRL::ComPtr;
    ComPtr<IMMDeviceEnumerator> enumerator;
    check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
        IID_PPV_ARGS(enumerator.GetAddressOf())), "Could not create the audio device enumerator");
    ComPtr<IMMDevice> endpoint;
    check(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, endpoint.GetAddressOf()),
        "Could not open the default audio endpoint");
    check(endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
        reinterpret_cast<void**>(client_.GetAddressOf())), "Could not activate the audio endpoint");

    static_assert(sizeof(PcmFrame) == 4);
    const WAVEFORMATEX format{WAVE_FORMAT_PCM, 2, Audio::sampleRate,
        Audio::sampleRate * sizeof(PcmFrame), sizeof(PcmFrame), 16, 0};
    constexpr REFERENCE_TIME bufferDuration = 800'000; // 80 ms, in 100 ns units.
    check(client_->Initialize(AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
        bufferDuration, 0, &format, nullptr), "Could not initialize shared WASAPI");
    check(client_->GetBufferSize(&capacity_), "Could not read the WASAPI buffer size");
    check(client_->GetService(IID_PPV_ARGS(render_.GetAddressOf())), "Could not open WASAPI render service");
    check(client_->GetService(IID_PPV_ARGS(clock_.GetAddressOf())), "Could not open WASAPI audio clock");
    check(clock_->GetFrequency(&frequency_), "Could not read the WASAPI clock frequency");

    // Prime a portion of the buffer so that timer jitter does not starve the first callbacks.
    const auto initial = std::min<UINT32>(capacity_ / 2, Audio::sampleRate * 32 / 1000);
    if (initial != 0) {
        BYTE* buffer{};
        check(render_->GetBuffer(initial, &buffer), "Could not prime the WASAPI buffer");
        check(render_->ReleaseBuffer(initial, AUDCLNT_BUFFERFLAGS_SILENT), "Could not submit WASAPI preroll");
    }
}

AudioOutput::~AudioOutput()
{
    if (!started_ || SUCCEEDED(client_->Stop()))
        client_->Reset();
}

void AudioOutput::flush()
{
    if (started_) {
        check(client_->Stop(), "Could not stop WASAPI playback");
        started_ = false;
    }
    check(client_->Reset(), "Could not clear queued WASAPI audio");
    signalPosition_.reset();
}

void AudioOutput::submit(std::span<const PcmFrame> frames)
{
    UINT32 padding{};
    check(client_->GetCurrentPadding(&padding), "Could not read WASAPI buffer padding");
    frames = frames.first(std::min<std::size_t>(frames.size(), capacity_ - padding));
    if (frames.empty())
        return;

    if (!signalPosition_) {
        const auto signal = std::ranges::find_if(frames, [](auto frame) { return frame != PcmFrame{}; });
        if (signal != frames.end()) {
            UINT64 position{};
            check(clock_->GetPosition(&position, nullptr), "Could not read the WASAPI clock position");
            signalPosition_ = position + (padding + (signal - frames.begin()) + 1)
                * frequency_ / Audio::sampleRate;
        }
    }

    BYTE* buffer{};
    const auto count = static_cast<UINT32>(frames.size());
    check(render_->GetBuffer(count, &buffer), "Could not acquire the WASAPI buffer");
    std::memcpy(buffer, frames.data(), frames.size_bytes());
    check(render_->ReleaseBuffer(count, 0), "Could not submit PCM to WASAPI");
    if (!started_) {
        check(client_->Start(), "Could not start WASAPI playback");
        started_ = true;
    }
}

bool AudioOutput::playedSignal() const
{
    if (!signalPosition_)
        return false;
    UINT64 position{};
    check(clock_->GetPosition(&position, nullptr), "Could not read the WASAPI clock position");
    return position >= *signalPosition_ && position != 0;
}

} // namespace acemd::win32
