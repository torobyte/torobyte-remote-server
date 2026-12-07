#ifndef _TOROBYTE_ACCOUNT_CONTROLLER_H_
#define _TOROBYTE_ACCOUNT_CONTROLLER_H_

#include <chrono>
#include <map>
#include <mutex>
#include <string>

#include "account_store.h"
#include "admin_controller.h"
#include "presence_manager.h"

class AccountController {
 public:
  AccountController(AccountStore* store, PresenceManager* presence);

  static bool IsAccountRoute(const std::string& resource);
  AdminHttpResponse Handle(const AdminHttpRequest& request);

 private:
  struct FailureWindow {
    int count = 0;
    std::chrono::steady_clock::time_point window_start{};
  };

  bool IsRateLimited(const std::string& source_ip);
  void RecordLoginFailure(const std::string& source_ip);
  void ClearLoginFailures(const std::string& source_ip);

  static std::string ExtractBearerToken(const std::string& auth_header);
  static AdminHttpResponse JsonResponse(int status, const nlohmann::json& body);
  static AdminHttpResponse ErrorResponse(int status, const std::string& error);

  AccountStore* store_ = nullptr;
  PresenceManager* presence_ = nullptr;
  std::mutex rate_limit_mutex_;
  std::map<std::string, FailureWindow> login_failures_;
};

#endif  // _TOROBYTE_ACCOUNT_CONTROLLER_H_
