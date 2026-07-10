#pragma once

#include <MGDF/MGDF.h>
#include <d3d11on12.h>

#include <MGDF/ComObject.hpp>
#include <vector>

namespace MGDF {
namespace core {

// lazily created D3D11On12/D2D interop stack allowing D2D content to be
// drawn over the current backbuffer. All methods must be called on the
// render thread, and drawing may only begin after all D3D12 command lists
// for the frame have been submitted (the backbuffer must be in the PRESENT
// state)
class D3D11On12Layer {
 public:
  D3D11On12Layer();

  HRESULT RTBeginDraw(const ComObject<ID3D12Device10> &device,
                      const ComObject<ID3D12CommandQueue> &directQueue,
                      const MGDFFrameInfo &frame, UINT dpi,
                      ID2D1DeviceContext **context);
  HRESULT RTEndDraw();

  // wrapped backbuffer resources must be released before the swapchain
  // buffers can be resized or recreated
  void RTReleaseBackBuffers();
  // releases all resources, including device level objects
  void RTReset();

 private:
  HRESULT RTInit(const ComObject<ID3D12Device10> &device,
                 const ComObject<ID3D12CommandQueue> &directQueue);

  struct BackBufferEntry {
    ID3D12Resource *Source = nullptr;
    FLOAT Dpi = 0.0f;
    ComObject<ID3D11Resource> Wrapped;
    ComObject<ID2D1Bitmap1> Bitmap;
  };

  ComObject<ID3D11Device> _d3d11Device;
  ComObject<ID3D11DeviceContext> _d3d11Context;
  ComObject<ID3D11On12Device> _d3d11On12Device;
  ComObject<ID2D1Factory1> _d2dFactory;
  ComObject<ID2D1Device> _d2dDevice;
  ComObject<ID2D1DeviceContext> _d2dContext;
  std::vector<BackBufferEntry> _backBuffers;
  UINT32 _activeIndex;
  bool _inDraw;
  bool _unsupportedFormatLogged;
};

}  // namespace core
}  // namespace MGDF
