#ifndef _TOROBYTE_BACKUP_MANAGER_H_
#define _TOROBYTE_BACKUP_MANAGER_H_

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "account_store.h"

struct MigrationPushResult {
  bool ok = false;
  std::string sha256;
  size_t archive_bytes = 0;
  long http_code = 0;
  std::string remote_response;
  std::string error;
};

struct MigrationApplyResult {
  bool ok = false;
  std::string backup_dir;
  std::vector<std::string> restored_files;
  std::string error;
};

class BackupManager {
 public:
  BackupManager(std::string main_db_path, AccountStore* store);
  ~BackupManager();

  BackupManager(const BackupManager&) = delete;
  BackupManager& operator=(const BackupManager&) = delete;

  std::string MainDbPath() const { return main_db_path_; }
  std::string DbDir() const { return db_dir_; }

  bool CreateArchiveBytes(std::string* filename, std::string* archive_bytes,
                          std::string* error);
  bool RunFtpBackupNow(std::string* out_filename, std::string* error);
  bool RunNotifyBackupNow(std::string* out_filename, std::string* summary,
                          std::string* error);

  static std::string ComputeSha256Hex(const std::string& data);
  static std::string NormalizeMigrationTargetUrl(const std::string& raw);
  bool TestMigrationTarget(const std::string& target_url,
                           const std::string& migration_token,
                           std::string* remote_json, std::string* error);
  bool PushMigrationToServer(const std::string& target_url,
                             const std::string& migration_token,
                             bool include_admin_password,
                             MigrationPushResult* result);
  bool ApplyMigrationArchiveBytes(const std::string& archive_bytes,
                                  const std::string& expected_sha256,
                                  bool include_admin_password,
                                  MigrationApplyResult* result);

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
