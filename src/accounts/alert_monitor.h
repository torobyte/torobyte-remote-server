#ifndef _TOROBYTE_ALERT_MONITOR_H_
#define _TOROBYTE_ALERT_MONITOR_H_

#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "account_store.h"
#include "presence_manager.h"

class AlertMonitor {
 public:
  AlertMonitor(AccountStore* store, PresenceManager* presence);
  ~AlertMonitor();

  AlertMonitor(const AlertMonitor&) = delete;
  AlertMonitor& operator=(const AlertMonitor&) = delete;

  // Sends an immediate test alert through all configured channels.
  bool SendTestAlert(std::string* summary_out);
  // Checks and sends 7-day / 1-day license expiry reminders immediately.
  int SendExpiryRemindersNow(std::string* summary_out);

 private:
  void WorkerLoop();
  void CheckCriticalDevicesOnce();
  void CheckExpiringLicensesOnce();
  std::string DispatchChannels(const AlertConfig& cfg,
                               const std::string& title,
                               const std::string& body,
                               const nlohmann::json& payload,
                               bool* any_success);

  AccountStore* store_ = nullptr;
  PresenceManager* presence_ = nullptr;
  std::atomic<bool> stop_{false};
  std::mutex cv_mutex_;
  std::condition_variable cv_;
  std::thread worker_;
  std::map<int64_t, int64_t> first_offline_seen_;
};

#endif  // _TOROBYTE_ALERT_MONITOR_H_
