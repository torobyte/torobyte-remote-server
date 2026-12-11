#ifndef _TOROBYTE_ACCOUNT_CONTROLLER_H_
#define _TOROBYTE_ACCOUNT_CONTROLLER_H_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "account_store.h"
#include "admin_controller.h"
#include "ice_server_config_issuer.h"
#include "presence_manager.h"

class AccountController {
 public:
  AccountController(AccountStore* store, PresenceManager* presence);

  void SetIceIssuer(std::shared_ptr<IceServerConfigIssuer> issuer) {
    ice_issuer_ = std::move(issuer);
  }

  static bool IsAccountRoute(const std::string& resource);
  AdminHttpResponse Handle(const AdminHttpRequest& request);
  void NotifyShutdown();

 private:
  struct FailureWindow {
    int count = 0;
    std::chrono::steady_clock::time_point window_start{};
  };

  struct CallSignalEvent {
    int64_t seq = 0;
    std::string from_peer;
    std::string kind;
    nlohmann::json payload;
  };

  struct CallRoom {
    std::vector<std::string> peers;
    std::map<std::string, std::string> peer_names;
    std::deque<CallSignalEvent> events;
    int64_t next_seq = 1;
    std::chrono::steady_clock::time_point last_activity{};
  };

  bool IsRateLimited(const std::string& source_ip);
  void RecordLoginFailure(const std::string& source_ip);
  void ClearLoginFailures(const std::string& source_ip);

  AdminHttpResponse HandleCallRoute(const AdminHttpRequest& request,
                                    const std::vector<std::string>& parts);
  AdminHttpResponse HandleVersionJson();

  static std::string ExtractBearerToken(const std::string& auth_header);
  static AdminHttpResponse JsonResponse(int status, const nlohmann::json& body);
  static AdminHttpResponse ErrorResponse(int status, const std::string& error);

  AccountStore* store_ = nullptr;
  PresenceManager* presence_ = nullptr;
  std::shared_ptr<IceServerConfigIssuer> ice_issuer_;
  std::mutex rate_limit_mutex_;
  std::map<std::string, FailureWindow> login_failures_;
  std::mutex call_mutex_;
  std::condition_variable call_cv_;
  std::map<std::string, CallRoom> call_rooms_;
  void NotifyDeviceCommand(const std::string& dev9);

  std::mutex version_mutex_;
  nlohmann::json cached_version_json_;
  std::chrono::steady_clock::time_point version_cached_at_{};
  std::mutex cmd_wait_mutex_;
  std::condition_variable cmd_wait_cv_;
  std::map<std::string, uint64_t> cmd_wait_seq_;
  std::atomic<bool> shutting_down_{false};
};

#endif  // _TOROBYTE_ACCOUNT_CONTROLLER_H_
