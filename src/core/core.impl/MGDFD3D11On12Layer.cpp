#include "StdAfx.h"

#include "MGDFD3D11On12Layer.hpp"

#include "../common/MGDFLoggerImpl.hpp"

#if defined(_DEBUG)
#define new new (_NORMAL_BLOCK, __FILE__, __LINE__)
#pragma warning(disable : 4291)
#endif

namespace MGDF {
namespace core {

D3D11On12Layer::D3D11On12Layer()
    : _activeIndex(0), _inDraw(false), _unsupportedFormatLogged(false) {}

HRESULT D3D11On12Layer::RTInit(
    const ComObject<ID3D12Device10> &device,
    const ComObject<ID3D12CommandQueue> &directQueue) {
  LOG("Creating D3D11On12 device for D2D interop...", MGDF_LOG_LOW);

  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#if defined(DEBUG) || defined(_DEBUG)
  flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

  IUnknown *queues[] = {directQueue};
  HRESULT result = ::D3D11On12CreateDevice(device, flags, nullptr, 0, queues, 1,
                                           0, _d3d11Device.Assign(),
                                           _d3d11Context.Assign(), nullptr);
#if defined(DEBUG) || defined(_DEBUG)
  if (FAILED(result)) {
    // the D3D11 debug layer may not be installed
    flags &= ~D3D11_CREATE_DEVICE_DEBUG;
    result = ::D3D11On12CreateDevice(device, flags, nullptr, 0, queues, 1, 0,
                                     _d3d11Device.Assign(),
                                     _d3d11Context.Assign(), nullptr);
  }
#endif
  if (FAILED(result)) {
    LOG("Unable to create D3D11On12 device", MGDF_LOG_ERROR);
    return result;
  }

  if (FAILED(_d3d11Device->QueryInterface<ID3D11On12Device>(
          _d3d11On12Device.Assign()))) {
    RTReset();
    LOG("Unable to acquire ID3D11On12Device", MGDF_LOG_ERROR);
    return E_FAIL;
  }

  const D2D1_FACTORY_OPTIONS options{
#if defined(DEBUG) || defined(_DEBUG)
      .debugLevel = D2D1_DEBUG_LEVEL_INFORMATION
#else
      .debugLevel = D2D1_DEBUG_LEVEL_NONE
#endif
  };

  ComObject<IDXGIDevice> dxgiDevice;
  if (FAILED(::D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, options,
                                 _d2dFactory.Assign())) ||
      FAILED(_d3d11Device->QueryInterface<IDXGIDevice>(dxgiDevice.Assign())) ||
      FAILED(_d2dFactory->CreateDevice(dxgiDevice, _d2dDevice.Assign())) ||
      FAILED(_d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,
                                             _d2dContext.Assign()))) {
    RTReset();
    LOG("Unable to create D2D device context over D3D11On12 device",
        MGDF_LOG_ERROR);
    return E_FAIL;
  }
  return S_OK;
}

HRESULT D3D11On12Layer::RTBeginDraw(
    const ComObject<ID3D12Device10> &device,
    const ComObject<ID3D12CommandQueue> &directQueue,
    const MGDFFrameInfo &frame, UINT dpi, ID2D1DeviceContext **context) {
  if (!context) {
    return E_POINTER;
  }
  if (_inDraw || !device || !directQueue || !frame.BackBuffer) {
    return E_FAIL;
  }

  if (!_d3d11On12Device) {
    const HRESULT result = RTInit(device, directQueue);
    if (FAILED(result)) {
      return result;
    }
  }

  if (_backBuffers.size() <= frame.BackBufferIndex) {
    _backBuffers.resize(static_cast<size_t>(frame.BackBufferIndex) + 1);
  }
  auto &entry = _backBuffers[frame.BackBufferIndex];
  const FLOAT dpiF = static_cast<FLOAT>(dpi);
  if (entry.Source != frame.BackBuffer || entry.Dpi != dpiF) {
    entry = {};

    const D3D11_RESOURCE_FLAGS resourceFlags{.BindFlags =
                                                 D3D11_BIND_RENDER_TARGET};
    if (FAILED(_d3d11On12Device->CreateWrappedResource(
            frame.BackBuffer, &resourceFlags, D3D12_RESOURCE_STATE_PRESENT,
            D3D12_RESOURCE_STATE_PRESENT,
            IID_PPV_ARGS(entry.Wrapped.Assign())))) {
      LOG("Unable to create wrapped 11on12 backbuffer resource",
          MGDF_LOG_ERROR);
      return E_FAIL;
    }

    ComObject<IDXGISurface> surface;
    if (FAILED(entry.Wrapped->QueryInterface<IDXGISurface>(surface.Assign()))) {
      entry = {};
      LOG("Unable to acquire IDXGISurface from wrapped backbuffer resource",
          MGDF_LOG_ERROR);
      return E_FAIL;
    }

    const D2D1_BITMAP_PROPERTIES1 properties{
        .pixelFormat = {.format = frame.BackBufferDesc.Format,
                        .alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED},
        .dpiX = dpiF,
        .dpiY = dpiF,
        .bitmapOptions =
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
    };
    if (FAILED(_d2dContext->CreateBitmapFromDxgiSurface(
            surface, &properties, entry.Bitmap.Assign()))) {
      entry = {};
      if (!_unsupportedFormatLogged) {
        _unsupportedFormatLogged = true;
        LOG("D2D does not support backbuffer format "
                << frame.BackBufferDesc.Format
                << " - D2D drawing will be unavailable",
            MGDF_LOG_ERROR);
      }
      return E_NOTIMPL;
    }

    entry.Source = frame.BackBuffer;
    entry.Dpi = dpiF;
  }

  ID3D11Resource *resources[] = {entry.Wrapped};
  _d3d11On12Device->AcquireWrappedResources(resources, 1);
  _d2dContext->SetTarget(entry.Bitmap);
  _d2dContext->BeginDraw();
  _activeIndex = frame.BackBufferIndex;
  _inDraw = true;
  _d2dContext.AddRawRef(context);
  return S_OK;
}

HRESULT D3D11On12Layer::RTEndDraw() {
  if (!_inDraw) {
    return E_FAIL;
  }
  const HRESULT result = _d2dContext->EndDraw();
  _d2dContext->SetTarget(nullptr);

  ID3D11Resource *resources[] = {_backBuffers[_activeIndex].Wrapped};
  _d3d11On12Device->ReleaseWrappedResources(resources, 1);
  // submits the D2D work to the direct queue, queue-ordered ahead of the
  // frameworks Present
  _d3d11Context->Flush();
  _inDraw = false;
  return result;
}

void D3D11On12Layer::RTReleaseBackBuffers() {
  _ASSERTE(!_inDraw);
  if (_d2dContext) {
    _d2dContext->SetTarget(nullptr);
  }
  _backBuffers.clear();
  if (_d3d11Context) {
    // drop 11on12's deferred references to the backbuffers before the
    // swapchain is resized or destroyed
    _d3d11Context->ClearState();
    _d3d11Context->Flush();
  }
}

void D3D11On12Layer::RTReset() {
  RTReleaseBackBuffers();
  _d2dContext.Clear();
  _d2dDevice.Clear();
  _d2dFactory.Clear();
  _d3d11On12Device.Clear();
  _d3d11Context.Clear();
  _d3d11Device.Clear();
  _inDraw = false;
  _unsupportedFormatLogged = false;
}

}  // namespace core
}  // namespace MGDF
