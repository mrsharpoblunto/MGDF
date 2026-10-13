#include "stdafx.h"

#include "../../src/core/core.impl/MGDFRenderSettingsManagerImpl.hpp"

using namespace MGDF;
using namespace MGDF::core;

TEST(RenderSettingsTests, BorderlessUsesDesktopSizeWithoutModeSwitch) {
  auto settings = MakeCom<RenderSettingsManager>();
  settings->InitD3D12();
  const MGDFOutputDisplayInfo output{.Width = 3840, .Height = 2160};
  settings->SetOutputProperties(output, 192, {});
  ComObject<IMGDFPendingRenderSettingsChange> change;
  settings->CreatePendingSettingsChange(change.Assign());
  const MGDFFullScreenDesc borderless{TRUE, FALSE};
  change->SetFullscreen(&borderless);
  change.Clear();

  DXGI_SWAP_CHAIN_DESC1 swap{};
  DXGI_SWAP_CHAIN_FULLSCREEN_DESC fullscreen{};
  settings->OnResetSwapChain(swap, fullscreen, {0, 0, 1920, 1080});
  EXPECT_TRUE(fullscreen.Windowed);
  EXPECT_EQ(3840u, swap.Width);
  EXPECT_EQ(2160u, swap.Height);
  EXPECT_EQ(0u, swap.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH);
  EXPECT_NE(0u,
            swap.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
}

TEST(RenderSettingsTests, OnlyActiveExclusiveModeCanSwitchModes) {
  auto settings = MakeCom<RenderSettingsManager>();
  settings->InitD3D12();
  for (const MGDFFullScreenDesc mode :
       {MGDFFullScreenDesc{FALSE, FALSE}, MGDFFullScreenDesc{TRUE, TRUE},
        MGDFFullScreenDesc{FALSE, TRUE}}) {
    ComObject<IMGDFPendingRenderSettingsChange> change;
    settings->CreatePendingSettingsChange(change.Assign());
    change->SetFullscreen(&mode);
    change.Clear();
    DXGI_SWAP_CHAIN_DESC1 swap{};
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC fullscreen{};
    settings->OnResetSwapChain(swap, fullscreen, {0, 0, 1920, 1080});
    const bool exclusive = mode.FullScreen && mode.ExclusiveMode;
    EXPECT_EQ(!exclusive, static_cast<bool>(fullscreen.Windowed));
    EXPECT_EQ(exclusive,
              !!(swap.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH));
    EXPECT_EQ(
        !exclusive,
        !!(swap.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT));
  }
}
