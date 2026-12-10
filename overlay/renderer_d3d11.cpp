#include "renderer_d3d11.h"

#include <dxgi1_2.h>

#include <imgui.h>
#include <imgui_impl_dx11.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "png_writer.h"

namespace vrcr::overlay {

using Microsoft::WRL::ComPtr;

namespace {

std::string HrText(const char* what, HRESULT hr)
{
    char buf[160];
    std::snprintf(buf, sizeof(buf), "%s failed (HRESULT 0x%08lX)", what, static_cast<unsigned long>(hr));
    return buf;
}

std::string Narrow(const wchar_t* w)
{
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1)
        return {};
    std::string s(static_cast<std::size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

} // namespace

bool Renderer::CreateDevice(int adapterIndex, std::string* error)
{
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                        D3D_FEATURE_LEVEL_10_0};
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = E_FAIL;

    if (adapterIndex >= 0) {
        ComPtr<IDXGIFactory1> factory;
        ComPtr<IDXGIAdapter1> adapter;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->EnumAdapters1(static_cast<UINT>(adapterIndex), &adapter))) {
            hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels,
                                   static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &device_, nullptr,
                                   &context_);
            if (SUCCEEDED(hr)) {
                DXGI_ADAPTER_DESC1 desc{};
                adapter->GetDesc1(&desc);
                adapterName_ = Narrow(desc.Description) + " (adapter " + std::to_string(adapterIndex) + ")";
                return true;
            }
        }
        adapterName_ = "requested adapter " + std::to_string(adapterIndex) + " unusable; ";
    }

    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                           static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &device_, nullptr, &context_);
    if (SUCCEEDED(hr)) {
        adapterName_ += "default hardware adapter";
        ComPtr<IDXGIDevice> dxgiDevice;
        ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(device_.As(&dxgiDevice)) && SUCCEEDED(dxgiDevice->GetAdapter(&adapter))) {
            DXGI_ADAPTER_DESC desc{};
            adapter->GetDesc(&desc);
            adapterName_ += " (" + Narrow(desc.Description) + ")";
        }
        return true;
    }
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, static_cast<UINT>(std::size(levels)),
                           D3D11_SDK_VERSION, &device_, nullptr, &context_);
    if (SUCCEEDED(hr)) {
        adapterName_ += "WARP (software)";
        return true;
    }
    if (error)
        *error = HrText("D3D11CreateDevice", hr);
    return false;
}

bool Renderer::Init(int adapterIndex, int width, int height, std::string* error)
{
    Shutdown();
    width_ = width;
    height_ = height;
    if (!CreateDevice(adapterIndex, error))
        return false;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(width);
    td.Height = static_cast<UINT>(height);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = device_->CreateTexture2D(&td, nullptr, &texture_);
    if (FAILED(hr)) {
        if (error)
            *error = HrText("CreateTexture2D", hr);
        return false;
    }
    hr = device_->CreateRenderTargetView(texture_.Get(), nullptr, &rtv_);
    if (FAILED(hr)) {
        if (error)
            *error = HrText("CreateRenderTargetView", hr);
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // no imgui.ini next to the exe
    io.LogFilename = nullptr;
    io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    // The laser pointer has no hover-without-click jitter filter: make clicks
    // count even if the dot moved a little between down and up.
    io.MouseDragThreshold = 40.0f;
    if (!ImGui_ImplDX11_Init(device_.Get(), context_.Get())) {
        if (error)
            *error = "ImGui_ImplDX11_Init failed";
        ImGui::DestroyContext();
        return false;
    }
    imgui_ = true;
    return true;
}

void Renderer::Shutdown()
{
    if (imgui_) {
        ImGui_ImplDX11_Shutdown();
        ImGui::DestroyContext();
        imgui_ = false;
    }
    staging_.Reset();
    rtv_.Reset();
    texture_.Reset();
    if (context_) {
        context_->ClearState();
        context_->Flush();
    }
    context_.Reset();
    device_.Reset();
}

void Renderer::BeginFrame(float dt)
{
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(width_), static_cast<float>(height_));
    io.DeltaTime = std::clamp(dt, 1e-4f, 1.0f);
    ImGui_ImplDX11_NewFrame();
    ImGui::NewFrame();
}

void Renderer::EndFrame(const float clearRgba[4])
{
    ImGui::Render();
    ID3D11RenderTargetView* rtv = rtv_.Get();
    context_->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
    context_->RSSetViewports(1, &vp);
    context_->ClearRenderTargetView(rtv, clearRgba);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->Flush();
}

void Renderer::RenderTestPattern()
{
    // Uploaded from the CPU (ClearRenderTargetView can't clear a sub-rectangle).
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width_) * height_);
    for (int y = 0; y < height_; ++y) {
        for (int x = 0; x < width_; ++x) {
            const bool right = x >= width_ / 2;
            const bool bottom = y >= height_ / 2;
            std::uint32_t c; // R8G8B8A8 little endian: 0xAABBGGRR
            if (!bottom)
                c = right ? 0xFF00FF00u : 0xFF0000FFu; // green : red
            else
                c = right ? 0xFFFFFFFFu : 0xFFFF0000u; // white : blue
            pixels[static_cast<std::size_t>(y) * width_ + x] = c;
        }
    }
    context_->UpdateSubresource(texture_.Get(), 0, nullptr, pixels.data(), static_cast<UINT>(width_ * 4), 0);
    context_->Flush();
}

bool Renderer::SavePng(const std::filesystem::path& path, std::string* error)
{
    if (!staging_) {
        D3D11_TEXTURE2D_DESC td{};
        texture_->GetDesc(&td);
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        td.MiscFlags = 0;
        const HRESULT hr = device_->CreateTexture2D(&td, nullptr, &staging_);
        if (FAILED(hr)) {
            if (error)
                *error = HrText("CreateTexture2D(staging)", hr);
            return false;
        }
    }
    context_->CopyResource(staging_.Get(), texture_.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    const HRESULT hr = context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr)) {
        if (error)
            *error = HrText("Map(staging)", hr);
        return false;
    }
    const bool ok = WritePngRgba(path, static_cast<const std::uint8_t*>(m.pData), static_cast<unsigned>(width_),
                                 static_cast<unsigned>(height_), m.RowPitch, error);
    context_->Unmap(staging_.Get(), 0);
    return ok;
}

} // namespace vrcr::overlay
