#pragma once

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <string>
#include <string_view>

#include "deinterlace.h"

namespace acemd::win32 {

inline constexpr unsigned displayWidth = VideoFrame::maxWidth;
inline constexpr unsigned displayHeight = VideoFrame::maxFieldHeight;

class Presenter {
public:
    explicit Presenter(HWND window);
    bool present(const VideoFrame& frame, bool verifyUpload, std::wstring_view notice = {},
        std::string_view fps = {}, bool fastForward = false, bool squarePixels = false);

private:
    void updateNotice(std::wstring_view text, unsigned availableWidth);
    void updateFps(std::string_view text);
    void uploadOverlay(const void* data, unsigned width, unsigned height, ID3D11ShaderResourceView** view);

    HWND window_;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> chain_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> source_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sourceView_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vertexShader_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> pixelShader_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> noticeView_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> fpsView_;
    std::wstring noticeText_;
    std::string fpsText_;
    unsigned noticeAvailableWidth_{}, noticeWidth_{}, fpsWidth_{};
    Deinterlacer deinterlacer_;
    unsigned width_{}, height_{};
    unsigned sourceWidth_{}, sourceHeight_{};
};

} // namespace acemd::win32
