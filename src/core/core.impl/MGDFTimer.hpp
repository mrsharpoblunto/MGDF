#pragma once

#include <MGDF/MGDF.h>
#include <d3d12.h>

#include <MGDF/ComObject.hpp>
#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <vector>

namespace MGDF {
namespace core {

class Timer;

template <typename T>
class CounterBase : public ComBase<T> {
 public:
  static constexpr const size_t MaxSamples = 5;

  virtual ~CounterBase() {}
  CounterBase(IMGDFMetric *metric)
      : _average(0), _metric(MakeComFromPtr<IMGDFMetric>(metric)) {}

  double __stdcall GetAverageValue() final {
    std::lock_guard<std::mutex> lock(_mutex);
    return _average;
  }

  void RecordSample(double value,
                    const std::map<std::string, std::string> &tags) {
    std::vector<const char *> tagNames;
    std::vector<const char *> tagValues;
    tagNames.reserve(tags.size());
    tagValues.reserve(tags.size());
    for (auto &it : tags) {
      tagNames.emplace_back(it.first.c_str());
      tagValues.emplace_back(it.second.c_str());
    }
    AddSample(value);
    const MGDFTags mgdfTags{.Names = tagNames.data(),
                            .Values = tagValues.data(),
                            .Count = tagNames.size()};
    _metric->Record(value, &mgdfTags);
  }

 protected:
  static std::map<std::string, std::string> MapTags(const MGDFTags *tags) {
    std::map<std::string, std::string> tagMap;
    if (tags) {
      for (UINT64 i = 0; i < tags->Count; ++i) {
        tagMap.emplace(std::make_pair(std::string(tags->Names[i]),
                                      std::string(tags->Values[i])));
      }
    }
    return tagMap;
  }

  void AddSample(double sample) {
    std::lock_guard<std::mutex> lock(_mutex);

    _samples.push_front(sample);
    if (_samples.size() >= MaxSamples) {
      _samples.pop_back();
    }
    _average = 0;
    for (auto s : _samples) {
      _average += s;
    }
    _average /= _samples.size();
  }

  ComObject<IMGDFMetric> _metric;
  std::deque<double> _samples;
  double _average;
  std::mutex _mutex;
};

class CPUPerformanceCounter;

class CPUPerformanceCounterScope
    : public ComBase<IMGDFPerformanceCounterScope> {
 public:
  CPUPerformanceCounterScope(CPUPerformanceCounter *counter,
                             std::map<std::string, std::string> &tags);
  virtual ~CPUPerformanceCounterScope();

 private:
  std::map<std::string, std::string> _tags;
  CPUPerformanceCounter *_counter;
  LARGE_INTEGER _start;
};

class CPUPerformanceCounter : public CounterBase<IMGDFPerformanceCounter> {
 public:
  friend class CPUPerformanceCounterScope;
  virtual ~CPUPerformanceCounter();
  CPUPerformanceCounter(IMGDFMetric *metric, Timer &timer,
                        LARGE_INTEGER frequency);

  void __stdcall GetMetric(IMGDFMetric **metric) final;
  HRESULT __stdcall Begin(const MGDFTags *tags,
                          IMGDFPerformanceCounterScope **scope) final;

 private:
  Timer &_timer;
  LARGE_INTEGER _frequency;
};

class GPUCounterManager;

class GPUPerformanceCounterScope
    : public ComBase<IMGDFPerformanceCounterScope> {
 public:
  GPUPerformanceCounterScope(ID3D12GraphicsCommandList *list,
                             ID3D12QueryHeap *heap, UINT32 endQueryIndex);
  virtual ~GPUPerformanceCounterScope();

 private:
  ComObject<ID3D12GraphicsCommandList> _list;
  ComObject<ID3D12QueryHeap> _heap;
  UINT32 _endQueryIndex;
};

class GPUPerformanceCounter : public CounterBase<IMGDFGPUCounter> {
 public:
  virtual ~GPUPerformanceCounter();
  GPUPerformanceCounter(IMGDFMetric *metric, GPUCounterManager &manager);

  HRESULT __stdcall Begin(const MGDFTags *tags, ID3D12GraphicsCommandList *list,
                          IMGDFPerformanceCounterScope **scope) final;

 private:
  GPUCounterManager &_manager;
};

/**
records the duration of module GPU work via per-frame-slot timestamp query
heaps. Each slots queries are resolved to a readback buffer on the direct
queue at the end of its frame (before the frame fence is signalled), so once
the frame loop has waited on a slots fence its results can be read back and
published to the counters metrics
*/
class GPUCounterManager {
 public:
  static constexpr UINT32 MaxTimestampPairs = 256U;

  GPUCounterManager();
  virtual ~GPUCounterManager();

  HRESULT CreateGPUCounter(IMGDFMetric *metric, IMGDFGPUCounter **counter);
  HRESULT BeginScope(GPUPerformanceCounter *counter,
                     std::map<std::string, std::string> &tags,
                     ID3D12GraphicsCommandList *list,
                     IMGDFPerformanceCounterScope **scope);

  void RemoveCounter(GPUPerformanceCounter *counter) {
    if (!counter) return;
    std::lock_guard<std::mutex> lock(_countersMutex);
    _counters.erase(counter);
  }

  void RTInitFromDevice(const ComObject<ID3D12Device10> &device,
                        const ComObject<ID3D12CommandQueue> &directQueue,
                        UINT32 framesInFlight);
  // publishes the slots results from its previous frame (the frame loop has
  // already waited on the slots fence) then reopens it for recording
  void RTBeginFrame(UINT32 slot);
  // resolves the current slots recorded timestamps into its readback buffer
  // on the direct queue. Must be called after all module work using the
  // slots queries has been executed and before the frame fence is signalled
  void RTEndFrame();
  void RTReset();

 private:
  struct PendingSample {
    ComObject<GPUPerformanceCounter> Counter;
    std::map<std::string, std::string> Tags;
  };

  struct FrameSlot {
    ComObject<ID3D12QueryHeap> Heap;
    ComObject<ID3D12Resource> Readback;
    ComObject<ID3D12CommandAllocator> Allocator;
    const UINT64 *Results = nullptr;
    std::vector<PendingSample> Pending{MaxTimestampPairs};
    // pair allocation cursor - lets scopes on concurrent worker threads
    // record into different command lists without any further locking
    std::atomic<UINT32> NextPair{0U};
    UINT32 UsedPairs = 0U;
  };

  void RTPublishResults(FrameSlot &slot);
  void RTResetInternal();

  ComObject<ID3D12CommandQueue> _directQueue;
  ComObject<ID3D12GraphicsCommandList> _resolveList;
  std::vector<std::unique_ptr<FrameSlot>> _slots;
  UINT64 _frequency;
  UINT32 _currentSlot;
  bool _recording;
  std::atomic_flag _loggedExhausted;

  // guards frame slot transitions against concurrent scope creation
  std::shared_mutex _frameMutex;

  std::mutex _countersMutex;
  std::set<GPUPerformanceCounter *> _counters;
};

/**
this class is used for timing
*/
class Timer : public ComBase<IMGDFTimer> {
 public:
  static HRESULT TryCreate(UINT32 frameSamples, ComObject<Timer> &timer);
  Timer(UINT32 maxSamples);
  virtual ~Timer(void);

  LARGE_INTEGER __stdcall GetCurrentTimeTicks() final;
  LARGE_INTEGER __stdcall GetTimerFrequency() final;
  double __stdcall ConvertDifferenceToSeconds(LARGE_INTEGER newTime,
                                              LARGE_INTEGER oldTime) final;

  HRESULT CreateCPUCounter(IMGDFMetric *metric,
                           IMGDFPerformanceCounter **counter);

  template <typename T>
  void RemoveCounter(T *counter) {
    if (!counter) return;
    std::lock_guard<std::mutex> lock(_mutex);
    RemoveInternal(counter);
  }

 private:
  HRESULT Init();

  void RemoveInternal(CPUPerformanceCounter *counter);

  LARGE_INTEGER _freq;
  UINT32 _maxSamples;

  mutable std::mutex _mutex;
  std::set<CPUPerformanceCounter *> _cpuCounters;
};

}  // namespace core
}  // namespace MGDF
