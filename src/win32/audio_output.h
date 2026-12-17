#pragma once

#include "audio.h"

#include <windows.h>
#include <audioclient.h>
#include <wrl/client.h>

namespace acemd::win32 {

class AudioOutput {
public:
    AudioOutput();
    ~AudioOutput();
    AudioOutput(const AudioOutput&) = delete;
    AudioOutput& operator=(const AudioOutput&) = delete;
    void submit(std::span<const PcmFrame> frames);
    void flush();
    bool playedSignal() const;

private:
    Microsoft::WRL::ComPtr<IAudioClient> client_;
    Microsoft::WRL::ComPtr<IAudioRenderClient> render_;
    Microsoft::WRL::ComPtr<IAudioClock> clock_;
    UINT32 capacity_{};
    UINT64 frequency_{};
    std::optional<UINT64> signalPosition_;
    bool started_{};
};

} // namespace acemd::win32
