#include "StdAfx.h"

#include <MGDF/MGDF.h>

#include "FakeArchiveHandler.hpp"
#include "Module.hpp"

#if defined(_DEBUG)
#define new new (_NORMAL_BLOCK, __FILE__, __LINE__)
#endif

BOOL APIENTRY DllMain(HMODULE const hModule, DWORD const ul_reason_for_call,
                      LPVOID const lpReserved) {
  std::ignore = lpReserved;
  std::ignore = ul_reason_for_call;
  std::ignore = hModule;
  return TRUE;
}

// create module instances as they are requested by the framework
extern "C" __declspec(dllexport) HRESULT GetModule(IMGDFModule **module) {
  auto m = MGDF::MakeCom<MGDF::Test::Module>();
  m.AddRawRef(module);
  return S_OK;
}

// specify to the framework what kind of d3d device features we want/require
extern "C" __declspec(dllexport) UINT64
GetRequiredDeviceCapabilities(MGDFDeviceCapabilities *caps) {
  caps->MinFeatureLevel = D3D_FEATURE_LEVEL_12_0;
  caps->MinShaderModel = D3D_SHADER_MODEL_6_6;
  return 0;
}

// register custom archive handlers
extern "C" __declspec(dllexport) HRESULT GetCustomArchiveHandlers(
    IMGDFArchiveHandler **list, UINT64 *length, IMGDFLogger *logger) {
  *length = 1;
  if (!list) {
    return S_OK;
  }

  if (*length >= 1) {
    auto handler = MGDF::MakeCom<MGDF::Test::FakeArchiveHandler>(logger);
    handler.AddRawRef(list);
    return S_OK;
  }
  return E_FAIL;
}