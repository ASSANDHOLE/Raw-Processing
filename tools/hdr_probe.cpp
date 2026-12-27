#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <nlohmann/json.hpp>
#include <cstdint>
#include <iostream>
#include <stdexcept>

using Microsoft::WRL::ComPtr;
using nlohmann::json;
namespace {
void check(HRESULT hr, const char* stage) {
    if (FAILED(hr)) throw std::runtime_error(std::string(stage)+" HRESULT="+std::to_string(static_cast<unsigned long>(hr)));
}
std::string utf8(const wchar_t* value) {
    int size = WideCharToMultiByte(CP_UTF8,0,value,-1,nullptr,0,nullptr,nullptr);
    std::string text(size, '\0');
    WideCharToMultiByte(CP_UTF8,0,value,-1,text.data(),size,nullptr,nullptr);
    text.pop_back(); return text;
}
struct Window {
    HWND handle{};
    ~Window() { if (handle) DestroyWindow(handle); }
};
}
int main() {
    try {
        json result;
        ComPtr<IDXGIFactory2> factory;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)),"Create factory");
        result["outputs"] = json::array();
        for (UINT a=0;;++a) {
            ComPtr<IDXGIAdapter1> adapter;
            auto status = factory->EnumAdapters1(a,&adapter);
            if (status == DXGI_ERROR_NOT_FOUND) break;
            check(status,"Enumerate adapter");
            DXGI_ADAPTER_DESC1 ad{}; check(adapter->GetDesc1(&ad),"Adapter descriptor");
            for (UINT i=0;;++i) {
                ComPtr<IDXGIOutput> output;
                status = adapter->EnumOutputs(i,&output);
                if (status == DXGI_ERROR_NOT_FOUND) break;
                check(status,"Enumerate output");
                ComPtr<IDXGIOutput6> output6;
                if (FAILED(output.As(&output6))) continue;
                DXGI_OUTPUT_DESC1 d{}; check(output6->GetDesc1(&d),"Output descriptor");
                result["outputs"].push_back({{"adapter",utf8(ad.Description)}, {"device",utf8(d.DeviceName)},
                    {"bits_per_color",d.BitsPerColor},{"color_space",static_cast<int>(d.ColorSpace)},
                    {"hdr_pq_active",d.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020},
                    {"min_luminance",d.MinLuminance},{"max_luminance",d.MaxLuminance},
                    {"max_full_frame_luminance",d.MaxFullFrameLuminance}});
            }
        }
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"RawdevHdrProbe";
        if (!RegisterClassW(&wc)) throw std::runtime_error("Register window failed");
        Window window{CreateWindowExW(0,wc.lpszClassName,L"RAW HDR capability probe",WS_OVERLAPPED,
                                     0,0,64,64,nullptr,nullptr,wc.hInstance,nullptr)};
        if (!window.handle) throw std::runtime_error("Create hidden native window failed");
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        D3D_FEATURE_LEVEL level;
        check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr,0,D3D11_SDK_VERSION,&device,&level,&context),"Create hardware D3D11 device");
        result["feature_level"] = static_cast<unsigned>(level);
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width=64; desc.Height=64; desc.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
        desc.SampleDesc.Count=1; desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount=2; desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
        ComPtr<IDXGISwapChain1> swap;
        check(factory->CreateSwapChainForHwnd(device.Get(),window.handle,&desc,nullptr,nullptr,&swap),"Create FP16 HWND swapchain");
        ComPtr<IDXGISwapChain3> swap3; check(swap.As(&swap3),"Swapchain3");
        UINT support{};
        check(swap3->CheckColorSpaceSupport(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709,&support),"scRGB support");
        result["scrgb_present_supported"] = (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) != 0;
        if (!result["scrgb_present_supported"].get<bool>()) throw std::runtime_error("scRGB presentation unsupported");
        check(swap3->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709),"Set scRGB color space");
        ComPtr<ID3D11Texture2D> buffer;
        check(swap->GetBuffer(0,IID_PPV_ARGS(&buffer)),"Get FP16 buffer");
        ComPtr<ID3D11RenderTargetView> view;
        check(device->CreateRenderTargetView(buffer.Get(),nullptr,&view),"Create render target");
        const float color[4] = {4.0f,1.0f,-0.25f,1.0f};
        context->ClearRenderTargetView(view.Get(),color);
        D3D11_TEXTURE2D_DESC read_desc{}; buffer->GetDesc(&read_desc);
        read_desc.Usage=D3D11_USAGE_STAGING; read_desc.BindFlags=0;
        read_desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ; read_desc.MiscFlags=0;
        ComPtr<ID3D11Texture2D> staging;
        check(device->CreateTexture2D(&read_desc,nullptr,&staging),"Create readback texture");
        context->CopyResource(staging.Get(),buffer.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped),"Readback FP16 texture");
        auto p = static_cast<const std::uint16_t*>(mapped.pData);
        // IEEE binary16 bit patterns for 4, 1, -0.25, 1.
        bool preserved = p[0]==0x4400 && p[1]==0x3c00 && p[2]==0xb400 && p[3]==0x3c00;
        result["readback_fp16_bits"] = {p[0],p[1],p[2],p[3]};
        context->Unmap(staging.Get(),0);
        result["signed_and_above_white_preserved"] = preserved;
        if (!preserved) throw std::runtime_error("FP16 render target clamped/changed diagnostic values");
        const auto present = swap->Present(0,0);
        check(present,"Present");
        result["present_hresult"] = static_cast<unsigned long>(present);
        result["scope"] = "Hidden Win32 HWND capability/readback test. Does not validate visible monitor luminance, calibration or Qt integration.";
        std::cout << result.dump(2) << '\n'; return 0;
    } catch (const std::exception& error) {
        std::cerr << json{{"error",error.what()},{"hdr_validated",false}}.dump(2) << '\n'; return 1;
    }
}
