#include "StdAfx.h"

#include <sstream>

#include "DisplayTests.hpp"
#include "InputTests.hpp"
#include "LoadSaveTests.hpp"
#include "NetworkTests.hpp"
#include "SoundTests.hpp"

#if defined(_DEBUG)
#define new new (_NORMAL_BLOCK, __FILE__, __LINE__)
#endif

namespace MGDF {
namespace Test {

TestState::TestState(const TestState& state) : Text(state.Text) {}

TestState::TestState(const TestState& startState, const TestState& endState,
                     double alpha)
    : Text(startState.Text, endState.Text, alpha) {}

bool TestModule::Update(IMGDFSimHost* host, std::shared_ptr<TestState>& state,
                        TestResults& results) {
  ComObject<IMGDFInputManager> input;
  host->GetInput(input.Assign());
  if (input->IsKeyPress(VK_ESCAPE)) {
    host->ShutDown();
  }

  if (!_steps.size()) {
    Setup(host);
  } else if (_testIndex < _steps.size()) {
    auto result = _steps[_testIndex](state);
    if (result == TestStep::PASSED) {
      state->Text.SetStatus(TextColor::GREEN, "[Test Passed]");
      ++_testIndex;
      ++results.Passed;
    } else if (result == TestStep::FAILED) {
      state->Text.SetStatus(TextColor::RED, "[Test Failed]");
      if (!state->LastError.empty()) {
        state->Text.AddLine("  ERROR: " + state->LastError);
        state->LastError.clear();
      }
      _testIndex = static_cast<int>(_steps.size());
      ++results.Failed;
      return true;
    } else if (result == TestStep::NEXT) {
      ++_testIndex;
    }
  }
  return _testIndex == _steps.size();
}

TestModule& TestModule::Step(
    std::function<TestStep(std::shared_ptr<TestState>&)> step) {
  _steps.push_back(step);
  return *this;
}

TestModule& TestModule::StepOnce(
    std::function<void(std::shared_ptr<TestState>&)> step) {
  _steps.push_back([step](auto state) {
    step(state);
    return TestStep::NEXT;
  });
  return *this;
}

Module::~Module(void) {}

Module::Module()
    : _finalResult(false),
      _results({0, 0}),
      _textManagerCounter(nullptr),
      _testModuleCounter(nullptr),
      _textManager(nullptr),
      _draggingScrollbar(false),
      _loggedGPUCounter(false),
      _wheelAccumulator(0) {
  _stateBuffer.Pending()->Text.AddLine("MGDF functional test suite started");
}

BOOL Module::STNew(IMGDFSimHost* host) {
  // mirror all test output into the MGDF log so that test results and
  // failure details are available in the core log after a run
  TextManagerState::LogSink = [host](const std::string& line) {
    host->Log("TestModule", line.c_str(), MGDF_LOG_LOW);
  };
  host->GetRenderSettings(_renderSettings.Assign());
  _testModules.push_back(std::make_unique<DisplayTests>());
  _testModules.push_back(std::make_unique<LoadSaveTests>());
  _testModules.push_back(std::make_unique<NetworkTests>());
  _testModules.push_back(std::make_unique<SoundTests>());
  _testModules.push_back(std::make_unique<InputTests>());
  _currentModule = _testModules.begin();

  return true;
}

BOOL Module::STUpdate(IMGDFSimHost* host, double elapsedTime) {
  std::ignore = elapsedTime;
  if (!_testModuleCounter) {
    ComObject<IMGDFMetric> gauge;
    host->CreateGaugeMetric("test_module", "a test counter", gauge.Assign());
    host->CreateCPUCounter(gauge, _testModuleCounter.Assign());
  }
  _ASSERTE(_testModuleCounter);
  if (!_input) {
    host->GetInput(_input.Assign());
  }

  {
    ComObject<IMGDFPerformanceCounterScope> counterScope;
    _testModuleCounter->Begin(nullptr, counterScope.Assign());
    auto state = _stateBuffer.Pending();
    if (_currentModule != _testModules.end()) {
      const auto moduleComplete =
          (*_currentModule)->Update(host, state, _results);

      if (moduleComplete) {
        ++_currentModule;
      }
    } else if (!_finalResult) {
      _finalResult = true;
      std::ostringstream oss;
      oss << _results.Passed << "/" << (_results.Passed + _results.Failed)
          << " tests passed. Press the [ESC] key to exit (then make sure there "
             "were no memory leaks)";
      state->Text.AddLine("");
      state->Text.AddLine(oss.str());
      state->Text.AddLine("");
    }

    // mousewheel scrolling of the test output
    const UINT32 screenX = _renderSettings->GetScreenX();
    const UINT32 screenY = _renderSettings->GetScreenY();
    _wheelAccumulator += _input->GetMouseDZ();
    const INT32 wheelLines = (_wheelAccumulator * 3) / WHEEL_DELTA;
    if (wheelLines) {
      _wheelAccumulator -= (wheelLines * WHEEL_DELTA) / 3;
      state->Text.Scroll(wheelLines, screenY);
    }

    // dragging the scrollbar on the right of the screen
    if (_input->IsButtonDown(MGDF_MOUSE_LEFT)) {
      // use a slightly wider hit area than the rendered scrollbar to make
      // it easier to grab
      const INT32 hitArea = static_cast<INT32>(
          static_cast<float>(screenX) - 2 * TextManagerState::SCROLLBAR_WIDTH);
      if (_draggingScrollbar || _input->GetMouseX() >= hitArea) {
        _draggingScrollbar = true;
        state->Text.SetScroll(static_cast<float>(_input->GetMouseY()), screenY);
      }
    } else {
      _draggingScrollbar = false;
    }

    if (_input->IsKeyPress(VK_ESCAPE)) {
      host->QueueShutDown();
    }
  }

  _stateBuffer.Flip();
  return true;
}

void Module::STShutDown(IMGDFSimHost* host) {
  TextManagerState::LogSink = nullptr;
  host->ShutDown();
}

BOOL Module::RTBeforeFirstDraw(IMGDFRenderHost* host) {
  _textManager = std::make_unique<TextManager>(host);
  ComObject<IMGDFMetric> gauge;
  host->CreateGaugeMetric("text_rendering", "Text rendering time",
                          gauge.Assign());
  host->CreateGPUCounter(gauge, _textManagerCounter.Assign());
  return true;
}

bool Module::RTInitFrameResources(IMGDFRenderHost* host,
                                  const MGDFFrameInfo& frame) {
  if (_commandList) {
    return true;
  }
  host->GetD3D12Device(_device.Assign());
  host->GetDirectQueue(_directQueue.Assign());
  _frameAllocators.resize(frame.FramesInFlight);
  for (auto& allocator : _frameAllocators) {
    if (FAILED(_device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT,
            IID_PPV_ARGS(allocator.Assign())))) {
      host->Log("TestModule", "Unable to create command allocator",
                MGDF_LOG_ERROR);
      return false;
    }
  }
  if (FAILED(_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                        _frameAllocators[0], nullptr,
                                        IID_PPV_ARGS(_commandList.Assign())))) {
    host->Log("TestModule", "Unable to create command list", MGDF_LOG_ERROR);
    return false;
  }
  _commandList->Close();
  return true;
}

BOOL Module::RTDraw(IMGDFRenderHost* host, double alpha) {
  MGDFFrameInfo frame;
  host->GetCurrentFrame(&frame);
  if (!RTInitFrameResources(host, frame)) {
    return false;
  }

  // this slots fence has completed, so its allocator can be reused
  const auto& allocator = _frameAllocators[frame.FrameSlot];
  if (FAILED(allocator->Reset()) ||
      FAILED(_commandList->Reset(allocator, nullptr))) {
    return false;
  }

  {
    // time the backbuffer clear with a GPU counter; the scope must be
    // released before the command list is closed
    ComObject<IMGDFPerformanceCounterScope> counterScope;
    if (_textManagerCounter) {
      _textManagerCounter->Begin(nullptr, _commandList, counterScope.Assign());
    }

    D3D12_RESOURCE_BARRIER barrier{
        .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {.pResource = frame.BackBuffer,
                       .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                       .StateBefore = D3D12_RESOURCE_STATE_PRESENT,
                       .StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET}};
    _commandList->ResourceBarrier(1, &barrier);

    const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    _commandList->ClearRenderTargetView(frame.BackBufferRTV, black, 0, nullptr);

    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    _commandList->ResourceBarrier(1, &barrier);
  }

  if (FAILED(_commandList->Close())) {
    return false;
  }
  ID3D12CommandList* lists[] = {_commandList};
  _directQueue->ExecuteCommandLists(1, lists);

  std::shared_ptr<TestState> state = _stateBuffer.Interpolate(alpha);
  if (state) {
    _textManager->SetState(state->Text);
    _textManager->DrawText();
  }
  return true;
}

BOOL Module::RTAfterPresent(IMGDFRenderHost* host) {
  // log the first published GPU counter sample to verify that timestamps
  // flow through resolve/readback end to end
  if (!_loggedGPUCounter && _textManagerCounter) {
    const double average = _textManagerCounter->GetAverageValue();
    if (average > 0) {
      _loggedGPUCounter = true;
      std::ostringstream oss;
      oss << "GPU counter recorded an average sample of " << average << "s";
      host->Log("TestModule", oss.str().c_str(), MGDF_LOG_LOW);
    }
  }
  return true;
}

BOOL Module::RTBackBufferChange(IMGDFRenderHost* host) {
  std::ignore = host;
  _textManager->BackBufferChange();
  return true;
}

BOOL Module::RTBeforeBackBufferChange(IMGDFRenderHost* host) {
  std::ignore = host;
  _textManager->BeforeBackBufferChange();
  return true;
}

BOOL Module::RTBeforeDeviceReset(IMGDFRenderHost* host) {
  std::ignore = host;
  _textManager->BeforeDeviceReset();
  _commandList.Clear();
  _frameAllocators.clear();
  _directQueue.Clear();
  _device.Clear();
  return true;
}

BOOL Module::RTDeviceReset(IMGDFRenderHost* host) {
  std::ignore = host;
  return true;
}

void Module::RTShutDown(IMGDFRenderHost* host) {
  std::ignore = host;
  _textManagerCounter.Clear();
  _textManager.reset();
  _commandList.Clear();
  _frameAllocators.clear();
  _directQueue.Clear();
  _device.Clear();
}

void Module::Panic() {}

}  // namespace Test
}  // namespace MGDF