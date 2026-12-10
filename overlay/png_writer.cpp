#include "png_writer.h"

#include "config.h" // PathText

#include <windows.h>

#include <wincodec.h>
#include <wrl/client.h>

#include <cstdio>
#include <system_error>
#include <vector>

namespace vrcr {

using Microsoft::WRL::ComPtr;

namespace {

void SetError(std::string* error, const char* what, HRESULT hr)
{
    if (error) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "%s failed (HRESULT 0x%08lX)", what, static_cast<unsigned long>(hr));
        *error = buf;
    }
}

} // namespace

bool WritePngRgba(const std::filesystem::path& path, const std::uint8_t* rgba, unsigned width,
                  unsigned height, unsigned strideBytes, std::string* error)
{
    if (!rgba || width == 0 || height == 0 || strideBytes < width * 4) {
        if (error)
            *error = "WritePngRgba: bad image";
        return false;
    }
    // S_FALSE / RPC_E_CHANGED_MODE: COM already initialised on this thread, fine.
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool coInit = SUCCEEDED(coHr);

    bool ok = false;
    const std::filesystem::path tmp = path.wstring() + L".tmp";
    {
        // WIC's PNG encoder takes BGRA; swizzle into a tight buffer.
        std::vector<std::uint8_t> bgra(static_cast<std::size_t>(width) * height * 4);
        for (unsigned y = 0; y < height; ++y) {
            const std::uint8_t* src = rgba + static_cast<std::size_t>(y) * strideBytes;
            std::uint8_t* dst = bgra.data() + static_cast<std::size_t>(y) * width * 4;
            for (unsigned x = 0; x < width; ++x) {
                dst[4 * x + 0] = src[4 * x + 2];
                dst[4 * x + 1] = src[4 * x + 1];
                dst[4 * x + 2] = src[4 * x + 0];
                dst[4 * x + 3] = src[4 * x + 3];
            }
        }

        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapEncoder> encoder;
        ComPtr<IWICBitmapFrameEncode> frame;
        WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
        HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&factory));
        if (FAILED(hr)) {
            SetError(error, "CoCreateInstance(WICImagingFactory)", hr);
        } else if (FAILED(hr = factory->CreateStream(&stream))) {
            SetError(error, "CreateStream", hr);
        } else if (FAILED(hr = stream->InitializeFromFilename(tmp.c_str(), GENERIC_WRITE))) {
            SetError(error, "open output file", hr);
        } else if (FAILED(hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))) {
            SetError(error, "CreateEncoder(PNG)", hr);
        } else if (FAILED(hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
            SetError(error, "encoder Initialize", hr);
        } else if (FAILED(hr = encoder->CreateNewFrame(&frame, nullptr))) {
            SetError(error, "CreateNewFrame", hr);
        } else if (FAILED(hr = frame->Initialize(nullptr))) {
            SetError(error, "frame Initialize", hr);
        } else if (FAILED(hr = frame->SetSize(width, height))) {
            SetError(error, "SetSize", hr);
        } else if (FAILED(hr = frame->SetPixelFormat(&format)) || format != GUID_WICPixelFormat32bppBGRA) {
            SetError(error, "SetPixelFormat(32bppBGRA)", FAILED(hr) ? hr : E_FAIL);
        } else if (FAILED(hr = frame->WritePixels(height, width * 4, static_cast<UINT>(bgra.size()), bgra.data()))) {
            SetError(error, "WritePixels", hr);
        } else if (FAILED(hr = frame->Commit())) {
            SetError(error, "frame Commit", hr);
        } else if (FAILED(hr = encoder->Commit())) {
            SetError(error, "encoder Commit", hr);
        } else {
            ok = true;
        }
    } // releases the stream (closes the file) before the rename

    if (ok) {
        std::error_code ec;
        std::filesystem::rename(tmp, path, ec);
        if (ec) {
            ok = false;
            if (error)
                *error = "rename to " + PathText(path) + " failed: " + ec.message();
        }
    }
    if (!ok) {
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }
    if (coInit)
        CoUninitialize();
    return ok;
}

} // namespace vrcr
