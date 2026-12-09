// d3d12smoke: the Direct3D 12 variant of d3d11smoke (same scene, same image, same hashes), for the
// VKD3D-Proton fork (P4).
//
// The API calls a simple D3D12 game makes, one frame at a time: D3D12CreateDevice on the chosen
// adapter, one direct queue, one command allocator and command list per frame slot (two slots, so one
// frame is recorded while the other runs) and ONE command list per frame, a root signature with a root
// constant buffer view, an upload-heap constant buffer that stays mapped (each frame writes its own
// 256-byte slice: the CPU upload path AFR has to copy to the second GPU), a fence signalled after every
// frame, timestamp queries resolved into a readback buffer, and a readback of the last frame.
// With --swapchain the frames go to a flip-model swap chain and every frame is presented: the fork
// counts frames and chooses owners at Present, so only this mode exercises its routing; offscreen
// frames are never presented.
//
// Every pixel is RGBA = (x & 255, y & 255, frame & 255, 255), as in d3d11smoke: the expected hash of
// every frame is the same as there (--hash-csv writes it), so the programs' results compare 1:1.
//
//   d3d12smoke [--list] [--adapter N] [--size WxH] [--frames N] [--loops N] [--ramp N]
//              [--swapchain] [--history] [--hash-csv FILE]
//
// Windows exe only (mingw / llvm-mingw), run under Wine/Proton with VKD3D-Proton's d3d12.dll and
// d3d12core.dll and DXVK's dxgi.dll next to it (run-wine.sh with SMOKE_API=d3d12). Shaders are
// compiled at run time with d3dcompiler_47 (vs_5_0 / ps_5_0 DXBC, which D3D12 accepts).
//
// SPDX-License-Identifier: MIT

#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

// The same HLSL as d3d11smoke (compiled as vs_5_0 / ps_5_0).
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

constexpr int kSlots = 2;                  // frames in flight
constexpr UINT kCbSlice = 256;             // D3D12 constant buffer alignment
constexpr UINT kBackBuffers = 2;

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
      "usage: d3d12smoke [--list] [--adapter N] [--size WxH] [--frames N]\n"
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
    HRESULT hr = compile(kShaderSrc, std::strlen(kShaderSrc), "d3d12smoke.hlsl", nullptr,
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
  return build("vs_main", "vs_5_0", vs) && build("ps_main", "ps_5_0", ps);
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

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  return DefWindowProcA(hwnd, msg, wp, lp);
}

HWND createWindow(int width, int height) {
  WNDCLASSA wc = {};
  wc.lpfnWndProc = wndProc;
  wc.hInstance = GetModuleHandleA(nullptr);
  wc.lpszClassName = "d3d12smoke";
  RegisterClassA(&wc);
  RECT r = { 0, 0, width, height };
  AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
  HWND hwnd = CreateWindowExA(0, "d3d12smoke", "d3d12smoke", WS_OVERLAPPEDWINDOW, 0, 0,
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

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
  D3D12_RESOURCE_BARRIER b = {};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition.pResource = r;
  b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b.Transition.StateBefore = from;
  b.Transition.StateAfter = to;
  return b;
}

ID3D12Resource* createBuffer(ID3D12Device* dev, D3D12_HEAP_TYPE heap, UINT64 size, D3D12_RESOURCE_STATES state) {
  D3D12_HEAP_PROPERTIES hp = {};
  hp.Type = heap;
  D3D12_RESOURCE_DESC rd = {};
  rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  rd.Width = size; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
  rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  ID3D12Resource* r = nullptr;
  if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, nullptr,
                                          __uuidof(ID3D12Resource), reinterpret_cast<void**>(&r))))
    return nullptr;
  return r;
}

ID3D12Resource* createTexture(ID3D12Device* dev, int w, int h, D3D12_RESOURCE_FLAGS flags,
                              D3D12_RESOURCE_STATES state, bool clearValue) {
  D3D12_HEAP_PROPERTIES hp = {};
  hp.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC rd = {};
  rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  rd.Width = UINT64(w); rd.Height = UINT(h); rd.DepthOrArraySize = 1; rd.MipLevels = 1;
  rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; rd.SampleDesc.Count = 1; rd.Flags = flags;
  D3D12_CLEAR_VALUE cv = {};
  cv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  ID3D12Resource* r = nullptr;
  if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, clearValue ? &cv : nullptr,
                                          __uuidof(ID3D12Resource), reinterpret_cast<void**>(&r))))
    return nullptr;
  return r;
}

}  // namespace

int main(int argc, char** argv) {
  Args a;
  if (!parseArgs(argc, argv, a)) { usage(); return 2; }

  IDXGIFactory4* factory = nullptr;
  if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory4), reinterpret_cast<void**>(&factory)))) {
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

  ID3D12Device* dev = nullptr;
  HRESULT hr = D3D12CreateDevice(chosen, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), reinterpret_cast<void**>(&dev));
  if (FAILED(hr)) { std::printf("error: D3D12CreateDevice hr=0x%08x\n", unsigned(hr)); return 1; }

  int rc = 1;
  ID3D12CommandQueue* queue = nullptr;
  ID3D12CommandAllocator* alloc[kSlots] = {};
  ID3D12GraphicsCommandList* list[kSlots] = {};
  UINT64 slotFence[kSlots] = {};
  ID3D12Fence* fence = nullptr;
  HANDLE fenceEvent = nullptr;
  ID3D12RootSignature* rootSig = nullptr;
  ID3D12PipelineState* pso = nullptr;
  ID3D12Resource* cb = nullptr;
  ID3D12Resource* offscreen = nullptr;
  ID3D12Resource* back[kBackBuffers] = {};
  ID3D12Resource* readback = nullptr;
  ID3D12Resource* hist = nullptr;
  ID3D12Resource* tsReadback = nullptr;
  ID3D12QueryHeap* tsHeap = nullptr;
  ID3D12DescriptorHeap* rtvHeap = nullptr;
  ID3D12DescriptorHeap* srvHeap = nullptr;
  IDXGISwapChain3* swapchain = nullptr;
  UINT64 fenceValue = 0;

  auto waitFence = [&](UINT64 v) {
    if (fence->GetCompletedValue() >= v) return;
    fence->SetEventOnCompletion(v, fenceEvent);
    WaitForSingleObject(fenceEvent, INFINITE);
  };

  do {
    D3D12_COMMAND_QUEUE_DESC qd = {};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), reinterpret_cast<void**>(&queue)))) {
      std::printf("error: queue\n"); break;
    }
    bool ok = true;
    for (int s = 0; s < kSlots && ok; s++) {
      ok = SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator),
                                                 reinterpret_cast<void**>(&alloc[s]))) &&
           SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc[s], nullptr,
                                            __uuidof(ID3D12GraphicsCommandList), reinterpret_cast<void**>(&list[s]))) &&
           SUCCEEDED(list[s]->Close());
    }
    if (!ok) { std::printf("error: command lists\n"); break; }
    if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&fence))) ||
        !(fenceEvent = CreateEventA(nullptr, FALSE, FALSE, nullptr))) {
      std::printf("error: fence\n"); break;
    }

    // Root signature: b0 as a root CBV; with --history also a table with one SRV (t0, not sampled).
    D3D12_DESCRIPTOR_RANGE range = {};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 1;
    D3D12_ROOT_PARAMETER params[2] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable.NumDescriptorRanges = 1;
    params[1].DescriptorTable.pDescriptorRanges = &range;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rsd = {};
    rsd.NumParameters = a.history ? 2 : 1;
    rsd.pParameters = params;
    ID3DBlob* rsBlob = nullptr;
    ID3DBlob* rsErr = nullptr;
    if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &rsErr)) ||
        FAILED(dev->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(),
                                        __uuidof(ID3D12RootSignature), reinterpret_cast<void**>(&rootSig)))) {
      std::printf("error: root signature\n"); release(rsBlob); release(rsErr); break;
    }
    release(rsBlob); release(rsErr);

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {};
    pd.pRootSignature = rootSig;
    pd.VS = { vsCode.data(), vsCode.size() };
    pd.PS = { psCode.data(), psCode.size() };
    pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pd.SampleMask = 0xffffffffu;
    pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pd.RasterizerState.DepthClipEnable = TRUE;
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pd.NumRenderTargets = 1;
    pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pd.SampleDesc.Count = 1;
    if (FAILED(dev->CreateGraphicsPipelineState(&pd, __uuidof(ID3D12PipelineState), reinterpret_cast<void**>(&pso)))) {
      std::printf("error: pipeline state\n"); break;
    }

    // One 256-byte constant slice per frame in an upload buffer that stays mapped.
    cb = createBuffer(dev, D3D12_HEAP_TYPE_UPLOAD, UINT64(a.frames) * kCbSlice, D3D12_RESOURCE_STATE_GENERIC_READ);
    uint8_t* cbMap = nullptr;
    D3D12_RANGE noRead = { 0, 0 };
    if (!cb || FAILED(cb->Map(0, &noRead, reinterpret_cast<void**>(&cbMap)))) { std::printf("error: cbuffer\n"); break; }

    D3D12_DESCRIPTOR_HEAP_DESC hd = {};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hd.NumDescriptors = kBackBuffers;
    if (FAILED(dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&rtvHeap)))) {
      std::printf("error: rtv heap\n"); break;
    }
    const UINT rtvStep = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    auto rtvAt = [&](UINT i) {
      D3D12_CPU_DESCRIPTOR_HANDLE h = rtvHeap->GetCPUDescriptorHandleForHeapStart();
      h.ptr += SIZE_T(i) * rtvStep;
      return h;
    };

    // Render targets: the swap chain's back buffers (start in PRESENT) or one offscreen texture
    // (stays in RENDER_TARGET between frames).
    if (a.swapchain) {
      HWND hwnd = createWindow(a.width, a.height);
      if (!hwnd) { std::printf("error: CreateWindow failed\n"); break; }
      DXGI_SWAP_CHAIN_DESC1 sd = {};
      sd.Width = UINT(a.width);
      sd.Height = UINT(a.height);
      sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      sd.SampleDesc.Count = 1;
      sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
      sd.BufferCount = kBackBuffers;
      sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
      IDXGISwapChain1* sc1 = nullptr;
      if (FAILED(factory->CreateSwapChainForHwnd(queue, hwnd, &sd, nullptr, nullptr, &sc1)) ||
          FAILED(sc1->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&swapchain)))) {
        std::printf("error: swap chain\n"); release(sc1); break;
      }
      release(sc1);
      for (UINT i = 0; i < kBackBuffers && ok; i++) {
        ok = SUCCEEDED(swapchain->GetBuffer(i, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&back[i])));
        if (ok) dev->CreateRenderTargetView(back[i], nullptr, rtvAt(i));
      }
      if (!ok) { std::printf("error: back buffers\n"); break; }
    } else {
      offscreen = createTexture(dev, a.width, a.height, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                D3D12_RESOURCE_STATE_RENDER_TARGET, true);
      if (!offscreen) { std::printf("error: rt\n"); break; }
      dev->CreateRenderTargetView(offscreen, nullptr, rtvAt(0));
    }

    if (a.history) {
      // As d3d11smoke: frame f+1 has a copy of frame f bound as a texture (not sampled).
      hist = createTexture(dev, a.width, a.height, D3D12_RESOURCE_FLAG_NONE,
                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, false);
      D3D12_DESCRIPTOR_HEAP_DESC sh = {};
      sh.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
      sh.NumDescriptors = 1;
      sh.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
      if (!hist || FAILED(dev->CreateDescriptorHeap(&sh, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&srvHeap)))) {
        std::printf("error: history\n"); break;
      }
      dev->CreateShaderResourceView(hist, nullptr, srvHeap->GetCPUDescriptorHandleForHeapStart());
    }

    // Readback of the last frame (rows padded to 256 bytes).
    D3D12_RESOURCE_DESC texDesc = (a.swapchain ? back[0] : offscreen)->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = {};
    UINT64 readbackSize = 0;
    dev->GetCopyableFootprints(&texDesc, 0, 1, 0, &fp, nullptr, nullptr, &readbackSize);
    readback = createBuffer(dev, D3D12_HEAP_TYPE_READBACK, readbackSize, D3D12_RESOURCE_STATE_COPY_DEST);

    D3D12_QUERY_HEAP_DESC qh = {};
    qh.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qh.Count = UINT(2 * a.frames);
    if (FAILED(dev->CreateQueryHeap(&qh, __uuidof(ID3D12QueryHeap), reinterpret_cast<void**>(&tsHeap))))
      tsHeap = nullptr;                    // no timestamps: gpu_ms = -1
    tsReadback = createBuffer(dev, D3D12_HEAP_TYPE_READBACK, UINT64(2 * a.frames) * 8, D3D12_RESOURCE_STATE_COPY_DEST);
    if (!readback || !tsReadback) { std::printf("error: readback buffers\n"); break; }
    UINT64 tsFreq = 0;
    queue->GetTimestampFrequency(&tsFreq);

    if (!a.hashCsv.empty()) {
      FILE* hashFile = std::fopen(a.hashCsv.c_str(), "w");
      if (!hashFile) { std::printf("error: cannot write %s\n", a.hashCsv.c_str()); break; }
      std::fprintf(hashFile, "frame,expected_hash\n");
      for (int f = 0; f < a.frames; f++)
        std::fprintf(hashFile, "%d,%016llx\n", f, (unsigned long long)expectedHash(a.width, a.height, f));
      std::fclose(hashFile);
    }

    D3D12_VIEWPORT vp = { 0.0f, 0.0f, float(a.width), float(a.height), 0.0f, 1.0f };
    D3D12_RECT scissor = { 0, 0, a.width, a.height };

    auto t0 = std::chrono::steady_clock::now();
    auto tSteady0 = t0, tSteady1 = t0;
    bool failed = false;
    for (int f = 0; f < a.frames; f++) {
      if (a.swapchain) pumpMessages();
      const int s = f % kSlots;
      waitFence(slotFence[s]);             // the slot's previous frame is done
      if (FAILED(alloc[s]->Reset()) || FAILED(list[s]->Reset(alloc[s], pso))) {
        std::printf("error: reset frame %d\n", f); failed = true; break;
      }
      ID3D12GraphicsCommandList* cl = list[s];

      if (f == a.ramp) tSteady0 = std::chrono::steady_clock::now();
      if (f == a.frames - a.ramp) tSteady1 = std::chrono::steady_clock::now();
      float fparams[4] = { float(f), float(loopsFor(a, f)), float(a.width), float(a.height) };
      std::memcpy(cbMap + size_t(f) * kCbSlice, fparams, sizeof(fparams));

      const UINT bb = a.swapchain ? swapchain->GetCurrentBackBufferIndex() : 0;
      ID3D12Resource* rt = a.swapchain ? back[bb] : offscreen;
      D3D12_RESOURCE_BARRIER bar[2];
      if (a.swapchain) {
        bar[0] = transition(rt, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        cl->ResourceBarrier(1, bar);
      }
      D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvAt(bb);
      cl->SetGraphicsRootSignature(rootSig);
      cl->SetGraphicsRootConstantBufferView(0, cb->GetGPUVirtualAddress() + UINT64(f) * kCbSlice);
      if (srvHeap) {
        cl->SetDescriptorHeaps(1, &srvHeap);
        cl->SetGraphicsRootDescriptorTable(1, srvHeap->GetGPUDescriptorHandleForHeapStart());
      }
      cl->RSSetViewports(1, &vp);
      cl->RSSetScissorRects(1, &scissor);
      cl->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
      cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

      if (tsHeap) cl->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, UINT(2 * f));
      const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
      cl->ClearRenderTargetView(rtv, clear, 0, nullptr);
      cl->DrawInstanced(3, 1, 0, 0);
      if (tsHeap) cl->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, UINT(2 * f + 1));

      const bool last = f + 1 == a.frames;
      if (hist || last) {
        bar[0] = transition(rt, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        cl->ResourceBarrier(1, bar);
        if (hist) {
          bar[0] = transition(hist, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
          cl->ResourceBarrier(1, bar);
          cl->CopyResource(hist, rt);
          bar[0] = transition(hist, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
          cl->ResourceBarrier(1, bar);
        }
        if (last) {
          D3D12_TEXTURE_COPY_LOCATION dst = {}, src = {};
          dst.pResource = readback;
          dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
          dst.PlacedFootprint = fp;
          src.pResource = rt;
          src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
          src.SubresourceIndex = 0;
          cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        }
        bar[0] = transition(rt, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        cl->ResourceBarrier(1, bar);
      }
      if (a.swapchain) {
        bar[0] = transition(rt, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        cl->ResourceBarrier(1, bar);
      }
      if (tsHeap) cl->ResolveQueryData(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, UINT(2 * f), 2, tsReadback, UINT64(2 * f) * 8);
      if (FAILED(cl->Close())) { std::printf("error: close frame %d\n", f); failed = true; break; }

      ID3D12CommandList* lists[] = { cl };
      queue->ExecuteCommandLists(1, lists);
      if (swapchain && FAILED(swapchain->Present(0, 0))) {
        std::printf("error: present frame %d\n", f); failed = true; break;
      }
      queue->Signal(fence, ++fenceValue);
      slotFence[s] = fenceValue;
    }
    if (failed) break;

    waitFence(fenceValue);
    double wallMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();

    std::vector<double> gpuMs;
    if (tsHeap && tsFreq) {
      D3D12_RANGE all = { 0, SIZE_T(2 * a.frames) * 8 };
      const UINT64* ts = nullptr;
      if (SUCCEEDED(tsReadback->Map(0, &all, reinterpret_cast<void**>(const_cast<UINT64**>(&ts))))) {
        for (int f = 0; f < a.frames; f++)
          gpuMs.push_back(double(ts[2 * f + 1] - ts[2 * f]) * 1000.0 / double(tsFreq));
        tsReadback->Unmap(0, &noRead);
      }
    }
    double sum = 0.0, mx = 0.0;
    for (double v : gpuMs) { sum += v; if (v > mx) mx = v; }
    if (a.ramp == 0) tSteady1 = std::chrono::steady_clock::now();

    D3D12_RANGE rr = { 0, SIZE_T(readbackSize) };
    uint8_t* data = nullptr;
    if (FAILED(readback->Map(0, &rr, reinterpret_cast<void**>(&data)))) { std::printf("error: readback map\n"); break; }
    uint64_t hash = 1469598103934665603ull;
    uint64_t rgba = 1469598103934665603ull;
    long bad = 0;
    uint8_t lastFrame = uint8_t((a.frames - 1) & 255);
    for (int y = 0; y < a.height; y++) {
      const uint8_t* row = data + fp.Offset + size_t(y) * fp.Footprint.RowPitch;
      for (int x = 0; x < a.width; x++) {
        const uint8_t* px = row + x * 4;
        if (px[0] != uint8_t(x & 255) || px[1] != uint8_t(y & 255) || px[2] != lastFrame || px[3] != 255) bad++;
        for (int c = 0; c < 3; c++) { hash ^= px[c]; hash *= 1099511628211ull; }
        for (int c = 0; c < 4; c++) { rgba ^= px[c]; rgba *= 1099511628211ull; }
      }
    }
    readback->Unmap(0, &noRead);

    std::printf("result: adapter=%d size=%dx%d frames=%d loops=%d mode=%s\n", a.adapter, a.width,
                a.height, a.frames, a.loops, a.swapchain ? "swapchain" : "offscreen");
    std::printf("result: api=d3d12 device=D3D12CreateDevice shaders=vs_5_0/ps_5_0 queue=direct lists_per_frame=1 presents=%d\n",
                a.swapchain ? a.frames : 0);
    std::printf("result: wall_ms=%.1f wall_fps=%.1f gpu_ms_avg=%.3f gpu_ms_max=%.3f disjoint=%d\n",
                wallMs, a.frames * 1000.0 / wallMs, gpuMs.empty() ? -1.0 : sum / gpuMs.size(),
                gpuMs.empty() ? -1.0 : mx, 0);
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

  if (fence && fenceEvent && fenceValue) waitFence(fenceValue);   // nothing in flight at release
  if (cb) cb->Unmap(0, nullptr);
  release(tsReadback); release(tsHeap); release(readback);
  release(srvHeap); release(hist);
  for (auto*& b : back) release(b);
  release(offscreen); release(rtvHeap); release(swapchain);
  release(cb); release(pso); release(rootSig);
  for (int s = 0; s < kSlots; s++) { release(list[s]); release(alloc[s]); }
  release(fence);
  if (fenceEvent) CloseHandle(fenceEvent);
  release(queue); release(dev);
  release(chosen); release(factory);
  return rc;
}
