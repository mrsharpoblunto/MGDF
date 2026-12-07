#include "stdafx.h"

#include <filesystem>
#include <future>
#include <nlohmann/json.hpp>

#include "../../src/core/common/MGDFResources.hpp"
#include "../../src/core/core.impl/MGDFHostImpl.hpp"
#include "../../src/core/network/impl/NetworkManagerComponent.hpp"
#include "../../src/core/storage/jsoncpp/JsonStorageFactoryComponent.hpp"

using namespace MGDF;
using namespace MGDF::core;

class HostLifecycleIntegrationTests : public ::testing::Test {
 protected:
  void SetUp() override {
    Resources::Instance(GetModuleHandleW(nullptr));
    std::string name;
    ASSERT_TRUE(GuidString(name));
    Resources::Instance().SetUserBaseDir("host-tests-" + name, true);
    _root = Resources::Instance().UserBaseDir();
    std::filesystem::create_directories(Resources::Instance().SaveBaseDir());
    ASSERT_TRUE(
        storage::json::CreateStorageFactoryComponent(_components.Storage));
    ASSERT_TRUE(network::impl::CreateNetworkManagerComponent(
        _components.Network, {4, 1, 1, 1}));
    const auto game = MakeCom<Game>("host-tests", "Host tests", "",
                                    MGDFVersion{}, _components.Storage);
    _host = MakeCom<Host>(game, _components);
  }

  void TearDown() override {
    _host.Clear();
    _components.Network.reset();
    std::error_code error;
    std::filesystem::remove_all(_root, error);
    Resources::Instance().SetUserBaseDir("junkship", true);
  }

  std::filesystem::path _root;
  HostComponents _components;
  ComObject<Host> _host;
};

TEST_F(HostLifecycleIntegrationTests, ShutdownWithoutAudio) { _host.Clear(); }

TEST_F(HostLifecycleIntegrationTests, RecursiveFatalErrorTerminates) {
  EXPECT_EXIT(
      {
        _host->SetFatalErrorHandler(
            [&](const std::string &, const std::string &) {
              _host->FatalError("test", "recursive failure");
            });
        _host->FatalError("test", "first failure");
      },
      ::testing::ExitedWithCode(1), "");
}

namespace {
std::string SessionId(IMGDFCommonHost *host) {
  UINT64 length = 0;
  if (FAILED(host->GetSessionId(nullptr, &length))) return {};
  std::string id(length, '\0');
  if (FAILED(host->GetSessionId(id.data(), &length))) return {};
  return id;
}

class BodyRecordingRequest : public network::IHttpClientRequest {
 public:
  BodyRecordingRequest(std::unique_ptr<network::IHttpClientRequest> request,
                       std::function<void(std::string)> onBody)
      : _request(std::move(request)), _onBody(std::move(onBody)) {}
  IHttpClientRequest *SetRequestMethod(const std::string &method) final {
    _request->SetRequestMethod(method);
    return this;
  }
  IHttpClientRequest *SetRequestHeader(const std::string &header,
                                       const std::string &value) final {
    _request->SetRequestHeader(header, value);
    return this;
  }
  IHttpClientRequest *SetRequestBody(const char *body, size_t bodyLength,
                                     bool compress) final {
    _onBody(std::string(body, bodyLength));
    _request->SetRequestBody(body, bodyLength, compress);
    return this;
  }
  bool GetRequestHeader(const std::string &header,
                        std::string &value) const final {
    return _request->GetRequestHeader(header, value);
  }
  std::shared_ptr<network::IHttpClientPendingRequest> SendRequest(
      std::function<void(std::shared_ptr<network::HttpMessage> &response)>
          handler) final {
    return _request->SendRequest(std::move(handler));
  }

 private:
  std::unique_ptr<network::IHttpClientRequest> _request;
  std::function<void(std::string)> _onBody;
};

class StatisticsNetwork : public network::INetworkManagerComponent {
 public:
  explicit StatisticsNetwork(
      std::shared_ptr<network::INetworkManagerComponent> network)
      : _network(std::move(network)) {}
  void Stop() final { _network->Stop(); }
  std::unique_ptr<network::IHttpClientRequest> CreateHttpRequest(
      const std::string &url) final {
    if (_received.exchange(true)) return _network->CreateHttpRequest(url);
    Requested.set_value(url);
    return std::make_unique<BodyRecordingRequest>(
        _network->CreateHttpRequest(url),
        [this](std::string body) { Body.set_value(std::move(body)); });
  }
  std::shared_ptr<network::IHttpServer> CreateHttpServer(
      uint32_t port, const std::string &path) final {
    return _network->CreateHttpServer(port, path);
  }
  std::shared_ptr<network::IWebSocket> CreateWebSocket(
      const std::string &url) final {
    return _network->CreateWebSocket(url);
  }
  std::promise<std::string> Requested;
  std::promise<std::string> Body;

 private:
  std::shared_ptr<network::INetworkManagerComponent> _network;
  std::atomic<bool> _received{false};
};
}  // namespace

TEST_F(HostLifecycleIntegrationTests, ManifestStatisticsNeedNoPermissionFlag) {
  _host.Clear();
  // Capture the HTTP boundary. The host and statistics manager remain real.
  auto network = std::make_shared<StatisticsNetwork>(_components.Network);
  auto requested = network->Requested.get_future();
  _components.Network = network;
  const auto game =
      MakeCom<Game>("host-tests", "Host tests", "http://127.0.0.1:1/statistics",
                    MGDFVersion{}, _components.Storage);
  _host = MakeCom<Host>(game, _components);
  ComObject<IMGDFStatisticsManager> statistics;
  _host->GetStatistics(statistics.Assign());
  for (int i = 0; i < 25; ++i) statistics->PushString("test", "value", nullptr);
  ASSERT_EQ(std::future_status::ready,
            requested.wait_for(std::chrono::seconds(10)));
  EXPECT_EQ("http://127.0.0.1:1/statistics", requested.get());
}

TEST_F(HostLifecycleIntegrationTests, SessionIdIsAStableGuidWithoutStatistics) {
  const auto id = SessionId(static_cast<IMGDFRenderHost *>(_host.Get()));
  ASSERT_EQ(36u, id.size());
  UUID uuid;
  EXPECT_EQ(
      RPC_S_OK,
      UuidFromStringA(
          reinterpret_cast<RPC_CSTR>(const_cast<char *>(id.c_str())), &uuid));
  EXPECT_EQ(id, SessionId(static_cast<IMGDFSimHost *>(_host.Get())));

  char shortBuffer[8];
  UINT64 length = sizeof(shortBuffer);
  EXPECT_EQ(E_NOT_SUFFICIENT_BUFFER, _host->GetSessionId(shortBuffer, &length));
  EXPECT_EQ(36u, length);

  _host.Clear();
  const auto game = MakeCom<Game>("host-tests", "Host tests", "", MGDFVersion{},
                                  _components.Storage);
  _host = MakeCom<Host>(game, _components);
  EXPECT_NE(id, SessionId(static_cast<IMGDFRenderHost *>(_host.Get())));
}

TEST_F(HostLifecycleIntegrationTests, StatisticsCarryTheSessionId) {
  _host.Clear();
  auto network = std::make_shared<StatisticsNetwork>(_components.Network);
  auto body = network->Body.get_future();
  _components.Network = network;
  const auto game =
      MakeCom<Game>("host-tests", "Host tests", "http://127.0.0.1:1/statistics",
                    MGDFVersion{}, _components.Storage);
  _host = MakeCom<Host>(game, _components);
  ComObject<IMGDFStatisticsManager> statistics;
  _host->GetStatistics(statistics.Assign());
  for (int i = 0; i < 25; ++i) statistics->PushString("test", "value", nullptr);
  ASSERT_EQ(std::future_status::ready, body.wait_for(std::chrono::seconds(10)));
  const auto payload = nlohmann::json::parse(body.get());
  EXPECT_EQ(SessionId(static_cast<IMGDFRenderHost *>(_host.Get())),
            payload["sessionId"].get<std::string>());
}
