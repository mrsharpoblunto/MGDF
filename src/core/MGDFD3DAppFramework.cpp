#include "StdAfx.h"

#include "MGDFD3DAppFramework.hpp"

#include <optional>
#include <string>

#include "common/MGDFLoggerImpl.hpp"
#include "common/MGDFParameterManager.hpp"
#include "common/MGDFResources.hpp"
#include "core.impl/MGDFParameterConstants.hpp"
#include "windowsx.h"

#if defined(_DEBUG)
#define new new (_NORMAL_BLOCK, __FILE__, __LINE__)
#pragma warning(disable : 4291)
#endif

typedef uint64_t QWORD;

namespace MGDF {
namespace core {

// Compute the overlay area of two rectangles, A and B.
// (ax1, ay1) = left-top coordinates of A; (ax2, ay2) = right-bottom coordinates
// of A (bx1, by1) = left-top coordinates of B; (bx2, by2) = right-bottom
// coordinates of B
constexpr int ComputeIntersectionArea(int ax1, int ay1, int ax2, int ay2,
                                      int bx1, int by1, int bx2, int by2) {
  return max(0, min(ax2, bx2) - max(ax1, bx1)) *
         max(0, min(ay2, by2) - max(ay1, by1));
}

constexpr UINT MAX_RAWINPUT_BUFFER_SIZE = 1024 * 1024;
constexpr UINT RAWINPUT_QUEUE_SIZE = 1024;

static std::unordered_map<HWND, D3DAppFramework *> windowMappings;

static LRESULT CALLBACK StaticWindowProc(HWND hwnd, UINT msg, WPARAM wParam,
                                         LPARAM lParam) {
  if (msg == WM_NCCREATE) {
    CREATESTRUCT *create = (CREATESTRUCT *)lParam;
    windowMappings.insert(std::make_pair(
        hwnd, static_cast<D3DAppFramework *>(create->lpCreateParams)));
  }

  const auto it = windowMappings.find(hwnd);
  if (it != windowMappings.end()) {
    return it->second->MsgProc(hwnd, msg, wParam, lParam);
  }

  if (msg == WM_NCDESTROY) {
    windowMappings.erase(hwnd);
  }

  return DefWindowProc(hwnd, msg, wParam, lParam);
}

#define WINDOW_CLASS_NAME "MGDFD3DAppFrameworkWindowClass"

D3DAppFramework::D3DAppFramework(HINSTANCE hInstance)
    : _applicationInstance(hInstance),
      _window(nullptr),
      _renderThread(nullptr),
      _internalShutDown(false),
      _windowStyle(WS_OVERLAPPEDWINDOW),
      _rtAllowTearing(false),
      _rtFrameWaitableObject(nullptr),
      _rtFenceEvent(nullptr),
      _rtFrameOrdinal(0),
      _rtRTVDescriptorSize(0) {
  _minimized.store(false);
  _runRenderThread.clear();

  ::SecureZeroMemory(&_clientOffset, sizeof(POINT));
  ::SecureZeroMemory(&_rtWindowRect, sizeof(RECT));
  ::SecureZeroMemory(&_rtCurrentFullScreen, sizeof(MGDFFullScreenDesc));
  ::SecureZeroMemory(&_rtSwapDesc, sizeof(DXGI_SWAP_CHAIN_DESC1));
  ::SecureZeroMemory(&_rtFullscreenSwapDesc,
                     sizeof(DXGI_SWAP_CHAIN_FULLSCREEN_DESC));
  ::SecureZeroMemory(&_rtFrameInfo, sizeof(MGDFFrameInfo));
  ::SecureZeroMemory(&_rtBackBufferDesc, sizeof(D3D12_RESOURCE_DESC));
  ::SecureZeroMemory(&_rtDeviceCaps, sizeof(MGDFDeviceCapabilities));
  ::SecureZeroMemory(_rtSlotFence, sizeof(_rtSlotFence));
}

D3DAppFramework::~D3DAppFramework() {
  if (_window != nullptr) {
    ::UnregisterClass(WINDOW_CLASS_NAME, GetModuleHandle(nullptr));
  }

  RTUninitD3D();
}

void D3DAppFramework::InitWindow(const std::string &caption) {
  // if the window has not already been created
  if (!_window) {
    LOG("Initializing window...", MGDF_LOG_LOW);
    const WNDCLASS wc{
        .style = CS_HREDRAW | CS_VREDRAW,
        .lpfnWndProc = StaticWindowProc,
        .cbClsExtra = 0,
        .cbWndExtra = 0,
        .hInstance = _applicationInstance,
        .hIcon = LoadIcon(0, IDI_APPLICATION),
        .hCursor = LoadCursor(0, IDC_ARROW),
        .hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH),
        .lpszMenuName = 0,
        .lpszClassName = WINDOW_CLASS_NAME,
    };

    if (!::RegisterClass(&wc)) {
      FATALERROR(this, "RegisterClass FAILED");
    }

    _windowStyle = WS_OVERLAPPEDWINDOW;
    if (!OnInitWindow(_rtWindowRect)) {
      _windowStyle &= ~(WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    }

    const INT32 x = _rtWindowRect.left;
    const INT32 y = _rtWindowRect.top;
    _rtWindowRect.bottom -= _rtWindowRect.top;
    _rtWindowRect.right -= _rtWindowRect.left;
    _rtWindowRect.top = 0;
    _rtWindowRect.left = 0;

    if (_rtWindowRect.right < static_cast<LONG>(Resources::MIN_SCREEN_X)) {
      _rtWindowRect.right = Resources::MIN_SCREEN_X;
    }
    if (_rtWindowRect.bottom < static_cast<LONG>(Resources::MIN_SCREEN_Y)) {
      _rtWindowRect.bottom = Resources::MIN_SCREEN_Y;
    }

    if (!::AdjustWindowRect(&_rtWindowRect, _windowStyle, false)) {
      FATALERROR(this, "AdjustWindowRect FAILED");
    }
    _clientOffset.x = abs(_rtWindowRect.left);
    _clientOffset.y = abs(_rtWindowRect.top);

    const INT32 width = _rtWindowRect.right - _rtWindowRect.left;
    const INT32 height = _rtWindowRect.bottom - _rtWindowRect.top;

    _window = ::CreateWindow(WINDOW_CLASS_NAME, caption.c_str(), _windowStyle,
                             CW_USEDEFAULT, CW_USEDEFAULT, width, height, 0, 0,
                             _applicationInstance, this);

    if (!_window) {
      FATALERROR(this, "CreateWindow FAILED");
    }

    if (x || y) {
      const POINT pt{.x = x, .y = y};
      HMONITOR monitor = ::MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);

      MONITORINFO monitorInfo;
      ::memset(&monitorInfo, 0, sizeof(MONITORINFO));
      monitorInfo.cbSize = sizeof(MONITORINFO);
      if (!::GetMonitorInfo(monitor, &monitorInfo)) {
        FATALERROR(this, "GetMonitorInfo failed");
      }

      ::SetWindowPos(
          _window, HWND_NOTOPMOST,
          min(max(x, monitorInfo.rcWork.left), monitorInfo.rcWork.right),
          min(max(y, monitorInfo.rcWork.top), monitorInfo.rcWork.bottom), 0, 0,
          SWP_NOSIZE);
    }

    ::ShowWindow(_window, SW_SHOW);

    if (!::GetWindowRect(_window, &_rtWindowRect)) {
      FATALERROR(this, "GetWindowRect failed");
    }

    InitRawInput();

    LOG("Getting required D3D device capabilities...", MGDF_LOG_LOW);
    _rtDeviceCaps = {.MinFeatureLevel = D3D_FEATURE_LEVEL_12_0,
                     .MinShaderModel = D3D_SHADER_MODEL_6_6};
    GetRequiredDeviceCapabilities(_rtDeviceCaps);

    if (!RTInitD3D(_window)) {
      FATALERROR(this, "Failed to initialize D3D");
    }
  }
}

void D3DAppFramework::InitRawInput() {
  LOG("Initializing Raw Input...", MGDF_LOG_LOW);
  const RAWINPUTDEVICE Rid[2] = {
      {
          .usUsagePage = 0x01,  // desktop input
          .usUsage = 0x02,      // mouse
          .dwFlags = 0,
          .hwndTarget = _window,
      },
      {
          .usUsagePage = 0x01,         // desktop input
          .usUsage = 0x06,             // keyboard
          .dwFlags = RIDEV_NOHOTKEYS,  // disable windows key and other windows
                                       // hotkeys while the game has focus
          .hwndTarget = _window,
      }};

  if (!::RegisterRawInputDevices(Rid, 2, sizeof(Rid[0]))) {
    FATALERROR(this,
               "Failed to register raw input devices for mouse and keyboard");
  }
}

ComObject<ID3D12Device10> D3DAppFramework::RTTryCreateDevice(
    const ComObject<IDXGIAdapter1> &adapter) {
  ComObject<ID3D12Device10> device;
  if (FAILED(::D3D12CreateDevice(adapter, _rtDeviceCaps.MinFeatureLevel,
                                 IID_PPV_ARGS(device.Assign())))) {
    return ComObject<ID3D12Device10>();
  }

  D3D12_FEATURE_DATA_SHADER_MODEL shaderModel{.HighestShaderModel =
                                                  _rtDeviceCaps.MinShaderModel};
  if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL,
                                         &shaderModel, sizeof(shaderModel))) ||
      shaderModel.HighestShaderModel < _rtDeviceCaps.MinShaderModel) {
    LOG("Adapter does not support the required shader model", MGDF_LOG_LOW);
    return ComObject<ID3D12Device10>();
  }
  return device;
}

bool D3DAppFramework::RTInitD3D(const HWND window) {
  LOG("Initializing Direct3D...", MGDF_LOG_LOW);

  _rtFactory = RTCreateDXGIFactory();

  BOOL allowTearing = FALSE;
  if (!_rtFactory || FAILED(_rtFactory->CheckFeatureSupport(
                         DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowTearing,
                         sizeof(allowTearing)))) {
    allowTearing = FALSE;
  }
  _rtAllowTearing = allowTearing == TRUE;

#if defined(DEBUG) || defined(_DEBUG)
  {
    ComObject<ID3D12Debug> debug;
    if (SUCCEEDED(::D3D12GetDebugInterface(IID_PPV_ARGS(debug.Assign())))) {
      debug->EnableDebugLayer();
    }
    ComObject<ID3D12DeviceRemovedExtendedDataSettings1> dredSettings;
    if (SUCCEEDED(
            ::D3D12GetDebugInterface(IID_PPV_ARGS(dredSettings.Assign())))) {
      dredSettings->SetAutoBreadcrumbsEnablement(
          D3D12_DRED_ENABLEMENT_FORCED_ON);
      dredSettings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    }
  }
#endif

  if (!_rtFactory) {
    // use the default adapter to create the device
    _rtD3dDevice = RTTryCreateDevice(ComObject<IDXGIAdapter1>());
    if (!_rtD3dDevice) {
      LOG("Failed to create device with default adapter", MGDF_LOG_ERROR);
      return false;
    }
    // the adapter is still needed for output enumeration, so look it up
    // from the devices LUID with a factory that isn't retained
    ComObject<IDXGIFactory6> factory;
    if (FAILED(::CreateDXGIFactory2(0U, IID_PPV_ARGS(factory.Assign()))) ||
        FAILED(factory->EnumAdapterByLuid(_rtD3dDevice->GetAdapterLuid(),
                                          IID_PPV_ARGS(_rtAdapter.Assign())))) {
      LOG("Failed to get adapter for default device", MGDF_LOG_ERROR);
      return false;
    }
  } else {
    // step through the adapters and ensure we use the best one to create our
    // device
    ComObject<IDXGIAdapter1> adapter;
    SIZE_T bestAdapterMemory = 0;

    char videoCardDescription[128];
    ::SecureZeroMemory(videoCardDescription, sizeof(videoCardDescription));
    DXGI_ADAPTER_DESC1 adapterDesc = {};

    LOG("Enumerating display adapters...", MGDF_LOG_LOW);
    for (INT32 i = 0;
         _rtFactory->EnumAdapters1(i, adapter.Assign()) != DXGI_ERROR_NOT_FOUND;
         i++) {
      adapter->GetDesc1(&adapterDesc);

      if (adapterDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
        LOG("Skipping software adapter", MGDF_LOG_LOW);
        continue;
      }

      size_t length = wcslen(adapterDesc.Description);
#if defined(_DEBUG) || defined(DEBUG)
      size_t stringLength = 0;
      const INT32 error = wcstombs_s(&stringLength, videoCardDescription, 128,
                                     adapterDesc.Description, length);
      _ASSERTE(!error);
#endif

      std::string message(videoCardDescription, videoCardDescription + length);
      message.insert(0, "Attempting to create device for adapter ");
      LOG(message, MGDF_LOG_LOW);

      if (!_rtD3dDevice ||
          adapterDesc.DedicatedVideoMemory > bestAdapterMemory) {
        ComObject<ID3D12Device10> device = RTTryCreateDevice(adapter);
        if (device) {
          bestAdapterMemory = adapterDesc.DedicatedVideoMemory;
          _rtD3dDevice = device;
          _rtAdapter = adapter;
          LOG("Adapter is the best found so far", MGDF_LOG_LOW);
        }
      } else {
        LOG("A better adapter has already been found - Ignoring", MGDF_LOG_LOW);
      }
    }
  }

  if (!_rtD3dDevice) {
    LOG("No adapters found supporting the required D3D feature level and "
        "shader model",
        MGDF_LOG_ERROR);
    return false;
  }

  const D3D12_COMMAND_QUEUE_DESC directDesc{.Type =
                                                D3D12_COMMAND_LIST_TYPE_DIRECT};
  const D3D12_COMMAND_QUEUE_DESC computeDesc{
      .Type = D3D12_COMMAND_LIST_TYPE_COMPUTE};
  const D3D12_COMMAND_QUEUE_DESC copyDesc{.Type = D3D12_COMMAND_LIST_TYPE_COPY};
  if (FAILED(_rtD3dDevice->CreateCommandQueue(
          &directDesc, IID_PPV_ARGS(_rtDirectQueue.Assign()))) ||
      FAILED(_rtD3dDevice->CreateCommandQueue(
          &computeDesc, IID_PPV_ARGS(_rtComputeQueue.Assign()))) ||
      FAILED(_rtD3dDevice->CreateCommandQueue(
          &copyDesc, IID_PPV_ARGS(_rtCopyQueue.Assign())))) {
    FATALERROR(this, "Failed to create D3D12 command queues");
  }

  if (FAILED(_rtD3dDevice->CreateFence(0, D3D12_FENCE_FLAG_NONE,
                                       IID_PPV_ARGS(_rtFrameFence.Assign())))) {
    FATALERROR(this, "Failed to create frame fence");
  }
  _rtFrameOrdinal = 0;
  ::SecureZeroMemory(_rtSlotFence, sizeof(_rtSlotFence));
  _rtFenceEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!_rtFenceEvent) {
    FATALERROR(this, "Failed to create frame fence event");
  }

  const D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc{
      .Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
      .NumDescriptors = BACKBUFFER_COUNT,
  };
  if (FAILED(_rtD3dDevice->CreateDescriptorHeap(
          &rtvHeapDesc, IID_PPV_ARGS(_rtRTVHeap.Assign())))) {
    FATALERROR(this, "Failed to create RTV descriptor heap");
  }
  _rtRTVDescriptorSize = _rtD3dDevice->GetDescriptorHandleIncrementSize(
      D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

  // command list used to clear the backbuffer when the module doesn't draw
  for (UINT32 i = 0; i < FRAMES_IN_FLIGHT; ++i) {
    if (FAILED(_rtD3dDevice->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT,
            IID_PPV_ARGS(_rtClearAllocators[i].Assign())))) {
      FATALERROR(this, "Failed to create clear command allocator");
    }
  }
  if (FAILED(_rtD3dDevice->CreateCommandList(
          0, D3D12_COMMAND_LIST_TYPE_DIRECT, _rtClearAllocators[0], nullptr,
          IID_PPV_ARGS(_rtClearList.Assign())))) {
    FATALERROR(this, "Failed to create clear command list");
  }
  _rtClearList->Close();

  if (!RTCheckForDisplayChanges(window)) {
    return false;
  }
  RTOnInitDevices(_rtD3dDevice, _rtDirectQueue, _rtComputeQueue, _rtCopyQueue,
                  _rtFrameFence);

  RECT windowSize;
  if (!::GetClientRect(window, &windowSize)) {
    FATALERROR(this, "GetClientRect failed");
  }
  RTOnBeforeBackBufferChange();
  _rtCurrentFullScreen =
      RTOnResetSwapChain(_rtSwapDesc, _rtFullscreenSwapDesc, windowSize);
  RTCreateSwapChain(window);
  RTResizeBackBuffer();
  return true;
}

ComObject<IDXGIFactory6> D3DAppFramework::RTCreateDXGIFactory() {
#if defined(DEBUG) || defined(_DEBUG)
  constexpr auto flags = DXGI_CREATE_FACTORY_DEBUG;
#else
  constexpr auto flags = 0U;
#endif
  ComObject<IDXGIFactory6> factory;
  // Visual studio graphics debugger doesn't like it when you create a
  // DXGIFactory2 sometimes - no idea why, but to get it working, you can pass
  // -usedefaultadapter to skip adapter selection and use the default adapter.
  if (!ParameterManager::Instance().HasParameter(
          ParameterConstants::USE_DEFAULT_ADAPTER)) {
    if (FAILED(::CreateDXGIFactory2(flags, IID_PPV_ARGS(factory.Assign())))) {
      FATALERROR(this, "Failed to create IDXGIFactory6");
    }
  }
  return factory;
}

void D3DAppFramework::RTLogDeviceRemoved() {
  if (!_rtD3dDevice) {
    return;
  }
  const HRESULT reason = _rtD3dDevice->GetDeviceRemovedReason();
  LOG("Device removed! DXGI_ERROR code " << reason, MGDF_LOG_ERROR);

#if defined(DEBUG) || defined(_DEBUG)
  ComObject<ID3D12DeviceRemovedExtendedData> dred;
  if (SUCCEEDED(_rtD3dDevice->QueryInterface<ID3D12DeviceRemovedExtendedData>(
          dred.Assign()))) {
    D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT breadcrumbs = {};
    if (SUCCEEDED(dred->GetAutoBreadcrumbsOutput(&breadcrumbs))) {
      auto node = breadcrumbs.pHeadAutoBreadcrumbNode;
      while (node) {
        const UINT32 completed =
            node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0;
        LOG("DRED breadcrumb: completed " << completed << " of "
                                          << node->BreadcrumbCount
                                          << " ops on command list",
            MGDF_LOG_ERROR);
        node = node->pNext;
      }
    }
    D3D12_DRED_PAGE_FAULT_OUTPUT pageFault = {};
    if (SUCCEEDED(dred->GetPageFaultAllocationOutput(&pageFault))) {
      LOG("DRED page fault VA: " << pageFault.PageFaultVA, MGDF_LOG_ERROR);
    }
  }
#endif
}

void D3DAppFramework::RTPrepareToReinitD3D() {
  RTLogDeviceRemoved();

  _awaitingD3DReset.store(true);
  RTOnBeforeDeviceReset();
  RTUninitD3D();
}

void D3DAppFramework::RTWaitForFenceValue(UINT64 value) {
  if (!_rtFrameFence || _rtFrameFence->GetCompletedValue() >= value) {
    return;
  }
  if (SUCCEEDED(_rtFrameFence->SetEventOnCompletion(value, _rtFenceEvent))) {
    ::WaitForSingleObject(_rtFenceEvent, INFINITE);
  }
}

void D3DAppFramework::RTWaitForGPUIdle() {
  if (!_rtFrameFence || !_rtDirectQueue) {
    return;
  }
  const UINT64 idleValue = ++_rtFrameOrdinal;
  if (SUCCEEDED(_rtDirectQueue->Signal(_rtFrameFence, idleValue))) {
    RTWaitForFenceValue(idleValue);
  }
}

void D3DAppFramework::RTUninitD3D() {
  LOG("Cleaning up Direct3D resources...", MGDF_LOG_LOW);

  RTWaitForGPUIdle();

  if (_rtSwapChain && _rtCurrentFullScreen.ExclusiveMode) {
    BOOL fullscreen = false;
    if (FAILED(_rtSwapChain->GetFullscreenState(&fullscreen, nullptr)) &&
        fullscreen) {
      // d3d has to be in windowed mode to cleanup correctly
      _rtSwapChain->SetFullscreenState(false, nullptr);
    }
  }

  RTReleaseBackBuffers();
  _rtClearList.Clear();
  for (auto &allocator : _rtClearAllocators) {
    allocator.Clear();
  }
  _rtRTVHeap.Clear();
  _rtSwapChain.Clear();
  _rtFactory.Clear();
  _rtFrameFence.Clear();
  if (_rtFenceEvent) {
    ::CloseHandle(_rtFenceEvent);
    _rtFenceEvent = nullptr;
  }
  _rtFrameOrdinal = 0;
  ::SecureZeroMemory(_rtSlotFence, sizeof(_rtSlotFence));
  _rtDirectQueue.Clear();
  _rtComputeQueue.Clear();
  _rtCopyQueue.Clear();
  _rtAdapter.Clear();

  if (_rtD3dDevice) {
#if defined(_DEBUG)
    ComObject<ID3D12DebugDevice> debug;
    const bool failed =
        FAILED(_rtD3dDevice->QueryInterface<ID3D12DebugDevice>(debug.Assign()));
#endif
    _rtD3dDevice.Clear();
#if defined(_DEBUG)
    if (!failed) {
      debug->ReportLiveDeviceObjects(D3D12_RLDO_DETAIL |
                                     D3D12_RLDO_IGNORE_INTERNAL);
    }
#endif
  }
}

bool D3DAppFramework::RTCheckForDisplayChanges(const HWND window) {
  if (!_rtAdapter) {
    LOG("No adapter available to enumerate outputs", MGDF_LOG_ERROR);
    return false;
  }

  UINT i = 0;
  ComObject<IDXGIOutput> currentOutput;
  ComObject<IDXGIOutput6> bestOutput;
  ComObject<IDXGIOutput6> primaryOutput;
  float bestIntersectArea = -1;

  const auto displayModeFormats = RTOnBeforeEnumerateDisplayModes();

  // the best matching output is the one with the largest intersection area
  // with the app window
  LOG("Checking outputs to find best match for current window...",
      MGDF_LOG_HIGH);
  while (_rtAdapter->EnumOutputs(i, currentOutput.Assign()) !=
         DXGI_ERROR_NOT_FOUND) {
    // Get the rectangle bounds of current output
    DXGI_OUTPUT_DESC desc;
    if (FAILED(currentOutput->GetDesc(&desc))) {
      FATALERROR(this, "Failed to get description from output " << i);
    }
    const RECT r = desc.DesktopCoordinates;
    const int bx1 = r.left;
    const int by1 = r.top;
    const int bx2 = r.right;
    const int by2 = r.bottom;

    RECT windowRect;
    if (!::GetWindowRect(window, &windowRect)) {
      FATALERROR(this, "GetWindowRect failed");
    }

    const int intersectArea = ComputeIntersectionArea(
        windowRect.left, windowRect.top, windowRect.right, windowRect.bottom,
        bx1, by1, bx2, by2);
    if (intersectArea > bestIntersectArea) {
      LOG("Found matching output ([" << bx1 << "," << by1 << "]->[" << bx2
                                     << "," << by2 << "]) for current window (["
                                     << windowRect.left << "," << windowRect.top
                                     << "]->[" << windowRect.right << ","
                                     << windowRect.bottom << "])...",
          MGDF_LOG_HIGH);
      bestOutput = currentOutput.As<IDXGIOutput6>();
      bestIntersectArea = static_cast<float>(intersectArea);
    }

    if (i == 0) {
      primaryOutput = currentOutput.As<IDXGIOutput6>();
    }

    ++i;
  }

  if (!bestOutput || !primaryOutput) {
    LOG("No outputs found", MGDF_LOG_ERROR);
    return false;
  }

  DXGI_OUTPUT_DESC1 primaryDesc;
  if (FAILED(primaryOutput->GetDesc1(&primaryDesc))) {
    FATALERROR(
        this,
        "Failed to get description from primary output overlapping window");
  }

  UINT32 maxSDRAdaptorModes = 0U;
  primaryOutput->GetDisplayModeList1(displayModeFormats.first, 0,
                                     &maxSDRAdaptorModes, nullptr);

  UINT32 maxHDRAdaptorModes = 0U;
  if (primaryDesc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
    LOG("Primary output supports HDR", MGDF_LOG_LOW);
    primaryOutput->GetDisplayModeList1(displayModeFormats.second, 0,
                                       &maxHDRAdaptorModes, nullptr);
  }

  std::vector<DXGI_MODE_DESC1> primaryModes(
      static_cast<size_t>(maxSDRAdaptorModes) +
      static_cast<size_t>(maxHDRAdaptorModes));

  // get all valid modes for the outputs supported
  if (FAILED(primaryOutput->GetDisplayModeList1(displayModeFormats.first, 0,
                                                &maxSDRAdaptorModes,
                                                primaryModes.data())) ||
      (maxHDRAdaptorModes > 0U &&
       FAILED(primaryOutput->GetDisplayModeList1(
           displayModeFormats.second, 0, &maxHDRAdaptorModes,
           primaryModes.data() + maxSDRAdaptorModes)))) {
    LOG("Failed to get mode lists from adapter", MGDF_LOG_ERROR);
    return false;
  }

  primaryModes.erase(
      std::remove_if(
          primaryModes.begin(), primaryModes.end(),
          [](const DXGI_MODE_DESC1 &mode) {
            return mode.Scaling != DXGI_MODE_SCALING_UNSPECIFIED ||
                   mode.Stereo ||  // Stereo adapters not currently supported
                   mode.Width < Resources::MIN_SCREEN_X ||
                   mode.Height < Resources::MIN_SCREEN_Y;
          }),
      primaryModes.end());

  DXGI_OUTPUT_DESC1 currentDesc;
  if (FAILED(bestOutput->GetDesc1(&currentDesc))) {
    FATALERROR(this,
               "Failed to get description from output overlapping window");
  }

  MONITORINFOEXW monitorInfo{};
  monitorInfo.cbSize = sizeof(MONITORINFOEXW);
  ::GetMonitorInfoW(currentDesc.Monitor, &monitorInfo);

  ULONG currentSDRWhiteLevel = 1000U;

  // get additional info from the monitor that DXGI doesn't provide
  // such as the SDR reference white level and DPI
  for (LONG result = ERROR_INSUFFICIENT_BUFFER;
       result == ERROR_INSUFFICIENT_BUFFER;) {
    uint32_t pathElements, modeElements;
    if (::GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathElements,
                                      &modeElements) != ERROR_SUCCESS) {
      break;
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> pathInfos(pathElements);
    std::vector<DISPLAYCONFIG_MODE_INFO> modeInfos(modeElements);
    result = ::QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathElements,
                                  pathInfos.data(), &modeElements,
                                  modeInfos.data(), nullptr);
    if (result == ERROR_SUCCESS) {
      pathInfos.resize(pathElements);

      for (auto &path : pathInfos) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME deviceName = {
            .header = {.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,
                       .size = sizeof(DISPLAYCONFIG_SOURCE_DEVICE_NAME),
                       .adapterId = path.sourceInfo.adapterId,
                       .id = path.sourceInfo.id}};
        // check if this path matches the output we are interested in
        if ((::DisplayConfigGetDeviceInfo(&deviceName.header) ==
             ERROR_SUCCESS) &&
            (::wcscmp(monitorInfo.szDevice, deviceName.viewGdiDeviceName) ==
             0)) {
          // query the reference SDR white level
          DISPLAYCONFIG_SDR_WHITE_LEVEL whiteLevel = {
              .header = {.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL,
                         .size = sizeof(DISPLAYCONFIG_SDR_WHITE_LEVEL),
                         .adapterId = path.targetInfo.adapterId,
                         .id = path.targetInfo.id}};
          if (::DisplayConfigGetDeviceInfo(&whiteLevel.header) ==
              ERROR_SUCCESS) {
            currentSDRWhiteLevel = whiteLevel.SDRWhiteLevel;
          }
        }
      }
    }
  }

  const UINT currentDPI = ::GetDpiForWindow(window);

  LOG("Current display changed (HDR: "
          << (currentDesc.ColorSpace ==
                      DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                  ? "true"
                  : "false")
          << ", DPI: " << currentDPI
          << ", SDRWhiteLevel: " << currentSDRWhiteLevel << ")",
      MGDF_LOG_LOW);

  RTOnDisplayChange(currentDesc, currentDPI, currentSDRWhiteLevel,
                    primaryModes);
  return true;
}

void D3DAppFramework::RTReinitD3D(const HWND window) {
  constexpr int maxRetries = 5;
  constexpr int retryDelayMs = 1000;
  for (int attempt = 0; attempt <= maxRetries; ++attempt) {
    if (attempt > 0) {
      LOG("D3D reinit attempt " << (attempt + 1) << " of " << (maxRetries + 1)
                                << "...",
          MGDF_LOG_LOW);
      RTUninitD3D();
      ::Sleep(retryDelayMs);
    }
    if (RTInitD3D(window)) {
      RTOnDeviceReset();
      return;
    }
  }
  FATALERROR(this, "Failed to reinitialize D3D after multiple attempts");
}

bool D3DAppFramework::RTAllowTearing() {
  return (
      _rtAllowTearing && !RTVSyncEnabled() &&
      !(_rtCurrentFullScreen.FullScreen && _rtCurrentFullScreen.ExclusiveMode));
}

void D3DAppFramework::RTCreateSwapChain(const HWND window) {
  if (RTAllowTearing()) {
    _rtSwapDesc.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
  }

  // ensure everything referencing the old swapchain is cleaned up
  RTWaitForGPUIdle();
  RTReleaseBackBuffers();
  _rtSwapChain.Clear();

  // don't use the member _rtFactory as that may have been created later
  // and isn't associated with the d3d device
  ComObject<IDXGIFactory2> factory;
  if (FAILED(_rtAdapter->GetParent(IID_PPV_ARGS(factory.Assign())))) {
    FATALERROR(this, "Unable to acquire IDXGIFactory2 from IDXGIAdapter");
  }

  LOG("Creating swapchain...", MGDF_LOG_LOW);
  ComObject<IDXGISwapChain1> swapChain;
  if (FAILED(factory->CreateSwapChainForHwnd(_rtDirectQueue, window,
                                             &_rtSwapDesc, nullptr, nullptr,
                                             swapChain.Assign()))) {
    FATALERROR(this, "Failed to create swap chain");
  }
  _rtSwapChain = swapChain.As<IDXGISwapChain3>();
  if (!_rtSwapChain) {
    FATALERROR(this, "Failed to acquire IDXGISwapChain3");
  }

  if (_rtSwapDesc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) {
    _rtFrameWaitableObject = _rtSwapChain->GetFrameLatencyWaitableObject();
  } else {
    _rtFrameWaitableObject = nullptr;
  }
  RTOnSwapChainCreated(_rtSwapChain);

  if (FAILED(factory->MakeWindowAssociation(
          window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES))) {
    FATALERROR(this, "Failed to disable alt-enter");
  }
}

void D3DAppFramework::RTReleaseBackBuffers() {
  for (auto &buffer : _rtBackBuffers) {
    buffer.Clear();
  }
}

D3D12_CPU_DESCRIPTOR_HANDLE D3DAppFramework::RTGetRTVHandle(
    UINT32 index) const {
  D3D12_CPU_DESCRIPTOR_HANDLE handle =
      _rtRTVHeap->GetCPUDescriptorHandleForHeapStart();
  handle.ptr += static_cast<SIZE_T>(index) * _rtRTVDescriptorSize;
  return handle;
}

void D3DAppFramework::RTResizeBackBuffer() {
  // all in flight frames must be complete before the swapchain buffers can
  // be released and resized
  RTWaitForGPUIdle();
  RTReleaseBackBuffers();

  LOG("Setting backbuffer to " << _rtSwapDesc.Width << "x"
                               << _rtSwapDesc.Height,
      MGDF_LOG_MEDIUM);

  const HRESULT result = _rtSwapChain->ResizeBuffers(
      BACKBUFFER_COUNT, _rtSwapDesc.Width, _rtSwapDesc.Height,
      DXGI_FORMAT_UNKNOWN, _rtSwapDesc.Flags);

  if (result == DXGI_ERROR_DEVICE_REMOVED ||
      result == DXGI_ERROR_DEVICE_RESET) {
    RTPrepareToReinitD3D();
    return;
  } else if (FAILED(result)) {
    FATALERROR(this, "Failed to resize swapchain buffers");
  }

  for (UINT32 i = 0; i < BACKBUFFER_COUNT; ++i) {
    if (FAILED(_rtSwapChain->GetBuffer(
            i, IID_PPV_ARGS(_rtBackBuffers[i].Assign())))) {
      FATALERROR(this, "Failed to get swapchain buffer");
    }
    _rtD3dDevice->CreateRenderTargetView(_rtBackBuffers[i], nullptr,
                                         RTGetRTVHandle(i));
  }
  _rtBackBufferDesc = _rtBackBuffers[0]->GetDesc();

  RTOnBackBufferChange();
}

void D3DAppFramework::RTBeginFrame() {
  const UINT64 ordinal = _rtFrameOrdinal + 1;
  const UINT32 slot = static_cast<UINT32>(ordinal % FRAMES_IN_FLIGHT);
  const UINT64 completed = _rtFrameFence->GetCompletedValue();
  // don't get more than FRAMES_IN_FLIGHT frames ahead of the GPU
  if (completed < _rtSlotFence[slot]) {
    RTWaitForFenceValue(_rtSlotFence[slot]);
  }

  const UINT32 backBufferIndex = _rtSwapChain->GetCurrentBackBufferIndex();
  _rtFrameInfo = MGDFFrameInfo{
      .FrameOrdinal = ordinal,
      .CompletedOrdinal = completed,
      .FrameSlot = slot,
      .FramesInFlight = FRAMES_IN_FLIGHT,
      .BackBufferIndex = backBufferIndex,
      .BackBuffer = _rtBackBuffers[backBufferIndex],
      .BackBufferRTV = RTGetRTVHandle(backBufferIndex),
      .BackBufferDesc = _rtBackBufferDesc,
  };
}

void D3DAppFramework::RTFallbackClear() {
  const auto &allocator = _rtClearAllocators[_rtFrameInfo.FrameSlot];
  if (FAILED(allocator->Reset()) ||
      FAILED(_rtClearList->Reset(allocator, nullptr))) {
    return;
  }

  D3D12_RESOURCE_BARRIER barrier{
      .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
      .Transition = {.pResource = _rtFrameInfo.BackBuffer,
                     .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                     .StateBefore = D3D12_RESOURCE_STATE_PRESENT,
                     .StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET}};
  _rtClearList->ResourceBarrier(1, &barrier);

  const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};  // RGBA
  _rtClearList->ClearRenderTargetView(_rtFrameInfo.BackBufferRTV, black, 0,
                                      nullptr);

  std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
  _rtClearList->ResourceBarrier(1, &barrier);

  if (SUCCEEDED(_rtClearList->Close())) {
    ID3D12CommandList *lists[] = {_rtClearList};
    _rtDirectQueue->ExecuteCommandLists(1, lists);
  }
}

bool D3DAppFramework::RTPresent() {
  const HRESULT result =
      _rtSwapChain->Present(RTVSyncEnabled() ? 1 : 0,
                            RTAllowTearing() ? DXGI_PRESENT_ALLOW_TEARING : 0);

  if (result == DXGI_ERROR_DEVICE_REMOVED ||
      result == DXGI_ERROR_DEVICE_RESET) {
    RTPrepareToReinitD3D();
    return false;
  } else if (FAILED(result)) {
    FATALERROR(this, "Direct3d Present1 failed");
  }
  return true;
}

void D3DAppFramework::PushRTMessage(
    DisplayChangeType type,
    std::function<void(DisplayChangeMessage &)> genMessage) {
  std::lock_guard lock(_displayChangeMutex);
  auto message = &(_pendingDisplayChanges.empty()
                       ? _pendingDisplayChanges.emplace_back(type)
                       : _pendingDisplayChanges.back());
  if (message->Type != type) {
    message = &_pendingDisplayChanges.emplace_back(type);
  }
  if (genMessage) {
    genMessage(*message);
  }
}

bool D3DAppFramework::PopRTMessage(
    std::optional<DisplayChangeMessage> &message) {
  std::lock_guard<std::mutex> lock(_displayChangeMutex);
  if (!_pendingDisplayChanges.empty()) {
    message = _pendingDisplayChanges.front();
    _pendingDisplayChanges.pop_front();
    return true;
  }
  return false;
}

void D3DAppFramework::QueueResetDevice() { _awaitingD3DReset.store(false); }

void D3DAppFramework::CloseWindow() {
  LOG("Sending WM_CLOSE message...", MGDF_LOG_HIGH);
  _internalShutDown = true;
  ::PostMessage(_window, WM_CLOSE, 0, 0);
}

INT32 D3DAppFramework::Run() {
  // if the window or d3d has not been initialised, quit with an error
  if (!_window && !_rtD3dDevice) {
    return -1;
  }

  std::atomic_flag runSimThread;
  _runRenderThread.test_and_set();

  // run the simulation in its own thread
  std::thread simThread([this, &runSimThread]() {
    runSimThread.test_and_set();

    LOG("Starting sim thread...", MGDF_LOG_LOW);
    while (runSimThread.test_and_set()) {
      STOnUpdateSim();
    }
    LOG("Stopping sim thread...", MGDF_LOG_LOW);
  });

  // run the renderer in its own thread
  _renderThread = std::make_unique<std::thread>(
      [this](const HWND window, const DWORD windowStyle) {
        LOG("Starting render thread...", MGDF_LOG_LOW);
        RTOnBeforeFirstDraw();

        while (_runRenderThread.test_and_set()) {
          const bool awaitingReset = _awaitingD3DReset.load();
          if (awaitingReset) {
            // waiting for the module to signal that its cleaned up all
            // its D3D resources and is ready for a device reset
            ::Sleep(100);
            continue;
          }

          if (!_rtD3dDevice) {
            if (!awaitingReset) {
              LOG("Reinitializing D3D after Device Reset...", MGDF_LOG_MEDIUM);
              RTReinitD3D(window);
            } else {
              continue;
            }
          } else {
            const auto dxgiFactoryIsCurrent =
                !_rtFactory || _rtFactory->IsCurrent();
            if (!dxgiFactoryIsCurrent) {
              LOG("DXGI factory is no longer current, recreating...",
                  MGDF_LOG_LOW);
              _rtFactory = RTCreateDXGIFactory();
            }

            // get the most recent display change message (if any)
            std::optional<DisplayChangeMessage> displayChange;
            if (PopRTMessage(displayChange) || !dxgiFactoryIsCurrent) {
              if (!RTCheckForDisplayChanges(window)) {
                LOG("Failed to check for display changes, will retry later",
                    MGDF_LOG_LOW);
              }
            }

            // for window moves and resizes that don't result
            // in a fullscreen presentation, record the window
            // size so that restore to/from fullscreen works and
            // the window size is recorded for next startup
            if (displayChange &&
                (displayChange->Type == DC_WINDOW_MOVE ||
                 displayChange->Type == DC_WINDOW_RESIZE) &&
                !_rtCurrentFullScreen.FullScreen) {
              if (!::GetWindowRect(window, &_rtWindowRect)) {
                FATALERROR(this, "GetWindowRect failed");
              }
            }

            // a window event may have triggered a resize event.
            if (displayChange && (displayChange->Type == DC_WINDOW_RESIZE ||
                                  displayChange->Type == DC_WINDOW_MAXIMIZE)) {
              LOG("Resizing...", MGDF_LOG_MEDIUM);
              _rtSwapDesc.Width = displayChange->Point.x;
              _rtSwapDesc.Height = displayChange->Point.y;
              RTOnBeforeBackBufferChange();
              RTOnResize(_rtSwapDesc.Width, _rtSwapDesc.Height);
              RTResizeBackBuffer();
            } else if (RTIsBackBufferChangePending()) {
              // the game logic step may force the device to reset, so lets
              // check
              LOG("Module has scheduled a backbuffer change...", MGDF_LOG_LOW);

              RECT windowSize;
              if (!::GetClientRect(window, &windowSize)) {
                FATALERROR(this, "GetClientRect failed");
              }

              RTOnBeforeBackBufferChange();
              const MGDFFullScreenDesc newFullScreen = RTOnResetSwapChain(
                  _rtSwapDesc, _rtFullscreenSwapDesc, windowSize);

              if (_rtSwapChain && _rtCurrentFullScreen.ExclusiveMode) {
                // clean up the old swap chain, then recreate it with the new
                // settings
                BOOL fullscreen = false;
                if (FAILED(_rtSwapChain->GetFullscreenState(&fullscreen,
                                                            nullptr))) {
                  FATALERROR(this, "GetFullscreenState failed");
                }
                if (fullscreen) {
                  LOG("Switching from exclusive fullscreen to windowed mode",
                      MGDF_LOG_LOW);
                  // d3d has to be in windowed mode to cleanup correctly
                  if (FAILED(
                          _rtSwapChain->SetFullscreenState(false, nullptr))) {
                    FATALERROR(this, "SetFullscreenState failed");
                  }
                }
              }
              _rtCurrentFullScreen = newFullScreen;

              if (!newFullScreen.ExclusiveMode) {
                // switch to fullscreen-borderless
                if (newFullScreen.FullScreen) {
                  LOG("Setting fullscreen-borderless mode", MGDF_LOG_LOW);
                  if (!::SetWindowLongW(
                          window, GWL_STYLE,
                          WS_OVERLAPPEDWINDOW &
                              ~(WS_CAPTION | WS_SYSMENU | WS_THICKFRAME |
                                WS_MINIMIZEBOX | WS_MAXIMIZEBOX))) {
                    FATALERROR(this, "SetWindowLongW failed");
                  }
                  HMONITOR hMonitor =
                      ::MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
                  MONITORINFOEX monitorInfo = {};
                  monitorInfo.cbSize = sizeof(MONITORINFOEX);
                  if (!::GetMonitorInfo(hMonitor, &monitorInfo)) {
                    FATALERROR(this, "GetMonitorInfo failed");
                  }
                  if (!::SetWindowPos(window, HWND_TOP,
                                      monitorInfo.rcMonitor.left,
                                      monitorInfo.rcMonitor.top,
                                      monitorInfo.rcMonitor.right -
                                          monitorInfo.rcMonitor.left,
                                      monitorInfo.rcMonitor.bottom -
                                          monitorInfo.rcMonitor.top,
                                      SWP_FRAMECHANGED | SWP_NOACTIVATE)) {
                    FATALERROR(this, "SetWindowPos failed");
                  }
                  ::ShowWindow(window, SW_MAXIMIZE);
                } else {
                  LOG("Setting windowed mode", MGDF_LOG_LOW);
                  if (!::SetWindowLong(window, GWL_STYLE, windowStyle)) {
                    FATALERROR(this, "SetWindowLong failed");
                  }
                  if (!::SetWindowPos(window, HWND_NOTOPMOST,
                                      _rtWindowRect.left, _rtWindowRect.top,
                                      _rtWindowRect.right - _rtWindowRect.left,
                                      _rtWindowRect.bottom - _rtWindowRect.top,
                                      SWP_FRAMECHANGED | SWP_NOACTIVATE)) {
                    FATALERROR(this, "SetWindowPos failed");
                  }
                  ::ShowWindow(window, SW_NORMAL);
                }
              }
              RTCreateSwapChain(window);

              // reset the swap chain to fullscreen if it was previously
              // fullscreen or if this backbuffer change was for a toggle from
              // windowed to fullscreen
              if (newFullScreen.FullScreen && newFullScreen.ExclusiveMode) {
                // exclusive fullscreen is only supported on the primary
                // output so we need to fetch that before restoring the
                // fullscreen state
                LOG("Switching to exclusive fullscreen on primary output",
                    MGDF_LOG_LOW);
                ComObject<IDXGIOutput> primary;
                if (FAILED(_rtAdapter->EnumOutputs(0, primary.Assign()))) {
                  FATALERROR(this, "Failed to get primary output");
                }
                if (FAILED(_rtSwapChain->SetFullscreenState(true, primary))) {
                  FATALERROR(this,
                             "SetFullscreenState failed on primary output");
                }
              }
              RTResizeBackBuffer();
            }
          }

          if (!_minimized.load() && _rtD3dDevice) {
            if (_rtFrameWaitableObject) {
              const DWORD wait =
                  ::WaitForSingleObjectEx(_rtFrameWaitableObject, 1000, true);
              if (wait == WAIT_ABANDONED || wait == WAIT_TIMEOUT ||
                  wait == WAIT_FAILED) {
                LOG("Failed to wait on FrameWaitableObject", MGDF_LOG_ERROR);
              }
            }

            RTBeginFrame();

            // the module receives the backbuffer in PRESENT state and must
            // return it to PRESENT state. If it didn't draw, clear the
            // backbuffer so we don't present stale garbage
            if (!RTOnDraw()) {
              RTFallbackClear();
            }

            // any system overlay is drawn after all module and fallback
            // clear work has been submitted, but before the frame is
            // presented
            RTOnBeforePresent();

            if (RTPresent()) {
              RTOnAfterPresent();

              const UINT64 signalled = _rtFrameInfo.FrameOrdinal;
              if (FAILED(_rtDirectQueue->Signal(_rtFrameFence, signalled))) {
                RTPrepareToReinitD3D();
              } else {
                _rtSlotFence[_rtFrameInfo.FrameSlot] = signalled;
                _rtFrameOrdinal = signalled;
              }
            }
          }
        }
        LOG("Stopping render thread...", MGDF_LOG_LOW);
      },
      _window, _windowStyle);

  MSG msg{
      .message = WM_NULL,
  };
  LOG("Starting input loop...", MGDF_LOG_LOW);

  // deal with any windows messages on the main thread, this allows us
  // to ensure that any user input is handled with as little latency as
  // possible independent of the update rate for the sim and render threads.
  bool runMainThread = true;
  while (runMainThread) {
    Sleep(1);
    ProcessRawInput();
    const bool hasFocus = GetForegroundWindow() == _window;
    while (
        !hasFocus
            // process all messages to ensure waking up reliably
            ? ::PeekMessage(&msg, _window, 0, 0, PM_REMOVE)
            // only process non WM_INPUT messages as WM_INPUT is handled
            // above by GetRawInputBuffer
            : (::PeekMessage(&msg, _window, 0, WM_INPUT - 1, PM_REMOVE) != 0 ||
               ::PeekMessage(&msg, _window, WM_INPUT + 1, (UINT)-1,
                             PM_REMOVE) != 0)) {
      if (msg.message == WM_QUIT) {
        runMainThread = false;
        break;
      }
      ::TranslateMessage(&msg);
      ::DispatchMessage(&msg);
    }
  }

  LOG("Stopping input loop...", MGDF_LOG_LOW);

  runSimThread.clear();
  simThread.join();

  return (int)msg.wParam;
}

void D3DAppFramework::ProcessRawInput() {
  UINT minRawInputBufferSize = 0U;
  if (GetRawInputBuffer(NULL, &minRawInputBufferSize, sizeof(RAWINPUTHEADER)) !=
      0) {
    FATALERROR(this,
               "GetRawInputBuffer failed. Error code: " << GetLastError());
  }
  const UINT rawInputBufferSize = std::min<UINT>(
      minRawInputBufferSize * RAWINPUT_QUEUE_SIZE, MAX_RAWINPUT_BUFFER_SIZE);
  if (_rawInputBuffer.size() < rawInputBufferSize) {
    _rawInputBuffer.resize(rawInputBufferSize);
  }

  UINT numEvents = 0U;
  do {
    UINT currentRawInputBufferSize = static_cast<UINT>(_rawInputBuffer.size());
    numEvents =
        GetRawInputBuffer((RAWINPUT *)_rawInputBuffer.data(),
                          &currentRawInputBufferSize, sizeof(RAWINPUTHEADER));
    if (numEvents == -1) {
      FATALERROR(this,
                 "GetRawInputBuffer failed. Error code: " << GetLastError());
    }

    RAWINPUT *currentRawInput = (RAWINPUT *)_rawInputBuffer.data();
    UINT i = 0;
    OnRawInput([&i, &currentRawInput, numEvents]() -> RAWINPUT * {
      if (i++ >= numEvents) {
        return nullptr;
      }
      RAWINPUT *current = currentRawInput;
      currentRawInput = NEXTRAWINPUTBLOCK(currentRawInput);
      return current;
    });
  } while (numEvents > 0);
}

LRESULT D3DAppFramework::MsgProc(HWND hwnd, UINT32 msg, WPARAM wParam,
                                 LPARAM lParam) {
  switch (msg) {
    // handle player mouse input
    case WM_MOUSEMOVE: {
      const INT32 x = GET_X_LPARAM(lParam);
      const INT32 y = GET_Y_LPARAM(lParam);
      OnMouseInput(x, y);
      return 0;
    }

    case WM_DPICHANGED:
      // unlike a Windows GUI app we don't want to resize the window if the
      // DPI changes as we want to respect the resolution selected by the user
      // for performance reasons but we do want to notify the module of the
      // change so it can adjust its rendering of text and other elements that
      // are DPI sensitive
    case WM_DISPLAYCHANGE: {
      PushRTMessage(DC_DISPLAY_CHANGE);
      return 0;
    }

    // WM_SIZE is sent when the user resizes the window.
    case WM_SIZE:
      if (wParam == SIZE_MINIMIZED) {
        _minimized.store(true);
      } else if (wParam == SIZE_MAXIMIZED) {
        _minimized.store(false);
        PushRTMessage(DC_WINDOW_MAXIMIZE, [lParam](auto &message) {
          message.Point = POINT{
              .x = LOWORD(lParam),
              .y = HIWORD(lParam),
          };
        });
      } else if (wParam == SIZE_RESTORED) {
        // Restored is any resize that is not a minimize or maximize.
        // For example, restoring the window to its default size
        // after a minimize or maximize, or from dragging the resize
        // bars.
        bool exp = true;
        if (_resizing.get()) {
          // Track, but don't resize until the user has finished resizing
          _resizing->x = LOWORD(lParam);
          _resizing->y = HIWORD(lParam);
        } else if (!_rtSwapChain ||
                   _minimized.compare_exchange_strong(exp, false)) {
          // If we are just starting up and haven't initialized d3d yet, or we
          // are simply restoring the window view without changing the size
        } else {
          PushRTMessage(DC_WINDOW_RESIZE, [lParam](auto &message) {
            message.Point = POINT{
                .x = LOWORD(lParam),
                .y = HIWORD(lParam),
            };
          });
        }
      }
      return 0;

    // WM_EXITSIZEMOVE is sent when the user grabs the resize bars.
    case WM_ENTERSIZEMOVE:
      _resizing = std::make_unique<POINT>();
      return 0;

    // Here we reset everything based on the new window dimensions.
    case WM_EXITSIZEMOVE:
      if (_resizing && _resizing->x && _resizing->y) {
        PushRTMessage(DC_WINDOW_RESIZE, [this](auto &message) {
          message.Point = *_resizing.get();
        });
      }
      _resizing.reset();
      return 0;

    // Don't allow window sizes smaller than the min required screen
    // resolution
    case WM_GETMINMAXINFO: {
      PMINMAXINFO info = (PMINMAXINFO)lParam;
      info->ptMinTrackSize.x = Resources::MIN_SCREEN_X;
      info->ptMinTrackSize.y = Resources::MIN_SCREEN_Y;
      return 0;
    }

    case WM_MOVE: {
      if (!_rtCurrentFullScreen.FullScreen) {
        OnMoveWindow((int)(short)LOWORD(lParam) - _clientOffset.x,
                     (int)(short)HIWORD(lParam) - _clientOffset.y);
        PushRTMessage(DC_WINDOW_MOVE);
      }
      return 0;
    }

    // WM_CLOSE is sent when the user presses the 'X' button in the
    // caption bar menu, when the host schedules a shutdown
    case WM_CLOSE:
      if (_internalShutDown) {
        if (_renderThread) {
          // make sure we stop rendering before disposing of the window
          _runRenderThread.clear();
          _renderThread->join();
        }
        // if we triggered this, then shut down
        DestroyWindow(_window);
      } else {
        // otherwise just inform the rest of the system that
        // it should shut down ASAP, but give it time to shut down cleanly
        OnExternalClose();
      }
      return 0;

    // WM_DESTROY is sent when the window is being destroyed.
    case WM_DESTROY:
      // NULL out window so that the message loop can find the WM_QUIT message
      // as it won't be associated with a window
      _window = NULL;
      ::PostQuitMessage(0);
      return 0;

    // Don't beep when we alt-enter.
    case WM_MENUCHAR:
      return MAKELRESULT(0, MNC_CLOSE);

    case WM_SETCURSOR: {
      if (LOWORD(lParam) == HTCLIENT) {
        if (OnHideCursor()) {
          return TRUE;
        }
      }
    }
      [[fallthrough]];

    default:
      return OnHandleMessage(hwnd, msg, wParam, lParam);
  }
}

}  // namespace core
}  // namespace MGDF
