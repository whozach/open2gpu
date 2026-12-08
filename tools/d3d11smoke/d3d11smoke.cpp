// d3d11smoke: tiny Direct3D 11 test for Open2GPU's DXVK work.
//
// Renders N frames of a fullscreen pixel shader, updates a constant buffer
// every frame with Map(WRITE_DISCARD) (the upload path AFR must broadcast),
// measures GPU time per frame with timestamp queries, and checks the image.
//
// Two modes:
//   offscreen (default)  render into a texture, no window, no swap chain;
//                        read the last frame back and check every pixel.
//   --swapchain          render into a DXGI swap chain on a window and Present
//                        every frame. Windows/Wine: meant to run inside a
//                        headless gamescope, so nothing appears on screen.
//                        Native (built with SDL3, -DSMOKE_SDL3): an SDL3 window,
//                        DXVK_WSI_DRIVER=SDL3; with SDL_VIDEO_DRIVER=offscreen
//                        no window is shown (needs VK_EXT_headless_surface).
//
// Every pixel is RGBA = (x & 255, y & 255, frame & 255, 255), so the image of
// frame f is known in advance; --hash-csv writes the expected FNV-1a hash of
// every frame (all four bytes per pixel, row by row), which the DXVK fork's
// O2G_VERIFY_CSV output can be compared against.
//
// Builds as a Windows exe (mingw / llvm-mingw, run under Wine/Proton with
// DXVK) or as a Linux program against DXVK-native (libdxvk_d3d11/dxgi).
// Shaders are compiled at run time with d3dcompiler_47 on Windows/Wine; the
// native build loads the DXBC blobs written by a Windows run (--dump-dxbc).
//
// SPDX-License-Identifier: MIT

#include <d3d11.h>
#include <dxgi.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#include <d3dcompiler.h>
#elif defined(SMOKE_SDL3)
#include <SDL3/SDL.h>
#endif

namespace {

[[maybe_unused]] const char* kShaderSrc = R"(
cbuffer Frame : register(b0) {
  float4 params; // x = frame index, y = loop count, z = width, w = height
};

float4 vs_main(uint id : SV_VertexID) : SV_Position {
  float2 uv = float2((id << 1) & 2, id & 2);
  return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float4 ps_main(float4 pos : SV_Position) : SV_Target {
  // Expensive but deterministic loop so the GPU is the bottleneck.
  float acc = 0.0;
  float2 p = pos.xy / params.zw;
  int n = (int)params.y;
  [loop] for (int i = 0; i < n; i++) {
    acc += sin(p.x * 12.9898 + p.y * 78.233 + (float)i * 0.001);
  }
  // Every byte is exact and checkable. |acc| <= n, so step() is always 0,
  // but the compiler cannot know that, which keeps the loop alive.
  uint fx = (uint)pos.x, fy = (uint)pos.y, fr = (uint)params.x;
  return float4((fx & 255) / 255.0, (fy & 255) / 255.0, (fr & 255) / 255.0,
                saturate(1.0 - step(1e30, abs(acc))));
}
)";

struct Args {
  int adapter = 0;
  int width = 1280;
  int height = 720;
  int frames = 300;
  int loops = 64;
  int ramp = 0;          // --ramp N: shader cost rises over the first N frames and falls over the last N
  bool listOnly = false;
  bool swapchain = false;
  bool history = false;  // bind last frame's copy as PS t0 (an inter-frame dependency)
  std::string dumpDir;   // write vs.dxbc / ps.dxbc here (needs D3DCompile)
  std::string dxbcDir;   // load vs.dxbc / ps.dxbc from here
  std::string hashCsv;   // expected per-frame hashes
};

void usage() {
  std::printf(
      "usage: d3d11smoke [--list] [--adapter N] [--size WxH] [--frames N]\n"
      "                  [--loops N] [--swapchain] [--history] [--hash-csv FILE]\n"
      "                  [--dump-dxbc DIR] [--dxbc DIR] [--ramp N]\n");
}

bool parseArgs(int argc, char** argv, Args& a) {
  for (int i = 1; i < argc; i++) {
    std::string s = argv[i];
    auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
    const char* v = nullptr;
    if (s == "--list") a.listOnly = true;
    else if (s == "--swapchain") a.swapchain = true;
    else if (s == "--history") a.history = true;
    else if (s == "--adapter" && (v = next())) a.adapter = std::atoi(v);
    else if (s == "--frames" && (v = next())) a.frames = std::atoi(v);
    else if (s == "--loops" && (v = next())) a.loops = std::atoi(v);
    else if (s == "--ramp" && (v = next())) a.ramp = std::atoi(v);
    else if (s == "--size" && (v = next())) {
      if (std::sscanf(v, "%dx%d", &a.width, &a.height) != 2) return false;
    }
    else if (s == "--dump-dxbc" && (v = next())) a.dumpDir = v;
    else if (s == "--dxbc" && (v = next())) a.dxbcDir = v;
    else if (s == "--hash-csv" && (v = next())) a.hashCsv = v;
    else return false;
  }
#if !defined(_WIN32) && !defined(SMOKE_SDL3)
  if (a.swapchain) { std::printf("error: --swapchain needs the Windows build or a native build with SDL3\n"); return false; }
#endif
  return a.width > 0 && a.height > 0 && a.frames > 0 && a.loops >= 0 && a.ramp >= 0 &&
         2 * a.ramp < a.frames;
}

// Loop count of frame f. With --ramp N the GPU load has no sharp edge at the
// start or the end of a run: frames 0..N-1 rise from loops/16 to loops, the last
// N frames fall back to loops/16. The image does not depend on the loop count
// (see the shader), so hashes are unchanged.
int loopsFor(const Args& a, int f) {
  if (a.ramp <= 0) return a.loops;
  int edge = f < a.ramp ? f + 1 : (f >= a.frames - a.ramp ? a.frames - f : a.ramp + 1);
  if (edge > a.ramp) return a.loops;
  double share = 1.0 / 16.0 + (15.0 / 16.0) * double(edge - 1) / double(a.ramp);
  return int(double(a.loops) * share + 0.5);
}

std::string narrow(const WCHAR* w) {
  std::string out;
  for (; *w; w++) out.push_back(*w < 128 ? char(*w) : '?');
  return out;
}

bool readFile(const std::string& path, std::vector<uint8_t>& out) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  std::fseek(f, 0, SEEK_END);
  long n = std::ftell(f);
  std::fseek(f, 0, SEEK_SET);
  out.resize(n > 0 ? size_t(n) : 0);
  bool ok = n > 0 && std::fread(out.data(), 1, out.size(), f) == out.size();
  std::fclose(f);
  return ok;
}

[[maybe_unused]] bool writeFile(const std::string& path, const void* data, size_t size) {
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  bool ok = std::fwrite(data, 1, size, f) == size;
  std::fclose(f);
  return ok;
}

bool getShaders(const Args& a, std::vector<uint8_t>& vs, std::vector<uint8_t>& ps) {
  if (!a.dxbcDir.empty()) {
    return readFile(a.dxbcDir + "/vs.dxbc", vs) && readFile(a.dxbcDir + "/ps.dxbc", ps);
  }
#ifdef _WIN32
  HMODULE lib = LoadLibraryA("d3dcompiler_47.dll");
  if (!lib) { std::printf("error: d3dcompiler_47.dll not found\n"); return false; }
  auto compile = reinterpret_cast<pD3DCompile>(GetProcAddress(lib, "D3DCompile"));
  if (!compile) return false;
  auto build = [&](const char* entry, const char* target, std::vector<uint8_t>& out) {
    ID3DBlob* code = nullptr;
    ID3DBlob* errors = nullptr;
    HRESULT hr = compile(kShaderSrc, std::strlen(kShaderSrc), "d3d11smoke.hlsl", nullptr,
                         nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                         &code, &errors);
    if (errors) {
      std::printf("compiler: %.*s\n", int(errors->GetBufferSize()),
                  static_cast<const char*>(errors->GetBufferPointer()));
      errors->Release();
    }
    if (FAILED(hr) || !code) return false;
    auto p = static_cast<const uint8_t*>(code->GetBufferPointer());
    out.assign(p, p + code->GetBufferSize());
    code->Release();
    return true;
  };
  if (!build("vs_main", "vs_5_0", vs) || !build("ps_main", "ps_5_0", ps)) return false;
  if (!a.dumpDir.empty()) {
    if (!writeFile(a.dumpDir + "/vs.dxbc", vs.data(), vs.size()) ||
        !writeFile(a.dumpDir + "/ps.dxbc", ps.data(), ps.size())) {
      std::printf("error: cannot write DXBC to %s\n", a.dumpDir.c_str());
      return false;
    }
  }
  return true;
#else
  std::printf("error: native build has no HLSL compiler; pass --dxbc DIR "
              "(blobs from a Windows run with --dump-dxbc)\n");
  return false;
#endif
}

// FNV-1a over RGBA of the image frame f is expected to have.
uint64_t expectedHash(int width, int height, int frame) {
  uint64_t h = 1469598103934665603ull;
  const uint8_t b = uint8_t(frame & 255);
  for (int y = 0; y < height; y++) {
    for (int x = 0; x < width; x++) {
      const uint8_t px[4] = { uint8_t(x & 255), uint8_t(y & 255), b, 255 };
      for (uint8_t c : px) { h ^= c; h *= 1099511628211ull; }
    }
  }
  return h;
}

template <typename T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }

#ifdef _WIN32
LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  return DefWindowProcA(hwnd, msg, wp, lp);
}

HWND createWindow(int width, int height) {
  WNDCLASSA wc = {};
  wc.lpfnWndProc = wndProc;
  wc.hInstance = GetModuleHandleA(nullptr);
  wc.lpszClassName = "d3d11smoke";
  RegisterClassA(&wc);
  RECT r = { 0, 0, width, height };
  AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
  HWND hwnd = CreateWindowExA(0, "d3d11smoke", "d3d11smoke", WS_OVERLAPPEDWINDOW, 0, 0,
                              r.right - r.left, r.bottom - r.top, nullptr, nullptr,
                              wc.hInstance, nullptr);
  if (hwnd) ShowWindow(hwnd, SW_SHOW);
  return hwnd;
}

void pumpMessages() {
  MSG msg;
  while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
    TranslateMessage(&msg);
    DispatchMessageA(&msg);
  }
}
#endif

}  // namespace

int main(int argc, char** argv) {
  Args a;
  if (!parseArgs(argc, argv, a)) { usage(); return 2; }

#if !defined(_WIN32) && defined(SMOKE_SDL3)
  // DXVK-native's SDL3 WSI uses the app's SDL; video must be up before DXGI.
  SDL_Window* sdlWindow = nullptr;
  if (a.swapchain && !SDL_Init(SDL_INIT_VIDEO)) {
    std::printf("error: SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
#endif

  IDXGIFactory1* factory = nullptr;
  if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
    std::printf("error: CreateDXGIFactory1 failed\n");
    return 1;
  }

  IDXGIAdapter1* chosen = nullptr;
  for (UINT i = 0;; i++) {
    IDXGIAdapter1* ad = nullptr;
    if (factory->EnumAdapters1(i, &ad) == DXGI_ERROR_NOT_FOUND) break;
    DXGI_ADAPTER_DESC1 d = {};
    ad->GetDesc1(&d);
    std::printf("adapter %u: %s vendor=0x%04x device=0x%04x vram=%llu MiB\n", i,
                narrow(d.Description).c_str(), d.VendorId, d.DeviceId,
                (unsigned long long)(d.DedicatedVideoMemory >> 20));
    if (int(i) == a.adapter) chosen = ad; else ad->Release();
  }
  if (a.listOnly) { release(chosen); release(factory); return 0; }
  if (!chosen) { std::printf("error: adapter %d not found\n", a.adapter); return 1; }

  std::vector<uint8_t> vsCode, psCode;
  if (!getShaders(a, vsCode, psCode)) { std::printf("error: shaders unavailable\n"); return 1; }

  ID3D11Device* dev = nullptr;
  ID3D11DeviceContext* ctx = nullptr;
  D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0, got = {};
  HRESULT hr = D3D11CreateDevice(chosen, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &want, 1,
                                 D3D11_SDK_VERSION, &dev, &got, &ctx);
  if (FAILED(hr)) { std::printf("error: D3D11CreateDevice hr=0x%08x\n", unsigned(hr)); return 1; }

  int rc = 1;
  ID3D11VertexShader* vs = nullptr;
  ID3D11PixelShader* ps = nullptr;
  ID3D11Buffer* cb = nullptr;
  ID3D11Texture2D* rt = nullptr;
  ID3D11Texture2D* staging = nullptr;
  ID3D11RenderTargetView* rtv = nullptr;
  ID3D11Texture2D* hist = nullptr;          // --history: copy of the last frame
  ID3D11ShaderResourceView* histSrv = nullptr;
  IDXGISwapChain* swapchain = nullptr;
  ID3D11Query* disjoint = nullptr;
  std::vector<ID3D11Query*> tsBegin(a.frames, nullptr), tsEnd(a.frames, nullptr);
  ID3D11Query* done = nullptr;
  FILE* hashFile = nullptr;

  do {
    if (FAILED(dev->CreateVertexShader(vsCode.data(), vsCode.size(), nullptr, &vs)) ||
        FAILED(dev->CreatePixelShader(psCode.data(), psCode.size(), nullptr, &ps))) {
      std::printf("error: shader creation failed\n"); break;
    }

    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = 16;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(dev->CreateBuffer(&bd, nullptr, &cb))) { std::printf("error: cbuffer\n"); break; }

    D3D11_TEXTURE2D_DESC td = {};
    td.Width = a.width; td.Height = a.height; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;

    if (a.swapchain) {
#if defined(_WIN32) || defined(SMOKE_SDL3)
#ifdef _WIN32
      HWND hwnd = createWindow(a.width, a.height);
      if (!hwnd) { std::printf("error: CreateWindow failed\n"); break; }
#else
      sdlWindow = SDL_CreateWindow("d3d11smoke", a.width, a.height, SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN);
      if (!sdlWindow) { std::printf("error: SDL_CreateWindow: %s\n", SDL_GetError()); break; }
      HWND hwnd = reinterpret_cast<HWND>(sdlWindow);   // DXVK-native: the window handle is the SDL_Window*
#endif
      DXGI_SWAP_CHAIN_DESC sd = {};
      sd.BufferDesc.Width = a.width;
      sd.BufferDesc.Height = a.height;
      sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      sd.SampleDesc.Count = 1;
      sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
      sd.BufferCount = 2;
      sd.OutputWindow = hwnd;
      sd.Windowed = TRUE;
      sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
      if (FAILED(factory->CreateSwapChain(dev, &sd, &swapchain))) { std::printf("error: swap chain\n"); break; }
      if (FAILED(swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&rt)))) {
        std::printf("error: back buffer\n"); break;
      }
#endif
    } else {
      td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
      if (FAILED(dev->CreateTexture2D(&td, nullptr, &rt))) { std::printf("error: rt\n"); break; }
    }
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &staging))) { std::printf("error: staging\n"); break; }
    if (FAILED(dev->CreateRenderTargetView(rt, nullptr, &rtv))) { std::printf("error: rtv\n"); break; }
    if (a.history) {
      // Like a TAA history buffer: frame f+1 has frame f bound as a texture.
      // The shader does not sample it, so the image (and its hash) is the same;
      // only the binding is a dependency, which is what step F detection sees.
      td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE; td.CPUAccessFlags = 0;
      if (FAILED(dev->CreateTexture2D(&td, nullptr, &hist)) ||
          FAILED(dev->CreateShaderResourceView(hist, nullptr, &histSrv))) { std::printf("error: history\n"); break; }
    }

    D3D11_QUERY_DESC qd = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
    dev->CreateQuery(&qd, &disjoint);
    qd.Query = D3D11_QUERY_TIMESTAMP;
    for (int f = 0; f < a.frames; f++) { dev->CreateQuery(&qd, &tsBegin[f]); dev->CreateQuery(&qd, &tsEnd[f]); }
    qd.Query = D3D11_QUERY_EVENT;
    dev->CreateQuery(&qd, &done);

    if (!a.hashCsv.empty()) {
      hashFile = std::fopen(a.hashCsv.c_str(), "w");
      if (!hashFile) { std::printf("error: cannot write %s\n", a.hashCsv.c_str()); break; }
      std::fprintf(hashFile, "frame,expected_hash\n");
      for (int f = 0; f < a.frames; f++)
        std::fprintf(hashFile, "%d,%016llx\n", f, (unsigned long long)expectedHash(a.width, a.height, f));
      std::fclose(hashFile);
      hashFile = nullptr;
    }

    D3D11_VIEWPORT vp = { 0.0f, 0.0f, float(a.width), float(a.height), 0.0f, 1.0f };

    auto t0 = std::chrono::steady_clock::now();
    auto tSteady0 = t0, tSteady1 = t0;  // submit times of the first and last full-cost frame
    ctx->Begin(disjoint);
    for (int f = 0; f < a.frames; f++) {
#ifdef _WIN32
      if (a.swapchain) pumpMessages();
#endif
      // State is set every frame: with a flip-model swap chain the
      // render target binding does not survive Present.
      ctx->RSSetViewports(1, &vp);
      ctx->OMSetRenderTargets(1, &rtv, nullptr);
      ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
      ctx->VSSetShader(vs, nullptr, 0);
      ctx->PSSetShader(ps, nullptr, 0);
      ctx->PSSetConstantBuffers(0, 1, &cb);

      D3D11_MAPPED_SUBRESOURCE m = {};
      if (FAILED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { std::printf("error: map\n"); break; }
      if (f == a.ramp) tSteady0 = std::chrono::steady_clock::now();
      if (f == a.frames - a.ramp) tSteady1 = std::chrono::steady_clock::now();
      float params[4] = { float(f), float(loopsFor(a, f)), float(a.width), float(a.height) };
      std::memcpy(m.pData, params, sizeof(params));
      ctx->Unmap(cb, 0);

      ctx->End(tsBegin[f]);
      const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
      ctx->ClearRenderTargetView(rtv, clear);
      if (histSrv && f > 0) ctx->PSSetShaderResources(0, 1, &histSrv);
      ctx->Draw(3, 0);
      if (hist) ctx->CopyResource(hist, rt);
      ctx->End(tsEnd[f]);

      if (swapchain && f + 1 < a.frames) {
        if (FAILED(swapchain->Present(0, 0))) { std::printf("error: present frame %d\n", f); break; }
      } else if (!a.swapchain) {
        ctx->Flush();  // one submission per "frame", like a present would cause
      }
    }

    // Last frame: read it back before presenting, then present it too.
    ctx->CopyResource(staging, rt);
    if (swapchain) swapchain->Present(0, 0);

    ctx->End(disjoint);
    ctx->End(done);
    ctx->Flush();
    while (ctx->GetData(done, nullptr, 0, 0) == S_FALSE) {}
    double wallMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();

    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj = {};
    while (ctx->GetData(disjoint, &dj, sizeof(dj), 0) == S_FALSE) {}
    std::vector<double> gpuMs;
    for (int f = 0; f < a.frames && !dj.Disjoint && dj.Frequency; f++) {
      UINT64 b = 0, e = 0;
      while (ctx->GetData(tsBegin[f], &b, sizeof(b), 0) == S_FALSE) {}
      while (ctx->GetData(tsEnd[f], &e, sizeof(e), 0) == S_FALSE) {}
      gpuMs.push_back(double(e - b) * 1000.0 / double(dj.Frequency));
    }
    double sum = 0.0, mx = 0.0;
    for (double v : gpuMs) { sum += v; if (v > mx) mx = v; }
    if (a.ramp == 0) tSteady1 = std::chrono::steady_clock::now();

    // Check the last frame: RGB depends only on pixel position and frame.
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (FAILED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m))) { std::printf("error: readback map\n"); break; }
    uint64_t hash = 1469598103934665603ull;
    uint64_t rgba = 1469598103934665603ull;
    long bad = 0;
    uint8_t lastFrame = uint8_t((a.frames - 1) & 255);
    for (int y = 0; y < a.height; y++) {
      const uint8_t* row = static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch;
      for (int x = 0; x < a.width; x++) {
        const uint8_t* px = row + x * 4;
        if (px[0] != uint8_t(x & 255) || px[1] != uint8_t(y & 255) || px[2] != lastFrame || px[3] != 255) bad++;
        for (int c = 0; c < 3; c++) { hash ^= px[c]; hash *= 1099511628211ull; }
        for (int c = 0; c < 4; c++) { rgba ^= px[c]; rgba *= 1099511628211ull; }
      }
    }
    ctx->Unmap(staging, 0);

    std::printf("result: adapter=%d size=%dx%d frames=%d loops=%d mode=%s\n", a.adapter, a.width,
                a.height, a.frames, a.loops, a.swapchain ? "swapchain" : "offscreen");
    std::printf("result: wall_ms=%.1f wall_fps=%.1f gpu_ms_avg=%.3f gpu_ms_max=%.3f disjoint=%d\n",
                wallMs, a.frames * 1000.0 / wallMs, gpuMs.empty() ? -1.0 : sum / gpuMs.size(),
                gpuMs.empty() ? -1.0 : mx, int(dj.Disjoint));
    if (a.ramp > 0) {
      // Full-cost frames only, by submit time (ramp frames left out).
      int n = a.frames - 2 * a.ramp;
      double ms = std::chrono::duration<double, std::milli>(tSteady1 - tSteady0).count();
      double g = 0.0; int gn = 0;
      for (int f = a.ramp; f < a.frames - a.ramp && f < int(gpuMs.size()); f++) { g += gpuMs[f]; gn++; }
      std::printf("result: ramp=%d steady_frames=%d steady_ms=%.1f steady_fps=%.1f steady_gpu_ms_avg=%.3f\n",
                  a.ramp, n, ms, ms > 0.0 ? n * 1000.0 / ms : -1.0, gn ? g / gn : -1.0);
    }
    std::printf("result: pixels_bad=%ld rgb_fnv1a=%016llx rgba_fnv1a=%016llx expected=%016llx %s\n",
                bad, (unsigned long long)hash, (unsigned long long)rgba,
                (unsigned long long)expectedHash(a.width, a.height, a.frames - 1),
                bad == 0 ? "PASS" : "FAIL");
    rc = bad == 0 ? 0 : 3;
  } while (false);

  for (auto* q : tsBegin) release(q);
  for (auto* q : tsEnd) release(q);
  release(histSrv); release(hist);
  release(done); release(disjoint); release(rtv); release(staging); release(rt);
  release(swapchain);
  release(cb); release(ps); release(vs); release(ctx); release(dev);
  release(chosen); release(factory);
#if !defined(_WIN32) && defined(SMOKE_SDL3)
  if (sdlWindow) SDL_DestroyWindow(sdlWindow);
  if (a.swapchain) SDL_Quit();
#endif
  return rc;
}
