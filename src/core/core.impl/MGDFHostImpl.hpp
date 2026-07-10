#pragma once

#include <MGDF/MGDF.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <sstream>

#include "../audio/MGDFSoundManagerComponent.hpp"
#include "../input/MGDFInputManagerComponent.hpp"
#include "../network/MGDFNetworkManagerComponent.hpp"
#include "../storage/MGDFStorageFactoryComponent.hpp"
#include "../vfs/MGDFReadOnlyVirtualFileSystemComponent.hpp"
#include "MGDFD3D11On12Layer.hpp"
#include "MGDFDebugImpl.hpp"
#include "MGDFGameImpl.hpp"
#include "MGDFHostMetrics.hpp"
#include "MGDFModuleFactory.hpp"
#include "MGDFRenderSettingsManagerImpl.hpp"
#include "MGDFSaveManagerImpl.hpp"
#include "MGDFStatisticsManagerImpl.hpp"
#include "MGDFTimer.hpp"

namespace MGDF {
namespace core {

struct HostComponents {
  std::shared_ptr<storage::IStorageFactoryComponent> Storage;
  std::shared_ptr<network::INetworkManagerComponent> Network;
  ComObject<input::IInputManagerComponent> Input;
  ComObject<audio::ISoundManagerComponent> Sound;
  ComObject<vfs::IReadOnlyVirtualFileSystemComponent> VFS;
};

/**
 reference implementation of the Host interfaces
\author gcconner
*/
class Host : public IMGDFRenderHost, public IMGDFSimHost {
 public:
  static HRESULT TryCreate(ComObject<Game> game, HostComponents &components,
                           ComObject<Host> &host);

  Host(ComObject<Game> game, HostComponents &components);
  virtual ~Host(void);

  // handler callbacks
  typedef std::function<void(void)>
      ShutDownFunction;  // shutDown callback function signature
  typedef std::function<void(void)>
      DeviceResetFunction;  // shutDown callback function signature
  typedef std::function<void(const std::string &, const std::string &)>
      FatalErrorFunction;  // fatal error callback function signature

  void SetShutDownHandler(const ShutDownFunction handler);
  void SetDeviceResetHandler(const DeviceResetFunction handler);
  void SetFatalErrorHandler(const FatalErrorFunction handler);

  void STCreateModule();
  void STUpdate(double simulationTime, HostMetrics &stats);
  void STDisposeModule();

  void RTBeforeFirstDraw();
  void RTSetDevices(const ComObject<ID3D12Device10> &device,
                    const ComObject<ID3D12CommandQueue> &directQueue,
                    const ComObject<ID3D12CommandQueue> &computeQueue,
                    const ComObject<ID3D12CommandQueue> &copyQueue,
                    UINT32 framesInFlight);
  void RTSetFrameFence(const ComObject<ID3D12Fence> &fence);
  void RTSetCurrentFrame(const MGDFFrameInfo &frame);
  void RTSetBackBufferDescription(const D3D12_RESOURCE_DESC &desc);
  bool RTDraw(double alpha);
  void RTAfterPresent();
  void RTBeforeBackBufferChange();
  void RTBackBufferChange();
  void RTBeforeDeviceReset();
  void RTDeviceReset();
  void RTShutDown();

  void GetRequiredDeviceCapabilities(MGDFDeviceCapabilities &caps);
  ComObject<RenderSettingsManager> GetRenderSettingsImpl();
  ComObject<input::IInputManagerComponent> GetInputManagerImpl();
  ComObject<Debug> GetDebugImpl();

  // IUnknown methods
  ULONG AddRef() final;
  ULONG Release() final;
  HRESULT QueryInterface(REFIID riid, void **ppvObject) final;

  // ILogger methods
  void _stdcall SetLoggingLevel(MGDFLogLevel level) final;
  MGDFLogLevel __stdcall GetLoggingLevel() final;
  void __stdcall Log(const char *sender, const char *message,
                     MGDFLogLevel level) final;

  // ICommonHost methods
  void __stdcall FatalError(const char *, const char *) final;
  void __stdcall GetRenderSettings(IMGDFRenderSettingsManager **settings) final;
  void __stdcall GetTimer(IMGDFTimer **timer) final;
  const MGDFVersion *__stdcall GetMGDFVersion() final;
  void _stdcall GetDebug(IMGDFDebug **debug) final;
  void __stdcall GetVFS(IMGDFReadOnlyVirtualFileSystem **vfs) final;
  void __stdcall GetWorkingVFS(IMGDFWriteableVirtualFileSystem **vfs) final;
  void __stdcall QueueDeviceReset() final;

  // ISimHost methods
  void __stdcall QueueShutDown() final;
  void __stdcall GetSaves(IMGDFSaveManager **saves) final;
  void __stdcall GetSound(IMGDFSoundManager **sound) final;
  void __stdcall GetStatistics(IMGDFStatisticsManager **statistics) final;
  void __stdcall GetGame(IMGDFGame **game) final;
  void __stdcall GetInput(IMGDFInputManager **manager) final;
  void __stdcall ShutDown() final;

  // ICommonHost methods
  void __stdcall GetD3D12Device(ID3D12Device10 **device) final;

  // IRenderHost methods
  void __stdcall GetDirectQueue(ID3D12CommandQueue **queue) final;
  void __stdcall GetComputeQueue(ID3D12CommandQueue **queue) final;
  void __stdcall GetCopyQueue(ID3D12CommandQueue **queue) final;
  void __stdcall GetCurrentFrame(MGDFFrameInfo *info) final;
  void __stdcall GetFrameFence(ID3D12Fence **fence) final;
  void __stdcall GetBackBufferDescription(D3D12_RESOURCE_DESC *desc) final;
  HRESULT __stdcall CreateGPUCounter(IMGDFMetric *metric,
                                     IMGDFGPUCounter **counter) final;
  HRESULT __stdcall BeginD2DDraw(ID2D1DeviceContext **context) final;
  HRESULT __stdcall EndD2DDraw() final;

  HRESULT __stdcall CreateCPUCounter(IMGDFMetric *metric,
                                     IMGDFPerformanceCounter **counter) final;

  HRESULT __stdcall CreateCounterMetric(const small *name,
                                        const small *description,
                                        IMGDFMetric **metric) final;
  HRESULT __stdcall CreateGaugeMetric(const small *name,
                                      const small *description,
                                      IMGDFMetric **metric) final;
  HRESULT __stdcall CreateHistogramMetric(const small *name,
                                          const small *description,
                                          const double *buckets,
                                          const UINT64 bucketCount,
                                          IMGDFMetric **metric) final;
  HRESULT __stdcall CreateHttpRequest(const small *url,
                                      IMGDFHttpClientRequest **request) final;
  HRESULT __stdcall CreateHttpRequestGroup(
      IMGDFHttpClientRequestGroup **request) final;
  HRESULT __stdcall CreateWebSocket(const small *url,
                                    IMGDFWebSocket **socket) final;
  HRESULT __stdcall CreateWebServer(unsigned int port, const small *socketPath,
                                    IMGDFWebServer **server) final;

 private:
  HRESULT Init();
  template <typename T>
  HRESULT CreateMetric(const small *name, IMGDFMetric **metric,
                       std::function<T *()> metricFactory) {
    std::lock_guard lock(_metricMutex);
    auto found = _metrics.find(name);
    if (found == _metrics.end()) {
      found = _metrics.insert(std::make_pair(name, metricFactory())).first;
    }
    auto com = MakeComFromPtr<IMGDFMetric>(found->second);
    com.AddRawRef(metric);
    return S_OK;
  }

  void ClearWorkingDirectory();

  ComObject<IMGDFModule> _module;  // the currently executing module
  std::unique_ptr<ModuleFactory> _moduleFactory;

  std::shared_ptr<storage::IStorageFactoryComponent> _storage;
  std::shared_ptr<network::INetworkManagerComponent> _network;
  ComObject<SaveManager> _saves;
  ComObject<input::IInputManagerComponent> _input;
  ComObject<audio::ISoundManagerComponent> _sound;
  ComObject<vfs::IReadOnlyVirtualFileSystemComponent> _vfs;
  ComObject<IMGDFWriteableVirtualFileSystem> _workingVfs;
  ComObject<Debug> _debugOverlay;
  ComObject<Game> _game;
  ComObject<Timer> _timer;
  GPUCounterManager _gpuCounters;
  ComObject<RenderSettingsManager> _renderSettings;
  ComObject<StatisticsManager> _stats;

  ComObject<ID3D12Device10> _d3d12Device;
  ComObject<ID3D12CommandQueue> _directQueue;
  ComObject<ID3D12CommandQueue> _computeQueue;
  ComObject<ID3D12CommandQueue> _copyQueue;
  ComObject<ID3D12Fence> _frameFence;
  MGDFFrameInfo _currentFrame;
  D3D12_RESOURCE_DESC _backBufferDesc;
  D3D11On12Layer _d3d11On12;

  std::mutex _mutex;
  MGDFVersion _version;
  std::atomic<bool> _shutdownQueued;
  std::atomic<ULONG> _references;
  mutable std::atomic<bool> _showDebug;

  std::mutex _metricMutex;
  HostMetricsServer _metricsServer;
  std::unordered_map<std::string, MetricBase *> _metrics;

  // event callbacks
  ShutDownFunction _shutDownHandler;
  DeviceResetFunction _deviceResetHandler;
  FatalErrorFunction _fatalErrorHandler;
};

}  // namespace core
}  // namespace MGDF