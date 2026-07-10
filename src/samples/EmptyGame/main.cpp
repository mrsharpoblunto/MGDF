#include "StdAfx.h"

#include "Module.hpp"

#if defined(_DEBUG)
#define new new (_NORMAL_BLOCK, __FILE__, __LINE__)
#endif

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call,
                      LPVOID lpReserved) {
  return TRUE;
}

// specify to the framework what kind of d3d device capabilities we require.
// This export is optional, if omitted the host defaults to feature level
// 12_0 and shader model 6_6
extern "C" __declspec(dllexport) UINT64
GetRequiredDeviceCapabilities(MGDFDeviceCapabilities *caps) {
  caps->MinFeatureLevel = D3D_FEATURE_LEVEL_12_0;
  caps->MinShaderModel = D3D_SHADER_MODEL_6_6;
  return 0;
}

// create a module instance when requested by the host
extern "C" __declspec(dllexport) HRESULT GetModule(IMGDFModule **module) {
  auto m = MGDF::MakeCom<Module>();
  m.AddRawRef(module);
  return S_OK;
}

// register custom archive handlers
extern "C" __declspec(dllexport) HRESULT GetCustomArchiveHandlers(
    IMGDFArchiveHandler **list, UINT64 *length, IMGDFLogger *logger) {
  *length = 0;
  return S_OK;
}