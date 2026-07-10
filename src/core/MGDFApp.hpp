#pragma once

#include <dwrite_1.h>

#include "MGDFD3DAppFramework.hpp"
#include "MGDFFrameLimiter.hpp"
#include "core.impl/MGDFHostImpl.hpp"
#include "core.impl/MGDFHostMetrics.hpp"
#include "core.impl/MGDFTextStream.hpp"

namespace MGDF {
namespace core {

class MGDFApp : public D3DAppFramework {
 public:
  MGDFApp(ComObject<Host> &host, HINSTANCE hInstance);
  virtual ~MGDFApp();

 protected:
  std::pair<DXGI_FORMAT, DXGI_FORMAT> RTOnBeforeEnumerateDisplayModes() final;
  void RTOnInitDevices(const ComObject<ID3D12Device10> &d3dDevice,
                       const ComObject<ID3D12CommandQueue> &directQueue,
                       const ComObject<ID3D12CommandQueue> &computeQueue,
                       const ComObject<ID3D12CommandQueue> &copyQueue,
                       const ComObject<ID3D12Fence> &frameFence) final;
  MGDFFullScreenDesc RTOnResetSwapChain(DXGI_SWAP_CHAIN_DESC1 &,
                                        DXGI_SWAP_CHAIN_FULLSCREEN_DESC &,
                                        const RECT &windowSize) final;
  void RTOnSwapChainCreated(ComObject<IDXGISwapChain3> &swapchain) final;
  void RTOnResize(UINT32 width, UINT32 height) final;
  bool RTIsBackBufferChangePending() final;
  bool RTVSyncEnabled() const final;
  void RTOnBeforeBackBufferChange() final;
  void RTOnBackBufferChange() final;
  void RTOnBeforeDeviceReset() final;
  void RTOnDeviceReset() final;
  void RTOnBeforeFirstDraw() final;
  void RTOnDisplayChange(
      const DXGI_OUTPUT_DESC1 &currentOutputDesc, UINT currentDPI,
      ULONG currentSDRWhiteLevel,
      const std::vector<DXGI_MODE_DESC1> &primaryOutputModes) final;
  bool RTOnDraw() final;
  void RTOnBeforePresent() final;
  void RTOnAfterPresent() final;

  void STOnUpdateSim() final;

  void GetRequiredDeviceCapabilities(MGDFDeviceCapabilities &caps) final;
  bool OnInitWindow(RECT &windowSize) final;
  bool OnHideCursor() final;
  LRESULT OnHandleMessage(HWND hwnd, UINT32 msg, WPARAM wParam,
                          LPARAM lParam) final;
  void OnExternalClose() final;
  void OnRawInput(std::function<RAWINPUT *()> input) final;
  void OnMouseInput(INT32 x, INT32 y) final;
  void OnMoveWindow(INT32 x, INT32 y) final;

  void FatalError(const char *sender, const char *message) final;

 private:
  void RTDrawSystemOverlay();
  void RTInitDirectWrite();
  void RTInitBrushes();

  bool _stInitialized;
  std::unique_ptr<FrameLimiter> _stFrameLimiter;
  LARGE_INTEGER _stEnd;

  std::unique_ptr<FrameLimiter> _rtFrameLimiter;
  LARGE_INTEGER _rtStart;
  LARGE_INTEGER _rtActiveEnd;
  ULONG _sdrReferenceWhiteLevel;
  ComObject<ID2D1DeviceContext> _rtD2dContext;
  ComObject<ID2D1SolidColorBrush> _rtWhiteBrush;
  ComObject<ID2D1SolidColorBrush> _rtBlackBrush;
  ComObject<IDWriteFactory1> _rtDWriteFactory;
  ComObject<IDWriteTextFormat> _rtTextFormat;
  std::unique_ptr<TextStream> _rtTextStream;
  ComObject<IDWriteTextLayout> _rtTextLayout;
  DWRITE_TEXT_METRICS _rtTextMetrics;

  ComObject<Host> _host;
  ComObject<IMGDFGame> _game;
  ComObject<IMGDFTimer> _timer;
  ComObject<RenderSettingsManager> _settings;
  HostMetrics _metrics;
  std::atomic_flag _awaitFrame;
};

}  // namespace core
}  // namespace MGDF
