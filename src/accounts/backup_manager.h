#ifndef _TOROBYTE_BACKUP_MANAGER_H_
#define _TOROBYTE_BACKUP_MANAGER_H_

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include "account_store.h"

class BackupManager {
 public:
  BackupManager(std::string main_db_path, AccountStore* store);
  ~BackupManager();

  BackupManager(const BackupManager&) = delete;
  BackupManager& operator=(const BackupManager&) = delete;

  bool CreateArchiveBytes(std::string* filename, std::string* archive_bytes,
                          std::string* error);
  bool RunFtpBackupNow(std::string* out_filename, std::string* error);

 private:
  void SchedulerLoop();
  bool CreateArchiveFile(const std::string& out_tar_path,
                         std::string* out_filename, std::string* error);
  bool UploadFileToFtp(const BackupConfig& cfg, const std::string& local_path,
                       const std::string& remote_filename, std::string* error);

  std::string main_db_path_;
  std::string db_dir_;
  AccountStore* store_ = nullptr;
  std::mutex backup_mutex_;
  std::mutex sched_mutex_;
  std::condition_variable sched_cv_;
  std::atomic<bool> stop_{false};
  std::thread scheduler_thread_;
  std::string last_auto_day_;
};

#endif  // _TOROBYTE_BACKUP_MANAGER_H_
