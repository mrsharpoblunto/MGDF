#pragma once

namespace MGDF {
namespace core {

class MGDFVersionInfo {
 public:
  virtual ~MGDFVersionInfo(){};
  static const char *MGDF_VERSION();
  // 2: DirectX 12 module interface (D3D12 device/queues/frame fence,
  // timestamp GPU counters, D3D11On12 D2D, RTAfterPresent) - not ABI
  // compatible with the DX11 interface version 1
  static const INT32 MGDF_INTERFACE_VERSION = 2;
};

}  // namespace core
}  // namespace MGDF