#include <windows.h>
#include <appmodel.h>
#include <string_view>
#include <d3d11.h>
#include <dwmapi.h>
#include <wincodec.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace winrt;
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace std::chrono;
using DxgiAccess = ::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess;
constexpr std::wstring_view stable_family = L"Microsoft.MinecraftUWP_8wekyb3d8bbwe";

constexpr bool stable_identity(std::wstring_view family, std::wstring_view basename, DWORD ms, DWORD ls) {
    return family == stable_family && basename == L"Minecraft.Windows.exe"
        && ms == MAKELONG(26, 1) && ls == MAKELONG(1, 71);
}

static_assert(stable_identity(stable_family, L"Minecraft.Windows.exe", MAKELONG(26, 1), MAKELONG(1, 71)));
static_assert(!stable_identity(L"Microsoft.MinecraftWindowsBeta_8wekyb3d8bbwe", L"Minecraft.Windows.exe", MAKELONG(26, 1), MAKELONG(1, 71)));
static_assert(!stable_identity(L"Microsoft.MinecraftUWP_otherpublisher", L"Minecraft.Windows.exe", MAKELONG(26, 1), MAKELONG(1, 71)));
static_assert(!stable_identity(L"", L"Minecraft.Windows.exe", MAKELONG(26, 1), MAKELONG(1, 71)));
static_assert(!stable_identity(stable_family, L"Minecraft.Windows.exe.bak", MAKELONG(26, 1), MAKELONG(1, 71)));
static_assert(!stable_identity(stable_family, L"Minecraft.Windows.exe", MAKELONG(26, 1), MAKELONG(3, 70)));

bool exact_build(const wchar_t* path, std::wstring_view family) {
    DWORD unused{};
    std::vector<BYTE> version(GetFileVersionInfoSizeW(path, &unused));
    if (version.empty() || !GetFileVersionInfoW(path, 0, DWORD(version.size()), version.data())) return false;
    void* value{};
    UINT size{};
    if (!VerQueryValueW(version.data(), L"\\", &value, &size) || size < sizeof(VS_FIXEDFILEINFO)) return false;
    auto& v = *static_cast<VS_FIXEDFILEINFO*>(value);
    return v.dwSignature == 0xfeef04bd && stable_identity(family, std::filesystem::path(path).filename().native(), v.dwFileVersionMS, v.dwFileVersionLS);
}

bool visible(HWND window) {
    DWORD cloaked{};
    return IsWindowVisible(window) && !IsIconic(window)
        && SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && !cloaked;
}

bool stable_window(HWND window) {
    if (!visible(window)) return false;
    DWORD pid{};
    GetWindowThreadProcessId(window, &pid);
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t path[1024]{};
    DWORD length = ARRAYSIZE(path);
    wchar_t family[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1]{};
    UINT32 family_length = ARRAYSIZE(family);
    const bool identified = GetPackageFamilyName(process, &family_length, family) == ERROR_SUCCESS
        && QueryFullProcessImageNameW(process, 0, path, &length);
    CloseHandle(process);
    return identified && exact_build(path, family);
}

HWND find_stable() {
    struct Match { HWND window{}; unsigned count{}; } match;
    if (!EnumWindows([](HWND hwnd, LPARAM data) -> BOOL {
        auto& match = *reinterpret_cast<Match*>(data);
        if (stable_window(hwnd)) { match.window = hwnd; ++match.count; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&match))) throw std::runtime_error("window enumeration failed");
    if (match.count != 1) throw std::runtime_error("expected one visible stable 1.26.71.1 game window");
    if (match.window != GetForegroundWindow()) throw std::runtime_error("the stable game window is not foreground");
    return match.window;
}

void pump() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
}

LRESULT CALLBACK test_proc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    if (msg != WM_PAINT) return DefWindowProcW(hwnd, msg, w, l);
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(hwnd, &paint);
    RECT rect{};
    GetClientRect(hwnd, &rect);
    HBRUSH brush = CreateSolidBrush(RGB(32, 176, 88));
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
    EndPaint(hwnd, &paint);
    return 0;
}

HWND test_window() {
    WNDCLASSW cls{};
    cls.lpfnWndProc = test_proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"BedrockWgcSelfTest";
    if (!RegisterClassW(&cls)) throw std::runtime_error("test class registration failed");
    HWND window = CreateWindowExW(0, cls.lpszClassName, L"WGC test pattern",
        WS_POPUP | WS_VISIBLE, 80, 80, 320, 200, nullptr, nullptr, cls.hInstance, nullptr);
    if (!window) throw std::runtime_error("test window creation failed");
    UpdateWindow(window);
    return window;
}

void capture(HWND window, bool self_test, const wchar_t* output, milliseconds timeout) {
    if (!GraphicsCaptureSession::IsSupported()) throw std::runtime_error("WGC is unavailable");
    com_ptr<ID3D11Device> device;
    com_ptr<ID3D11DeviceContext> context;
    check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
        device.put(), nullptr, context.put()));
    com_ptr<::IInspectable> inspectable;
    check_hresult(CreateDirect3D11DeviceFromDXGIDevice(device.as<IDXGIDevice>().get(), inspectable.put()));
    auto factory = get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    GraphicsCaptureItem item{nullptr};
    if (!self_test && (window != GetForegroundWindow() || !stable_window(window))) throw std::runtime_error("game window changed");
    check_hresult(factory->CreateForWindow(window, guid_of<GraphicsCaptureItem>(), put_abi(item)));
    auto size = item.Size();
    if (size.Width <= 0 || size.Height <= 0) throw std::runtime_error("empty capture item");
    auto pool = Direct3D11CaptureFramePool::CreateFreeThreaded(
        inspectable.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>(), DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, size);
    auto session = pool.CreateCaptureSession(item);
    session.IsCursorCaptureEnabled(false);
    session.StartCapture();
    auto deadline = steady_clock::now() + timeout;
    Direct3D11CaptureFrame frame{nullptr};
    while (steady_clock::now() < deadline) {
        pump();
        if (!IsWindow(window)) throw std::runtime_error("capture window closed");
        frame = pool.TryGetNextFrame();
        if (frame) break;
        Sleep(10);
    }
    if (!frame) throw std::runtime_error("timed out waiting for WGC frame");

    auto content = frame.ContentSize();
    auto access = frame.Surface().as<DxgiAccess>();
    com_ptr<ID3D11Texture2D> texture;
    check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D), texture.put_void()));
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (content.Width != size.Width || content.Height != size.Height ||
        UINT(content.Width) > desc.Width || UINT(content.Height) > desc.Height)
        throw std::runtime_error("window resized during capture");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    com_ptr<ID3D11Texture2D> staging;
    check_hresult(device->CreateTexture2D(&desc, nullptr, staging.put()));
    context->CopyResource(staging.get(), texture.get());
    context->Flush();
    UINT width = content.Width, height = content.Height, stride = width * 4;
    std::vector<BYTE> pixels(size_t(stride) * height);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    bool mapped_ok = false;
    while (steady_clock::now() < deadline) {
        HRESULT hr = context->Map(staging.get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
        if (hr != DXGI_ERROR_WAS_STILL_DRAWING) {
            check_hresult(hr);
            mapped_ok = true;
            break;
        }
        Sleep(5);
    }
    if (!mapped_ok) throw std::runtime_error("timed out reading WGC frame");
    for (UINT y = 0; y < height; ++y)
        memcpy(pixels.data() + size_t(y) * stride, static_cast<const BYTE*>(mapped.pData) + size_t(y) * mapped.RowPitch, stride);
    context->Unmap(staging.get(), 0);
    frame.Close();
    session.Close();
    pool.Close();
    if (self_test) {
        const BYTE* center = pixels.data() + size_t(height / 2) * stride + (width / 2) * 4;
        if (width != 320 || height != 200 || center[0] != 88 || center[1] != 176 || center[2] != 32)
            throw std::runtime_error("test pattern did not match the captured frame");
    }

    com_ptr<IWICImagingFactory> wic;
    check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        __uuidof(IWICImagingFactory), wic.put_void()));
    com_ptr<IWICStream> stream;
    check_hresult(wic->CreateStream(stream.put()));
    check_hresult(stream->InitializeFromFilename(output, GENERIC_WRITE));
    com_ptr<IWICBitmapEncoder> encoder;
    check_hresult(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put()));
    check_hresult(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
    com_ptr<IWICBitmapFrameEncode> png;
    check_hresult(encoder->CreateNewFrame(png.put(), nullptr));
    check_hresult(png->Initialize(nullptr));
    check_hresult(png->SetSize(width, height));
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    check_hresult(png->SetPixelFormat(&format));
    if (format != GUID_WICPixelFormat32bppBGRA) throw std::runtime_error("unexpected PNG pixel format");
    check_hresult(png->WritePixels(height, stride, UINT(pixels.size()), pixels.data()));
    check_hresult(png->Commit());
    check_hresult(encoder->Commit());
    std::wcout << L"OK " << width << L"x" << height << L" " << output << L"\n";
}

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc != 4 || (wcscmp(argv[1], L"--self-test") && wcscmp(argv[1], L"--stable")))
            throw std::runtime_error("usage: bedrock-wgc --self-test|--stable output.png timeout-ms");
        size_t used{};
        const std::wstring arg = argv[3];
        long timeout = std::stol(arg, &used);
        if (used != arg.size() || timeout < 100 || timeout > 15000)
            throw std::runtime_error("timeout must be 100 through 15000 ms");
        if (std::filesystem::path(argv[2]).extension() != L".png" || std::filesystem::exists(argv[2]))
            throw std::runtime_error("output must be a new .png file");
        const bool self_test = wcscmp(argv[1], L"--self-test") == 0;
        init_apartment();
        capture(self_test ? test_window() : find_stable(), self_test, argv[2], milliseconds(timeout));
        return 0;
    } catch (const hresult_error& e) {
        std::wcerr << L"ERROR HRESULT 0x" << std::hex << unsigned(e.code().value) << L" " << e.message().c_str() << L"\n";
    } catch (const std::exception& e) {
        std::cerr << "ERROR " << e.what() << "\n";
    }
    return 1;
}



