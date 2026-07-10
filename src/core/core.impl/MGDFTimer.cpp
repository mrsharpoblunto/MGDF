#include "StdAfx.h"

#include "MGDFTimer.hpp"

#include <map>

#include "../common/MGDFLoggerImpl.hpp"

#if defined(_DEBUG)
#define new new (_NORMAL_BLOCK, __FILE__, __LINE__)
#endif

namespace MGDF {
namespace core {

/** ------------CPU counter ---------*/
CPUPerformanceCounterScope::CPUPerformanceCounterScope(
    CPUPerformanceCounter *counter, std::map<std::string, std::string> &tags)
    : _counter(counter), _tags(std::move(tags)) {
  QueryPerformanceCounter(&_start);
}
CPUPerformanceCounterScope::~CPUPerformanceCounterScope() {
  LARGE_INTEGER newTime;
  QueryPerformanceCounter(&newTime);

  const LONGLONG diff =
      newTime.QuadPart - min(_start.QuadPart, newTime.QuadPart);
  _counter->RecordSample((double)diff / _counter->_frequency.QuadPart, _tags);
}

CPUPerformanceCounter::~CPUPerformanceCounter() { _timer.RemoveCounter(this); }

CPUPerformanceCounter::CPUPerformanceCounter(IMGDFMetric *metric, Timer &timer,
                                             LARGE_INTEGER frequency)
    : CounterBase(metric), _timer(timer), _frequency(frequency) {}

void CPUPerformanceCounter::GetMetric(IMGDFMetric **metric) {
  _metric.AddRawRef(metric);
}

HRESULT CPUPerformanceCounter::Begin(const MGDFTags *tags,
                                     IMGDFPerformanceCounterScope **scope) {
  auto tagMap = MapTags(tags);
  auto newScope = MakeCom<CPUPerformanceCounterScope>(this, tagMap);
  newScope.AddRawRef(scope);
  return S_OK;
}

/** ------------GPU counter ---------*/

GPUPerformanceCounterScope::GPUPerformanceCounterScope(
    ID3D12GraphicsCommandList *list, ID3D12QueryHeap *heap,
    UINT32 endQueryIndex)
    : _list(MakeComFromPtr<ID3D12GraphicsCommandList>(list)),
      _heap(MakeComFromPtr<ID3D12QueryHeap>(heap)),
      _endQueryIndex(endQueryIndex) {}

GPUPerformanceCounterScope::~GPUPerformanceCounterScope() {
  _list->EndQuery(_heap, D3D12_QUERY_TYPE_TIMESTAMP, _endQueryIndex);
}

GPUPerformanceCounter::~GPUPerformanceCounter() {
  _manager.RemoveCounter(this);
}

GPUPerformanceCounter::GPUPerformanceCounter(IMGDFMetric *metric,
                                             GPUCounterManager &manager)
    : CounterBase(metric), _manager(manager) {}

HRESULT GPUPerformanceCounter::Begin(const MGDFTags *tags,
                                     ID3D12GraphicsCommandList *list,
                                     IMGDFPerformanceCounterScope **scope) {
  if (!list) return E_FAIL;
  auto tagMap = MapTags(tags);
  return _manager.BeginScope(this, tagMap, list, scope);
}

/** ------------GPU counter manager ---------*/

GPUCounterManager::GPUCounterManager()
    : _frequency(0U), _currentSlot(0U), _recording(false) {}

GPUCounterManager::~GPUCounterManager() {
  if (_counters.size()) {
    LOG("GPUCounterManager still has " << _counters.size()
                                       << " live references",
        MGDF_LOG_ERROR);
  }
  RTResetInternal();
}

HRESULT GPUCounterManager::CreateGPUCounter(IMGDFMetric *metric,
                                            IMGDFGPUCounter **counter) {
  if (!metric) return E_FAIL;
  auto c = MakeCom<GPUPerformanceCounter>(metric, *this);

  std::lock_guard<std::mutex> lock(_countersMutex);
  _counters.insert(c);
  c.AddRawRef(counter);
  return S_OK;
}

HRESULT GPUCounterManager::BeginScope(GPUPerformanceCounter *counter,
                                      std::map<std::string, std::string> &tags,
                                      ID3D12GraphicsCommandList *list,
                                      IMGDFPerformanceCounterScope **scope) {
  std::shared_lock<std::shared_mutex> lock(_frameMutex);
  if (!_recording || _currentSlot >= _slots.size()) {
    return E_FAIL;
  }

  auto &slot = *_slots[_currentSlot];
  const UINT32 index = slot.NextPair.fetch_add(1U);
  if (index >= MaxTimestampPairs) {
    if (!_loggedExhausted.test_and_set()) {
      LOG("GPU timer query heap exhausted - dropping samples", MGDF_LOG_HIGH);
    }
    return E_FAIL;
  }

  list->EndQuery(slot.Heap, D3D12_QUERY_TYPE_TIMESTAMP, index * 2U);
  auto &pending = slot.Pending[index];
  pending.Counter = MakeComFromPtr<GPUPerformanceCounter>(counter);
  pending.Tags = std::move(tags);

  auto newScope =
      MakeCom<GPUPerformanceCounterScope>(list, slot.Heap, index * 2U + 1U);
  newScope.AddRawRef(scope);
  return S_OK;
}

void GPUCounterManager::RTInitFromDevice(
    const ComObject<ID3D12Device10> &device,
    const ComObject<ID3D12CommandQueue> &directQueue, UINT32 framesInFlight) {
  _ASSERTE(device);
  _ASSERTE(directQueue);
  _ASSERTE(framesInFlight > 0);

  std::lock_guard<std::shared_mutex> lock(_frameMutex);
  RTResetInternal();

  UINT64 frequency = 0U;
  if (FAILED(directQueue->GetTimestampFrequency(&frequency)) || !frequency) {
    LOG("GPU timestamp frequency unavailable - GPU timers disabled",
        MGDF_LOG_ERROR);
    return;
  }

  LOG("Initializing GPU Timers...", MGDF_LOG_LOW);
  const D3D12_QUERY_HEAP_DESC heapDesc{
      .Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP,
      .Count = MaxTimestampPairs * 2U,
  };
  const D3D12_HEAP_PROPERTIES readbackHeap{.Type = D3D12_HEAP_TYPE_READBACK};
  const D3D12_RESOURCE_DESC readbackDesc{
      .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
      .Width = MaxTimestampPairs * 2U * sizeof(UINT64),
      .Height = 1U,
      .DepthOrArraySize = 1,
      .MipLevels = 1,
      .Format = DXGI_FORMAT_UNKNOWN,
      .SampleDesc = {.Count = 1U},
      .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
  };

  std::vector<std::unique_ptr<FrameSlot>> slots(framesInFlight);
  for (auto &slot : slots) {
    slot = std::make_unique<FrameSlot>();
    void *mapped = nullptr;
    if (FAILED(device->CreateQueryHeap(&heapDesc,
                                       IID_PPV_ARGS(slot->Heap.Assign()))) ||
        FAILED(device->CreateCommittedResource(
            &readbackHeap, D3D12_HEAP_FLAG_NONE, &readbackDesc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
            IID_PPV_ARGS(slot->Readback.Assign()))) ||
        FAILED(device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT,
            IID_PPV_ARGS(slot->Allocator.Assign()))) ||
        FAILED(slot->Readback->Map(0, nullptr, &mapped))) {
      LOG("GPU timing queries unsupported - GPU timers disabled",
          MGDF_LOG_ERROR);
      return;
    }
    slot->Results = static_cast<const UINT64 *>(mapped);
  }

  ComObject<ID3D12GraphicsCommandList> resolveList;
  if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                       slots[0]->Allocator, nullptr,
                                       IID_PPV_ARGS(resolveList.Assign()))) ||
      FAILED(resolveList->Close())) {
    LOG("Failed to create GPU timer resolve command list - GPU timers "
        "disabled",
        MGDF_LOG_ERROR);
    return;
  }

  _slots = std::move(slots);
  _resolveList = resolveList;
  _directQueue = directQueue;
  _frequency = frequency;
}

void GPUCounterManager::RTBeginFrame(UINT32 slot) {
  std::lock_guard<std::shared_mutex> lock(_frameMutex);
  if (slot >= _slots.size()) {
    return;
  }
  _currentSlot = slot;
  auto &frameSlot = *_slots[slot];
  RTPublishResults(frameSlot);
  frameSlot.NextPair.store(0U);
  _loggedExhausted.clear();
  _recording = true;
}

void GPUCounterManager::RTPublishResults(FrameSlot &slot) {
  for (UINT32 i = 0; i < slot.UsedPairs; ++i) {
    auto &pending = slot.Pending[i];
    const UINT64 begin = slot.Results[i * 2U];
    const UINT64 end = slot.Results[i * 2U + 1U];
    // a zero begin or negative interval means the scopes queries never
    // executed before the resolve - ignore the sample
    if (pending.Counter && begin && end >= begin) {
      pending.Counter->RecordSample((double)(end - begin) / _frequency,
                                    pending.Tags);
    }
    pending.Counter.Clear();
    pending.Tags.clear();
  }
  slot.UsedPairs = 0U;
}

void GPUCounterManager::RTEndFrame() {
  std::lock_guard<std::shared_mutex> lock(_frameMutex);
  if (!_recording || _currentSlot >= _slots.size()) {
    return;
  }
  _recording = false;

  auto &slot = *_slots[_currentSlot];
  const UINT32 used = min(slot.NextPair.load(), MaxTimestampPairs);
  if (!used) {
    return;
  }

  if (FAILED(slot.Allocator->Reset()) ||
      FAILED(_resolveList->Reset(slot.Allocator, nullptr))) {
    LOG("Failed to reset GPU timer resolve command list", MGDF_LOG_ERROR);
    return;
  }
  _resolveList->ResolveQueryData(slot.Heap, D3D12_QUERY_TYPE_TIMESTAMP, 0U,
                                 used * 2U, slot.Readback, 0U);
  if (SUCCEEDED(_resolveList->Close())) {
    ID3D12CommandList *lists[] = {_resolveList};
    _directQueue->ExecuteCommandLists(1, lists);
    slot.UsedPairs = used;
  }
}

void GPUCounterManager::RTReset() {
  std::lock_guard<std::shared_mutex> lock(_frameMutex);
  RTResetInternal();
}

void GPUCounterManager::RTResetInternal() {
  if (_slots.size()) {
    LOG("Cleaning up GPU Timers...", MGDF_LOG_LOW);
  }
  for (auto &slot : _slots) {
    // drop any samples that were never resolved or published
    for (auto &pending : slot->Pending) {
      pending.Counter.Clear();
      pending.Tags.clear();
    }
    if (slot->Results) {
      slot->Readback->Unmap(0, nullptr);
    }
  }
  _slots.clear();
  _resolveList.Clear();
  _directQueue.Clear();
  _frequency = 0U;
  _currentSlot = 0U;
  _recording = false;
}

/** -------------- Timer ------------*/

HRESULT Timer::TryCreate(UINT32 maxSamples, ComObject<Timer> &timer) {
  timer = MakeCom<Timer>(maxSamples);
  const HRESULT result = timer->Init();
  if (FAILED(result)) {
    timer.Clear();
  }
  return result;
}

Timer::Timer(UINT32 maxSamples) : _maxSamples(maxSamples) {
  _ASSERTE(maxSamples > 0);
  ZeroMemory(&_freq, sizeof(LARGE_INTEGER));
}

HRESULT Timer::Init() {
  // exit if the  does not support a high performance timer
  if (!QueryPerformanceFrequency(&_freq)) {
    LOG("High performance timer unsupported", MGDF_LOG_ERROR);
    return E_FAIL;
  }
  return S_OK;
}

Timer::~Timer(void) {
  if (_cpuCounters.size()) {
    LOG("CPUTimer still has " << _cpuCounters.size() << " live references",
        MGDF_LOG_ERROR);
  }
}

LARGE_INTEGER Timer::GetCurrentTimeTicks() {
  LARGE_INTEGER result;
  QueryPerformanceCounter(&result);
  return result;
}

LARGE_INTEGER Timer::GetTimerFrequency() { return _freq; }

double Timer::ConvertDifferenceToSeconds(LARGE_INTEGER newTime,
                                         LARGE_INTEGER oldTime) {
  const LONGLONG diff = max(newTime.QuadPart, oldTime.QuadPart) -
                        min(newTime.QuadPart, oldTime.QuadPart);
  return max((double)diff / _freq.QuadPart, 0);
}

HRESULT Timer::CreateCPUCounter(IMGDFMetric *metric,
                                IMGDFPerformanceCounter **counter) {
  if (!metric) return E_FAIL;
  auto c = MakeCom<CPUPerformanceCounter>(metric, *this, _freq);

  std::lock_guard<std::mutex> lock(_mutex);
  _cpuCounters.insert(c);
  c.AddRawRef(counter);
  return S_OK;
}

void Timer::RemoveInternal(CPUPerformanceCounter *counter) {
  _cpuCounters.erase(counter);
}

}  // namespace core
}  // namespace MGDF
