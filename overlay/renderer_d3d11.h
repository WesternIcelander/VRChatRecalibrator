#pragma once

// Offscreen D3D11 renderer for the dashboard overlay: one RGBA texture that
// Dear ImGui draws into and that is handed to SteamVR (SetOverlayTexture).
// No window and no swap chain. Also used without SteamVR (offline PNG renders).
//
// Owns the ImGui context. Frame: BeginFrame() -> ImGui calls -> EndFrame().

#include <d3d11.h>
#include <wrl/client.h>

#include <filesystem>
#include <string>

namespace vrcr::overlay {

class Renderer {
public:
    Renderer() = default;
    ~Renderer() { Shutdown(); }
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // adapterIndex: DXGI adapter index (IVRSystem::GetDXGIOutputInfo), or -1
    // for the default adapter. Falls back to the default hardware adapter and
    // then to WARP if the requested one can't be used (offline renders).
    bool Init(int adapterIndex, int width, int height, std::string* error);
    void Shutdown();

    int Width() const { return width_; }
    int Height() const { return height_; }
    ID3D11Texture2D* Texture() const { return texture_.Get(); }
    // Description of the adapter actually used, for the log.
    const std::string& AdapterName() const { return adapterName_; }

    // ImGui frame. dt: seconds since the last frame (clamped to > 0).
    void BeginFrame(float dt);
    // Renders the ImGui draw data over a cleared texture and flushes, so the
    // texture is ready for SetOverlayTexture / SavePng.
    void EndFrame(const float clearRgba[4]);

    // Step 11.2 static test image: four solid quadrants, top-left red,
    // top-right green, bottom-left blue, bottom-right white (all opaque).
    void RenderTestPattern();

    // Copies the texture to the CPU and writes it as PNG.
    bool SavePng(const std::filesystem::path& path, std::string* error);

private:
    bool CreateDevice(int adapterIndex, std::string* error);

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;
    std::string adapterName_;
    int width_ = 0;
    int height_ = 0;
    bool imgui_ = false;
};

} // namespace vrcr::overlay
