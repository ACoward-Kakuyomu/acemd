// The DXGI device/adapter/factory setup follows acesms (see docs/REUSE.md).
#include "presenter.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace acemd::win32 {
namespace {

constexpr unsigned noticeInset = 8;
constexpr unsigned noticePadding = 6;
constexpr unsigned noticeHeight = 24;
constexpr unsigned noticeMaxWidth = 640;
constexpr unsigned fpsPadding = 4;
constexpr unsigned fpsAdvance = 12;
constexpr unsigned fpsHeight = 2 * fpsPadding + 14;
// acesms FPS bitmap font (MIT, see docs/REUSE.md).
constexpr std::string_view fpsCharacters = "0123456789.FPS ";
constexpr std::uint8_t fpsGlyphs[][7]{
    {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14}, {14,17,1,2,4,8,31},
    {30,1,1,14,1,1,30}, {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
    {14,16,16,30,17,17,14}, {31,1,2,4,8,8,8}, {14,17,17,14,17,17,14},
    {14,17,17,15,1,1,14}, {0,0,0,0,0,0,4},
    {31,16,16,30,16,16,16}, {30,17,17,30,16,16,16}, {15,16,16,14,1,1,30},
    {},
};

void check(HRESULT result, const char* operation)
{
    if (FAILED(result)) {
        std::ostringstream message;
        message << operation << " failed (HRESULT 0x" << std::hex << static_cast<unsigned long>(result) << ')';
        throw std::runtime_error(message.str());
    }
}

// Rasterize only the active rectangle. Quantize X to the 320-column grid
// before interpolating H32 so every copy of an enlarged column is identical.
constexpr char displayShader[] = R"(
Texture2D<float4> source : register(t0);
cbuffer Display : register(b0) {
    uint2 origin;
    uint2 area;
    uint2 sourceSize;
    uint displayWidth;
};

float4 vertex(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}

float4 pixel(float4 position : SV_Position) : SV_Target
{
    uint2 output = uint2(position.xy) - origin;
    int x = output.x * displayWidth / area.x;
    int y = (2 * output.y + 1) * sourceSize.y / (2 * area.y);
    if (sourceSize.x == displayWidth)
        return source.Load(int3(x, y, 0));

    float sourceX = clamp((x + 0.5) * sourceSize.x / displayWidth - 0.5, 0.0, sourceSize.x - 1.0);
    int left = int(sourceX);
    int right = min(left + 1, int(sourceSize.x) - 1);
    return lerp(source.Load(int3(left, y, 0)), source.Load(int3(right, y, 0)), frac(sourceX));
}
)";

struct DisplayConstants {
    unsigned x, y, width, height;
    unsigned sourceWidth, sourceHeight, columns = displayWidth, padding{};
};

Microsoft::WRL::ComPtr<ID3DBlob> compileDisplayShader(const char* entry, const char* profile)
{
    Microsoft::WRL::ComPtr<ID3DBlob> shader, errors;
    const auto result = D3DCompile(displayShader, sizeof(displayShader) - 1, "acemd display",
        nullptr, nullptr, entry, profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &errors);
    if (FAILED(result) && errors)
        throw std::runtime_error(static_cast<const char*>(errors->GetBufferPointer()));
    check(result, "Compile display shader");
    return shader;
}

bool matchesDisplay(const D3D11_MAPPED_SUBRESOURCE& mapping, unsigned width, unsigned height,
    const DisplayConstants& view, std::span<const std::uint32_t> pixels)
{
    const auto* data = static_cast<const unsigned char*>(mapping.pData);
    for (unsigned y = 0; y < height; ++y) {
        const auto* row = reinterpret_cast<const std::uint32_t*>(data + mapping.RowPitch * y);
        for (unsigned x = 0; x < width; ++x) {
            if (x < view.x || x >= view.x + view.width || y < view.y || y >= view.y + view.height) {
                if (row[x] != 0xff000000)
                    return false;
                continue;
            }
            const auto column = (x - view.x) * displayWidth / view.width;
            const auto sourceY = ((y - view.y) * 2 + 1) * view.sourceHeight / (view.height * 2);
            const auto sourceRow = pixels.subspan(sourceY * view.sourceWidth, view.sourceWidth);
            if (view.sourceWidth == displayWidth) {
                if (row[x] != sourceRow[column])
                    return false;
                continue;
            }
            const auto sourceX = std::clamp((column + 0.5) * view.sourceWidth / displayWidth - 0.5,
                0.0, view.sourceWidth - 1.0);
            const auto left = static_cast<unsigned>(sourceX);
            const auto right = std::min(left + 1, view.sourceWidth - 1);
            for (unsigned shift = 0; shift < 32; shift += 8) {
                const auto expected = std::lerp(double((sourceRow[left] >> shift) & 255),
                    double((sourceRow[right] >> shift) & 255), sourceX - left);
                if (std::abs(double((row[x] >> shift) & 255) - expected) > 0.51)
                    return false;
            }
        }
    }
    return true;
}

} // namespace

Presenter::Presenter(HWND window) : window_(window)
{
    constexpr D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    auto result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1,
        D3D11_SDK_VERSION, &device_, nullptr, &context_);
    if (FAILED(result)) {
        result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &level, 1,
            D3D11_SDK_VERSION, &device_, nullptr, &context_);
    }
    check(result, "Create D3D11 device");

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    check(device_.As(&dxgi), "Query DXGI device");
    check(dxgi->GetAdapter(&adapter), "Get DXGI adapter");
    check(adapter->GetParent(IID_PPV_ARGS(&factory)), "Get DXGI factory");

    DXGI_SWAP_CHAIN_DESC1 description{};
    description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.BufferCount = 2;
    description.Scaling = DXGI_SCALING_NONE;
    description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    check(factory->CreateSwapChainForHwnd(device_.Get(), window, &description, nullptr, nullptr, &chain_),
        "Create window swap chain");
    check(factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER), "Disable DXGI fullscreen shortcut");

    const auto vertex = compileDisplayShader("vertex", "vs_5_0");
    check(device_->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, &vertexShader_),
        "Create display vertex shader");
    const auto pixel = compileDisplayShader("pixel", "ps_5_0");
    check(device_->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, &pixelShader_),
        "Create display pixel shader");
    D3D11_BUFFER_DESC constants{};
    constants.ByteWidth = sizeof(DisplayConstants);
    constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    check(device_->CreateBuffer(&constants, nullptr, &constants_), "Create display constant buffer");
}

void Presenter::updateNotice(std::wstring_view text, unsigned availableWidth)
{
    if (text == noticeText_ && availableWidth == noticeAvailableWidth_)
        return;
    struct Surface {
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP bitmap{};
        ~Surface()
        {
            if (dc)
                DeleteDC(dc);
            if (bitmap)
                DeleteObject(bitmap);
        }
    } surface;
    if (!surface.dc)
        throw std::runtime_error("Could not create the state notice surface");
    SelectObject(surface.dc, GetStockObject(DEFAULT_GUI_FONT));
    constexpr UINT textFlags = DT_NOPREFIX | DT_SINGLELINE;
    RECT bounds{};
    DrawTextW(surface.dc, text.data(), static_cast<int>(text.size()), &bounds, textFlags | DT_CALCRECT);
    noticeWidth_ = std::min(availableWidth, static_cast<unsigned>(bounds.right) + 2 * noticePadding);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = noticeWidth_;
    info.bmiHeader.biHeight = -static_cast<LONG>(noticeHeight);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* data{};
    surface.bitmap = CreateDIBSection(surface.dc, &info, DIB_RGB_COLORS, &data, nullptr, 0);
    if (!surface.bitmap)
        throw std::runtime_error("Could not create the state notice bitmap");
    SelectObject(surface.dc, surface.bitmap);
    const auto pixels = std::span(static_cast<std::uint32_t*>(data), noticeWidth_ * noticeHeight);
    std::ranges::fill(pixels, 0);
    SetBkMode(surface.dc, TRANSPARENT);
    SetTextColor(surface.dc, RGB(255, 255, 255));
    RECT content{noticePadding, 0, static_cast<LONG>(noticeWidth_ - noticePadding), noticeHeight};
    DrawTextW(surface.dc, text.data(), static_cast<int>(text.size()), &content,
        textFlags | DT_VCENTER | DT_END_ELLIPSIS);
    GdiFlush();
    for (auto& pixel : pixels)
        pixel |= 0xff000000;

    uploadOverlay(data, noticeWidth_, noticeHeight, noticeView_.ReleaseAndGetAddressOf());
    noticeText_ = text;
    noticeAvailableWidth_ = availableWidth;
}

void Presenter::updateFps(std::string_view text)
{
    if (text == fpsText_)
        return;
    fpsWidth_ = static_cast<unsigned>(text.size()) * fpsAdvance + 2 * fpsPadding;
    std::vector<std::uint32_t> pixels(fpsWidth_ * fpsHeight, 0xff000000);
    for (unsigned i = 0; i < text.size(); ++i) {
        const auto& glyph = fpsGlyphs[fpsCharacters.find(text[i])];
        for (unsigned y = 0; y < 7; ++y) {
            for (unsigned x = 0; x < 5; ++x) {
                if (!(glyph[y] & (16 >> x)))
                    continue;
                const auto offset = (fpsPadding + 2 * y) * fpsWidth_ + fpsPadding + i * fpsAdvance + 2 * x;
                std::fill_n(pixels.data() + offset, 2, 0xffffffff);
                std::fill_n(pixels.data() + offset + fpsWidth_, 2, 0xffffffff);
            }
        }
    }
    uploadOverlay(pixels.data(), fpsWidth_, fpsHeight, fpsView_.ReleaseAndGetAddressOf());
    fpsText_ = text;
}

void Presenter::uploadOverlay(const void* data, unsigned width, unsigned height, ID3D11ShaderResourceView** view)
{
    D3D11_TEXTURE2D_DESC description{};
    description.Width = width;
    description.Height = height;
    description.MipLevels = description.ArraySize = description.SampleDesc.Count = 1;
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.Usage = D3D11_USAGE_IMMUTABLE;
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA initial{data, width * 4, 0};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    check(device_->CreateTexture2D(&description, &initial, &texture), "Create overlay texture");
    check(device_->CreateShaderResourceView(texture.Get(), nullptr, view), "Create overlay texture view");
}

bool Presenter::present(const VideoFrame& frame, bool verifyUpload, std::wstring_view notice,
    std::string_view fps, bool fastForward, bool squarePixels)
{
    RECT client{};
    if (!GetClientRect(window_, &client) || client.right <= 0 || client.bottom <= 0)
        return false;
    const auto width = static_cast<unsigned>(client.right);
    const auto height = static_cast<unsigned>(client.bottom);
    if (width != width_ || height != height_) {
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        target_.Reset();
        check(chain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0), "Resize display buffers");
        Microsoft::WRL::ComPtr<ID3D11Texture2D> back;
        check(chain_->GetBuffer(0, IID_PPV_ARGS(&back)), "Get back buffer");
        check(device_->CreateRenderTargetView(back.Get(), nullptr, &target_), "Create display target");
        width_ = width;
        height_ = height;
    }
    if (frame.width != sourceWidth_ || frame.height != sourceHeight_) {
        D3D11_TEXTURE2D_DESC description{};
        description.Width = frame.width;
        description.Height = frame.height;
        description.MipLevels = description.ArraySize = description.SampleDesc.Count = 1;
        description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        check(device_->CreateTexture2D(&description, nullptr, source_.ReleaseAndGetAddressOf()),
            "Create video texture");
        check(device_->CreateShaderResourceView(source_.Get(), nullptr, sourceView_.ReleaseAndGetAddressOf()),
            "Create video texture view");
        sourceWidth_ = frame.width;
        sourceHeight_ = frame.height;
    }

    const auto pixels = deinterlacer_.pixels(frame);
    const auto rowBytes = static_cast<UINT>(sourceWidth_ * sizeof(pixels.front()));
    context_->UpdateSubresource(source_.Get(), 0, nullptr, pixels.data(), rowBytes, 0);

    const auto scale = std::min(width / displayWidth, height / displayHeight);
    // A display smaller than 320x240 still gets a centered 4:3 image.
    const auto aspectUnits = std::min(width / 4, height / 3);
    const auto canvasWidth = scale ? scale * displayWidth : 4 * aspectUnits;
    const auto canvasHeight = scale ? scale * displayHeight : 3 * aspectUnits;
    const auto activeLines = frame.height > displayHeight ? frame.height / 2 : frame.height;
    const auto activeHeight = canvasHeight * activeLines / displayHeight;
    const auto columns = squarePixels ? frame.width : displayWidth;
    const auto activeWidth = canvasWidth * columns / displayWidth;
    const DisplayConstants view{(width - activeWidth) / 2, (height - activeHeight) / 2,
        activeWidth, activeHeight, frame.width, frame.height, columns};

    constexpr float black[]{0, 0, 0, 1};
    context_->ClearRenderTargetView(target_.Get(), black);
    const auto draw = [&](const DisplayConstants& area, ID3D11ShaderResourceView* texture) {
        const D3D11_VIEWPORT viewport{float(area.x), float(area.y), float(area.width), float(area.height), 0, 1};
        context_->OMSetRenderTargets(1, target_.GetAddressOf(), nullptr);
        context_->RSSetViewports(1, &viewport);
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context_->VSSetShader(vertexShader_.Get(), nullptr, 0);
        context_->PSSetShader(pixelShader_.Get(), nullptr, 0);
        context_->PSSetShaderResources(0, 1, &texture);
        context_->UpdateSubresource(constants_.Get(), 0, nullptr, &area, 0, 0);
        context_->PSSetConstantBuffers(0, 1, constants_.GetAddressOf());
        context_->Draw(3, 0);
    };
    if (view.width && view.height)
        draw(view, sourceView_.Get());

    if (verifyUpload) {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> back;
        check(chain_->GetBuffer(0, IID_PPV_ARGS(&back)), "Get diagnostic back buffer");
        D3D11_TEXTURE2D_DESC description{};
        back->GetDesc(&description);
        description.BindFlags = 0;
        description.Usage = D3D11_USAGE_STAGING;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> readback;
        check(device_->CreateTexture2D(&description, nullptr, &readback), "Create readback texture");
        context_->CopyResource(readback.Get(), back.Get());
        D3D11_MAPPED_SUBRESOURCE mapping{};
        check(context_->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapping), "Read back diagnostic frame");
        const bool matches = matchesDisplay(mapping, width, height, view, pixels);
        context_->Unmap(readback.Get(), 0);
        if (!matches)
            throw std::runtime_error("D3D11 diagnostic frame readback did not match");
    }
    if (!fps.empty())
        updateFps(fps);
    const auto y = view.y + noticeInset;
    const bool drawFps = !fps.empty() && view.width >= fpsWidth_ + 2 * noticeInset
        && view.height >= fpsHeight + 2 * noticeInset;
    if (drawFps) {
        draw({view.x + view.width - fpsWidth_ - noticeInset, y, fpsWidth_, fpsHeight,
            fpsWidth_, fpsHeight, fpsWidth_}, fpsView_.Get());
    }
    const auto reserved = 2 * noticeInset + (drawFps ? fpsWidth_ + noticeInset : 0);
    if (!notice.empty() && view.width > reserved + 2 * noticePadding && view.height >= noticeHeight + 2 * noticeInset) {
        updateNotice(notice, std::min(noticeMaxWidth, view.width - reserved));
        draw({view.x + noticeInset, y, noticeWidth_, noticeHeight,
            noticeWidth_, noticeHeight, noticeWidth_}, noticeView_.Get());
    }

    const auto result = chain_->Present(fastForward ? 0 : 1, fastForward ? DXGI_PRESENT_DO_NOT_WAIT : 0);
    if (fastForward && result == DXGI_ERROR_WAS_STILL_DRAWING)
        return false;
    check(result, "Present diagnostic frame");
    return result == S_OK;
}

} // namespace acemd::win32
