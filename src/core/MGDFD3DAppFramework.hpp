#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>

#include <MGDF/ComObject.hpp>
#include <atomic>
#include <functional>
#include <list>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace MGDF {
namespace core {

enum DisplayChangeType {
  DC_WINDOW_MOVE,
  DC_WINDOW_RESIZE,
  DC_WINDOW_MAXIMIZE,
  DC_DISPLAY_CHANGE,
};

struct DisplayChangeMessage {
  DisplayChangeMessage(DisplayChangeType type) : Type(type), Point({}) {}
  DisplayChangeType Type;
  POINT Point;
};

constexpr UINT32 BACKBUFFER_COUNT = 3U;
constexpr UINT32 FRAMES_IN_FLIGHT = 2U;

class D3DAppFramework {
 public:
  D3DAppFramework(HINSTANCE hInstance);
  virtual ~D3DAppFramework();

  void InitWindow(const std::string &caption);
  LRESULT MsgProc(HWND hwnd, UINT32 msg, WPARAM wParam, LPARAM lParam);
  INT32 Run();

 protected:
  virtual std::pair<DXGI_FORMAT, DXGI_FORMAT>
  RTOnBeforeEnumerateDisplayModes() = 0;
  virtual void RTOnBeforeFirstDraw() = 0;
  virtual void RTOnBeforeDeviceReset() = 0;
  virtual void RTOnDeviceReset() = 0;
  virtual void RTOnInitDevices(
      const ComObject<ID3D12Device10> &d3dDevice,
      const ComObject<ID3D12CommandQueue> &directQueue,
      const ComObject<ID3D12CommandQueue> &computeQueue,
      const ComObject<ID3D12CommandQueue> &copyQueue,
      const ComObject<ID3D12Fence> &frameFence) = 0;
  virtual void RTOnBeforeBackBufferChange() = 0;
  virtual void RTOnBackBufferChange() = 0;
  virtual MGDFFullScreenDesc RTOnResetSwapChain(
      DXGI_SWAP_CHAIN_DESC1 &, DXGI_SWAP_CHAIN_FULLSCREEN_DESC &,
      const RECT &windowSize) = 0;
  virtual void RTOnSwapChainCreated(ComObject<IDXGISwapChain3> &swapchain) = 0;
  virtual void RTOnDisplayChange(
      const DXGI_OUTPUT_DESC1 &currentOutputDesc, UINT currentDPI,
      ULONG currentSDRWhiteLevel,
      const std::vector<DXGI_MODE_DESC1> &primaryOutputModes) = 0;
  virtual void RTOnResize(UINT32 width, UINT32 height) = 0;
  virtual bool RTVSyncEnabled() const = 0;
  virtual bool RTOnDraw() = 0;
  virtual void RTOnBeforePresent() = 0;
  virtual void RTOnAfterPresent() = 0;
  virtual bool RTIsBackBufferChangePending() = 0;

  virtual void STOnUpdateSim() = 0;

  virtual bool OnInitWindow(RECT &windowSize) = 0;
  virtual void OnExternalClose() = 0;
  virtual void OnMouseInput(INT32 x, INT32 y) = 0;
  virtual void OnRawInput(std::function<RAWINPUT *()> getInput) = 0;
  virtual LRESULT OnHandleMessage(HWND hwnd, UINT32 msg, WPARAM wParam,
                                  LPARAM lParam) = 0;
  virtual void OnMoveWindow(INT32 x, INT32 y) = 0;
  virtual bool OnHideCursor() = 0;
  virtual void GetRequiredDeviceCapabilities(MGDFDeviceCapabilities &caps) = 0;
  virtual void FatalError(const char *sender, const char *message) = 0;

  const MGDFFrameInfo &RTGetFrameInfo() const { return _rtFrameInfo; }
  const D3D12_RESOURCE_DESC &RTGetBackBufferDesc() const {
    return _rtBackBufferDesc;
  }

  void CloseWindow();
  void QueueResetDevice();

 private:
  ComObject<IDXGIFactory6> RTCreateDXGIFactory();
  bool RTInitD3D(const HWND window);
  ComObject<ID3D12Device10> RTTryCreateDevice(
      const ComObject<IDXGIAdapter1> &adapter);
  void RTPrepareToReinitD3D();
  void RTReinitD3D(const HWND window);
  void RTUninitD3D();
  void RTCreateSwapChain(const HWND window);
  void RTSetExclusiveFullscreen();
  void ApplyWindowMode(const HWND window, bool fullScreenBorderless);
  void RTReleaseBackBuffers();
  void RTResizeBackBuffer();
  bool RTAllowTearing();
  bool RTCheckForDisplayChanges(const HWND window);
  void RTWaitForGPUIdle();
  void RTWaitForFenceValue(UINT64 value);
  void RTBeginFrame();
  void RTFallbackClear();
  bool RTPresent();
  void RTLogDeviceRemoved();
  D3D12_CPU_DESCRIPTOR_HANDLE RTGetRTVHandle(UINT32 index) const;

  void InitRawInput();
  void ProcessRawInput();
  void PushRTMessage(
      DisplayChangeType type,
      std::function<void(DisplayChangeMessage &)> genMessage = nullptr);
  bool PopRTMessage(std::optional<DisplayChangeMessage> &message);

  // Render thread variables
  ComObject<ID3D12Device10> _rtD3dDevice;
  ComObject<IDXGIAdapter1> _rtAdapter;
  ComObject<ID3D12CommandQueue> _rtDirectQueue;
  ComObject<ID3D12CommandQueue> _rtComputeQueue;
  ComObject<ID3D12CommandQueue> _rtCopyQueue;
  ComObject<IDXGISwapChain3> _rtSwapChain;
  ComObject<IDXGIFactory6> _rtFactory;
  ComObject<ID3D12DescriptorHeap> _rtRTVHeap;
  ComObject<ID3D12Resource> _rtBackBuffers[BACKBUFFER_COUNT];
  ComObject<ID3D12Fence> _rtFrameFence;
  ComObject<ID3D12CommandAllocator> _rtClearAllocators[FRAMES_IN_FLIGHT];
  ComObject<ID3D12GraphicsCommandList> _rtClearList;
  HANDLE _rtFenceEvent;
  UINT64 _rtFrameOrdinal;
  UINT64 _rtSlotFence[FRAMES_IN_FLIGHT];
  UINT _rtRTVDescriptorSize;
  MGDFFrameInfo _rtFrameInfo;
  D3D12_RESOURCE_DESC _rtBackBufferDesc;
  MGDFDeviceCapabilities _rtDeviceCaps;
  DXGI_SWAP_CHAIN_DESC1 _rtSwapDesc;
  DXGI_SWAP_CHAIN_FULLSCREEN_DESC _rtFullscreenSwapDesc;
  HANDLE _rtFrameWaitableObject;
  MGDFFullScreenDesc _rtCurrentFullScreen;
  bool _rtAllowTearing;
  RECT _rtWindowRect;

  // shared variables
  std::mutex _displayChangeMutex;
  std::list<DisplayChangeMessage> _pendingDisplayChanges;
  std::atomic_bool _minimized, _awaitingD3DReset;
  std::atomic_flag _runRenderThread;

  // Non-render thread variables
  std::unique_ptr<std::thread> _renderThread;
  HINSTANCE _applicationInstance;
  HWND _window;
  DWORD _windowStyle;
  POINT _clientOffset;
  std::unique_ptr<POINT> _resizing;
  bool _internalShutDown;
  std::vector<BYTE> _rawInputBuffer;
};

}  // namespace core
}  // namespace MGDF
