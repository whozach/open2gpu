// d3d10smoke: the Direct3D 10 variant of d3d11smoke (same scene, same image, same hashes).
//
// DXVK has no D3D10 device of its own: d3d10core.dll creates its device through d3d11.dll
// (D3D10CoreCreateDevice -> D3D11CoreCreateDevice), so a D3D10 program runs on the same D3D11 code,
// including the Open2GPU fork's code in d3d11.dll, and logs to <exe>_d3d11.log. This program checks
// that path with the API calls a D3D10 game makes: D3D10CreateDevice (d3d10.dll, which calls
// d3d10core), ID3D10Buffer::Map(WRITE_DISCARD) every frame, D3D10 timestamp queries, a staging
// readback of the last frame.
//
// Every pixel is RGBA = (x & 255, y & 255, frame & 255, 255), as in d3d11smoke: the expected hash of
// every frame is the same as there (--hash-csv writes it), so the two programs' results compare 1:1.
//
//   d3d10smoke [--list] [--adapter N] [--size WxH] [--frames N] [--loops N] [--ramp N]
//              [--swapchain] [--history] [--hash-csv FILE]
//
// Windows exe only (mingw / llvm-mingw), run under Wine/Proton with DXVK's d3d10core.dll, d3d11.dll
// and dxgi.dll next to it (run-wine.sh with SMOKE_API=d3d10). Shaders are compiled at run time with
// d3dcompiler_47 (vs_4_0 / ps_4_0).
//
// SPDX-License-Identifier: MIT

#include <d3d10.h>
#include <d3dcompiler.h>
#include <dxgi.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

// The same HLSL as d3d11smoke; it is valid shader model 4.0 (compiled as vs_4_0 / ps_4_0).
const char* kShaderSrc = R"(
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
  int ramp = 0;
  bool listOnly = false;
  bool swapchain = false;
  bool history = false;
  std::string hashCsv;
};

void usage() {
  std::printf(
      "usage: d3d10smoke [--list] [--adapter N] [--size WxH] [--frames N]\n"
      "                  [--loops N] [--swapchain] [--history] [--hash-csv FILE] [--ramp N]\n");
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
    else if (s == "--hash-csv" && (v = next())) a.hashCsv = v;
    else return false;
  }
  return a.width > 0 && a.height > 0 && a.frames > 0 && a.loops >= 0 && a.ramp >= 0 &&
         2 * a.ramp < a.frames;
}

// As d3d11smoke: with --ramp N the shader cost rises over the first N frames and falls over the last N.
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

bool compileShaders(std::vector<uint8_t>& vs, std::vector<uint8_t>& ps) {
  HMODULE lib = LoadLibraryA("d3dcompiler_47.dll");
  if (!lib) { std::printf("error: d3dcompiler_47.dll not found\n"); return false; }
  auto compile = reinterpret_cast<pD3DCompile>(reinterpret_cast<void*>(GetProcAddress(lib, "D3DCompile")));
  if (!compile) return false;
  auto build = [&](const char* entry, const char* target, std::vector<uint8_t>& out) {
    ID3DBlob* code = nullptr;
    ID3DBlob* errors = nullptr;
    HRESULT hr = compile(kShaderSrc, std::strlen(kShaderSrc), "d3d10smoke.hlsl", nullptr,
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
  return build("vs_main", "vs_4_0", vs) && build("ps_main", "ps_4_0", ps);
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

template <typename T> void waitData(ID3D10Asynchronous* q, T* out) {
  while (q->GetData(out, out ? sizeof(T) : 0, 0) == S_FALSE) {}
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  return DefWindowProcA(hwnd, msg, wp, lp);
}

HWND createWindow(int width, int height) {
  WNDCLASSA wc = {};
  wc.lpfnWndProc = wndProc;
  wc.hInstance = GetModuleHandleA(nullptr);
  wc.lpszClassName = "d3d10smoke";
  RegisterClassA(&wc);
  RECT r = { 0, 0, width, height };
  AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
  HWND hwnd = CreateWindowExA(0, "d3d10smoke", "d3d10smoke", WS_OVERLAPPEDWINDOW, 0, 0,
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

}  // namespace

int main(int argc, char** argv) {
  Args a;
  if (!parseArgs(argc, argv, a)) { usage(); return 2; }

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
  if (!compileShaders(vsCode, psCode)) { std::printf("error: shaders unavailable\n"); return 1; }

  // With an adapter given, D3D10 wants DRIVER_TYPE_HARDWARE (D3D11 wants UNKNOWN).
  ID3D10Device* dev = nullptr;
  HRESULT hr = D3D10CreateDevice(chosen, D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0, D3D10_SDK_VERSION, &dev);
  if (FAILED(hr)) { std::printf("error: D3D10CreateDevice hr=0x%08x\n", unsigned(hr)); return 1; }

  int rc = 1;
  ID3D10VertexShader* vs = nullptr;
  ID3D10PixelShader* ps = nullptr;
  ID3D10Buffer* cb = nullptr;
  ID3D10Texture2D* rt = nullptr;
  ID3D10Texture2D* staging = nullptr;
  ID3D10RenderTargetView* rtv = nullptr;
  ID3D10Texture2D* hist = nullptr;
  ID3D10ShaderResourceView* histSrv = nullptr;
  IDXGISwapChain* swapchain = nullptr;
  ID3D10Query* disjoint = nullptr;
  std::vector<ID3D10Query*> tsBegin(a.frames, nullptr), tsEnd(a.frames, nullptr);
  ID3D10Query* done = nullptr;

  do {
    if (FAILED(dev->CreateVertexShader(vsCode.data(), vsCode.size(), &vs)) ||
        FAILED(dev->CreatePixelShader(psCode.data(), psCode.size(), &ps))) {
      std::printf("error: shader creation failed\n"); break;
    }

    D3D10_BUFFER_DESC bd = {};
    bd.ByteWidth = 16;
    bd.Usage = D3D10_USAGE_DYNAMIC;
    bd.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
    if (FAILED(dev->CreateBuffer(&bd, nullptr, &cb))) { std::printf("error: cbuffer\n"); break; }

    D3D10_TEXTURE2D_DESC td = {};
    td.Width = a.width; td.Height = a.height; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;

    if (a.swapchain) {
      HWND hwnd = createWindow(a.width, a.height);
      if (!hwnd) { std::printf("error: CreateWindow failed\n"); break; }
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
      if (FAILED(swapchain->GetBuffer(0, __uuidof(ID3D10Texture2D), reinterpret_cast<void**>(&rt)))) {
        std::printf("error: back buffer\n"); break;
      }
    } else {
      td.Usage = D3D10_USAGE_DEFAULT; td.BindFlags = D3D10_BIND_RENDER_TARGET;
      if (FAILED(dev->CreateTexture2D(&td, nullptr, &rt))) { std::printf("error: rt\n"); break; }
    }
    td.Usage = D3D10_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &staging))) { std::printf("error: staging\n"); break; }
    if (FAILED(dev->CreateRenderTargetView(rt, nullptr, &rtv))) { std::printf("error: rtv\n"); break; }
    if (a.history) {
      // As d3d11smoke: frame f+1 has a copy of frame f bound as a texture (not sampled).
      td.Usage = D3D10_USAGE_DEFAULT; td.BindFlags = D3D10_BIND_SHADER_RESOURCE; td.CPUAccessFlags = 0;
      if (FAILED(dev->CreateTexture2D(&td, nullptr, &hist)) ||
          FAILED(dev->CreateShaderResourceView(hist, nullptr, &histSrv))) { std::printf("error: history\n"); break; }
    }

    D3D10_QUERY_DESC qd = { D3D10_QUERY_TIMESTAMP_DISJOINT, 0 };
    dev->CreateQuery(&qd, &disjoint);
    qd.Query = D3D10_QUERY_TIMESTAMP;
    for (int f = 0; f < a.frames; f++) { dev->CreateQuery(&qd, &tsBegin[f]); dev->CreateQuery(&qd, &tsEnd[f]); }
    qd.Query = D3D10_QUERY_EVENT;
    dev->CreateQuery(&qd, &done);
    if (!disjoint || !done) { std::printf("error: queries\n"); break; }

    if (!a.hashCsv.empty()) {
      FILE* hashFile = std::fopen(a.hashCsv.c_str(), "w");
      if (!hashFile) { std::printf("error: cannot write %s\n", a.hashCsv.c_str()); break; }
      std::fprintf(hashFile, "frame,expected_hash\n");
      for (int f = 0; f < a.frames; f++)
        std::fprintf(hashFile, "%d,%016llx\n", f, (unsigned long long)expectedHash(a.width, a.height, f));
      std::fclose(hashFile);
    }

    D3D10_VIEWPORT vp = { 0, 0, UINT(a.width), UINT(a.height), 0.0f, 1.0f };

    auto t0 = std::chrono::steady_clock::now();
    auto tSteady0 = t0, tSteady1 = t0;
    bool failed = false;
    disjoint->Begin();
    for (int f = 0; f < a.frames; f++) {
      if (a.swapchain) pumpMessages();
      dev->RSSetViewports(1, &vp);
      dev->OMSetRenderTargets(1, &rtv, nullptr);
      dev->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
      dev->VSSetShader(vs);
      dev->PSSetShader(ps);
      dev->PSSetConstantBuffers(0, 1, &cb);

      void* m = nullptr;
      if (FAILED(cb->Map(D3D10_MAP_WRITE_DISCARD, 0, &m))) { std::printf("error: map\n"); failed = true; break; }
      if (f == a.ramp) tSteady0 = std::chrono::steady_clock::now();
      if (f == a.frames - a.ramp) tSteady1 = std::chrono::steady_clock::now();
      float params[4] = { float(f), float(loopsFor(a, f)), float(a.width), float(a.height) };
      std::memcpy(m, params, sizeof(params));
      cb->Unmap();

      if (tsBegin[f]) tsBegin[f]->End();
      const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
      dev->ClearRenderTargetView(rtv, clear);
      if (histSrv && f > 0) dev->PSSetShaderResources(0, 1, &histSrv);
      dev->Draw(3, 0);
      if (hist) dev->CopyResource(hist, rt);
      if (tsEnd[f]) tsEnd[f]->End();

      if (swapchain && f + 1 < a.frames) {
        if (FAILED(swapchain->Present(0, 0))) { std::printf("error: present frame %d\n", f); failed = true; break; }
      } else if (!a.swapchain) {
        dev->Flush();
      }
    }
    if (failed) break;

    dev->CopyResource(staging, rt);
    if (swapchain) swapchain->Present(0, 0);

    disjoint->End();
    done->End();
    dev->Flush();
    waitData<BOOL>(done, nullptr);
    double wallMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();

    D3D10_QUERY_DATA_TIMESTAMP_DISJOINT dj = {};
    waitData(disjoint, &dj);
    std::vector<double> gpuMs;
    for (int f = 0; f < a.frames && !dj.Disjoint && dj.Frequency && tsBegin[f] && tsEnd[f]; f++) {
      UINT64 b = 0, e = 0;
      waitData(tsBegin[f], &b);
      waitData(tsEnd[f], &e);
      gpuMs.push_back(double(e - b) * 1000.0 / double(dj.Frequency));
    }
    double sum = 0.0, mx = 0.0;
    for (double v : gpuMs) { sum += v; if (v > mx) mx = v; }
    if (a.ramp == 0) tSteady1 = std::chrono::steady_clock::now();

    D3D10_MAPPED_TEXTURE2D m = {};
    if (FAILED(staging->Map(0, D3D10_MAP_READ, 0, &m))) { std::printf("error: readback map\n"); break; }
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
    staging->Unmap(0);

    std::printf("result: adapter=%d size=%dx%d frames=%d loops=%d mode=%s\n", a.adapter, a.width,
                a.height, a.frames, a.loops, a.swapchain ? "swapchain" : "offscreen");
    std::printf("result: api=d3d10 device=D3D10CreateDevice shaders=vs_4_0/ps_4_0\n");
    std::printf("result: wall_ms=%.1f wall_fps=%.1f gpu_ms_avg=%.3f gpu_ms_max=%.3f disjoint=%d\n",
                wallMs, a.frames * 1000.0 / wallMs, gpuMs.empty() ? -1.0 : sum / gpuMs.size(),
                gpuMs.empty() ? -1.0 : mx, int(dj.Disjoint));
    if (a.ramp > 0) {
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
  release(cb); release(ps); release(vs); release(dev);
  release(chosen); release(factory);
  return rc;
}
