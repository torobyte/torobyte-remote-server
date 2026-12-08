#include "backup_manager.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <sstream>
#include <system_error>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "log.h"

namespace {

std::string TimestampNow(const char* fmt) {
  auto now = std::chrono::system_clock::now();
  std::time_t tt = std::chrono::system_clock::to_time_t(now);
  std::tm tm_val{};
#ifdef _WIN32
  gmtime_s(&tm_val, &tt);
#else
  gmtime_r(&tt, &tm_val);
#endif
  char buf[64]{};
  std::strftime(buf, sizeof(buf), fmt, &tm_val);
  return std::string(buf);
}

int CurrentUtcHour(std::string* out_day) {
  auto now = std::chrono::system_clock::now();
  std::time_t tt = std::chrono::system_clock::to_time_t(now);
  std::tm tm_val{};
#ifdef _WIN32
  gmtime_s(&tm_val, &tt);
#else
  gmtime_r(&tt, &tm_val);
#endif
  if (out_day) {
    char buf[16]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%d", &tm_val);
    *out_day = buf;
  }
  return tm_val.tm_hour;
}

bool OnlineBackupSqlite(const std::string& src_path,
                        const std::string& dst_path, std::string* error) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(src_path, ec)) return true;

  sqlite3* src = nullptr;
  sqlite3* dst = nullptr;
  if (sqlite3_open_v2(src_path.c_str(), &src, SQLITE_OPEN_READONLY, nullptr) !=
      SQLITE_OK) {
    if (error) *error = "Cannot open source DB: " + src_path;
    if (src) sqlite3_close(src);
    return false;
  }
  sqlite3_busy_timeout(src, 5000);

  if (sqlite3_open_v2(dst_path.c_str(), &dst,
                      SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                      nullptr) != SQLITE_OK) {
    if (error) *error = "Cannot create backup DB: " + dst_path;
    sqlite3_close(src);
    if (dst) sqlite3_close(dst);
    return false;
  }

  sqlite3_backup* bkp = sqlite3_backup_init(dst, "main", src, "main");
  if (!bkp) {
    if (error) *error = sqlite3_errmsg(dst);
    sqlite3_close(dst);
    sqlite3_close(src);
    return false;
  }
  int rc = SQLITE_OK;
  do {
    rc = sqlite3_backup_step(bkp, 128);
    if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED) {
      sqlite3_sleep(25);
    }
  } while (rc == SQLITE_OK || rc == SQLITE_BUSY || rc == SQLITE_LOCKED);
  sqlite3_backup_finish(bkp);
  rc = sqlite3_errcode(dst);
  sqlite3_close(dst);
  sqlite3_close(src);

  if (rc != SQLITE_OK && rc != SQLITE_DONE) {
    if (error) *error = "SQLite backup failed for " + src_path;
    return false;
  }
  return true;
}

std::string EscapeCurlConfigValue(const std::string& raw) {
  std::string out;
  out.reserve(raw.size() + 4);
  for (char c : raw) {
    if (c == '\\' || c == '"') out.push_back('\\');
    out.push_back(c);
  }
  return out;
}

#ifndef _WIN32
bool RunProcessNoShell(const std::vector<std::string>& args,
                       std::string* stderr_out) {
  int pipefd[2]{-1, -1};
  if (pipe(pipefd) != 0) {
    if (stderr_out) *stderr_out = "pipe failed";
    return false;
  }
  pid_t pid = fork();
  if (pid < 0) {
    close(pipefd[0]);
    close(pipefd[1]);
    if (stderr_out) *stderr_out = "fork failed";
    return false;
  }
  if (pid == 0) {
    close(pipefd[0]);
    dup2(pipefd[1], STDERR_FILENO);
    int devnull = open("/dev/null", O_WRONLY);
    if (devnull >= 0) {
      dup2(devnull, STDOUT_FILENO);
      close(devnull);
    }
    close(pipefd[1]);
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());
    _exit(127);
  }
  close(pipefd[1]);
  std::string err;
  char buf[512];
  ssize_t n = 0;
  while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
    if (err.size() < 2048) err.append(buf, static_cast<size_t>(n));
  }
  close(pipefd[0]);
  int status = 0;
  waitpid(pid, &status, 0);
  while (!err.empty() && (err.back() == '\n' || err.back() == '\r')) {
    err.pop_back();
  }
  if (stderr_out) *stderr_out = err;
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
#endif

}  // namespace

BackupManager::BackupManager(std::string main_db_path, AccountStore* store)
    : main_db_path_(std::move(main_db_path)), store_(store) {
  std::filesystem::path p(main_db_path_);
  db_dir_ = p.parent_path().empty() ? "." : p.parent_path().string();
  scheduler_thread_ = std::thread([this] { SchedulerLoop(); });
}

BackupManager::~BackupManager() {
  stop_.store(true);
  sched_cv_.notify_all();
  if (scheduler_thread_.joinable()) scheduler_thread_.join();
}

void BackupManager::SchedulerLoop() {
  while (!stop_.load()) {
    {
      std::unique_lock<std::mutex> lock(sched_mutex_);
      sched_cv_.wait_for(lock, std::chrono::seconds(60),
                         [this] { return stop_.load(); });
    }
    if (stop_.load() || !store_) break;

    const auto cfg = store_->GetBackupConfig();
    if (!cfg.enabled || cfg.host.empty()) continue;

    std::string today;
    const int hour = CurrentUtcHour(&today);
    if (hour == cfg.schedule_hour && last_auto_day_ != today) {
      last_auto_day_ = today;
      std::string filename;
      std::string err;
      LOG_INFO("Running scheduled daily Torobyte FTP backup...");
      if (!RunFtpBackupNow(&filename, &err)) {
        LOG_WARN("Scheduled daily Torobyte FTP backup failed: {}", err);
      } else {
        LOG_INFO("Scheduled daily Torobyte FTP backup uploaded: {}", filename);
      }
    }
  }
}

bool BackupManager::CreateArchiveFile(const std::string& out_tar_path,
                                      std::string* out_filename,
                                      std::string* error) {
#ifdef _WIN32
  (void)out_tar_path;
  (void)out_filename;
  if (error) *error = "backup_not_supported_on_windows";
  return false;
#else
  const std::string stamp = TimestampNow("%Y%m%d-%H%M%S");
  const std::string filename = "torobyte-backup-" + stamp + ".tar.gz";
  if (out_filename) *out_filename = filename;

  const std::filesystem::path stage =
      std::filesystem::temp_directory_path() / ("torobyte_bkp_" + stamp);
  std::error_code ec;
  std::filesystem::remove_all(stage, ec);
  std::filesystem::create_directories(stage / "db", ec);
  if (ec) {
    if (error) *error = "cannot_create_staging";
    return false;
  }

  auto cleanup = [&] { std::filesystem::remove_all(stage, ec); };
  std::vector<std::string> included;

  // 1. Online consistent SQLite backups
  if (!OnlineBackupSqlite(main_db_path_,
                          (stage / "db" / "crossdesk-server.db").string(),
                          error)) {
    cleanup();
    return false;
  }
  if (std::filesystem::exists(stage / "db" / "crossdesk-server.db", ec)) {
    included.push_back("db/crossdesk-server.db");
  }

  if (store_ && !store_->AccountsDbPath().empty()) {
    if (!OnlineBackupSqlite(store_->AccountsDbPath(),
                            (stage / "db" / "torobyte_accounts.db").string(),
                            error)) {
      cleanup();
      return false;
    }
    if (std::filesystem::exists(stage / "db" / "torobyte_accounts.db", ec)) {
      included.push_back("db/torobyte_accounts.db");
    }
  }

  // 2. Vault key and admin password override
  for (const char* name : {"torobyte_vault.key", "admin_password.json"}) {
    std::filesystem::path src = std::filesystem::path(db_dir_) / name;
    if (std::filesystem::is_regular_file(src, ec)) {
      std::filesystem::copy_file(
          src, stage / "db" / name,
          std::filesystem::copy_options::overwrite_existing, ec);
      if (!ec) included.push_back(std::string("db/") + name);
    }
  }

  // 3. Optional host config snapshot (.env, docker-compose.yml) if mounted
  const std::filesystem::path host_cfg("/var/lib/crossdesk/host-config");
  if (std::filesystem::is_directory(host_cfg, ec)) {
    std::filesystem::create_directories(stage / "config", ec);
    for (const char* name : {".env", "docker-compose.yml", "compose.yaml"}) {
      std::filesystem::path src = host_cfg / name;
      if (std::filesystem::is_regular_file(src, ec)) {
        std::filesystem::copy_file(
            src, stage / "config" / name,
            std::filesystem::copy_options::overwrite_existing, ec);
        if (!ec) included.push_back(std::string("config/") + name);
      }
    }
  }

  // 4. Write manifest.json
  {
    nlohmann::json manifest = {{"format", "torobyte-remote-backup-v1"},
                               {"created_utc", TimestampNow("%Y-%m-%dT%H:%M:%SZ")},
                               {"files", included}};
    std::ofstream mf(stage / "manifest.json", std::ios::binary | std::ios::trunc);
    mf << manifest.dump(2) << "\n";
  }

  std::string tar_err;
  const bool ok =
      RunProcessNoShell({"tar", "-czf", out_tar_path, "-C", stage.string(), "."},
                        &tar_err);
  cleanup();
  if (!ok) {
    if (error) *error = tar_err.empty() ? "tar_failed" : tar_err;
    return false;
  }
  return true;
#endif
}

bool BackupManager::CreateArchiveBytes(std::string* filename,
                                       std::string* archive_bytes,
                                       std::string* error) {
  std::lock_guard<std::mutex> lock(backup_mutex_);
  const std::string stamp = TimestampNow("%Y%m%d-%H%M%S");
  const std::filesystem::path tmp_tar =
      std::filesystem::temp_directory_path() /
      ("torobyte_dl_" + stamp + ".tar.gz");
  std::error_code ec;

  if (!CreateArchiveFile(tmp_tar.string(), filename, error)) {
    std::filesystem::remove(tmp_tar, ec);
    return false;
  }
  std::ifstream in(tmp_tar, std::ios::binary);
  if (!in) {
    std::filesystem::remove(tmp_tar, ec);
    if (error) *error = "cannot_read_archive";
    return false;
  }
  archive_bytes->assign((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
  in.close();
  std::filesystem::remove(tmp_tar, ec);
  return true;
}

bool BackupManager::UploadFileToFtp(const BackupConfig& cfg,
                                    const std::string& local_path,
                                    const std::string& remote_filename,
                                    std::string* error) {
#ifdef _WIN32
  (void)cfg;
  (void)local_path;
  (void)remote_filename;
  if (error) *error = "ftp_not_supported_on_windows";
  return false;
#else
  if (cfg.host.empty()) {
    if (error) *error = "ftp_host_required";
    return false;
  }
  std::string dir = cfg.remote_dir;
  if (dir.empty()) dir = "/";
  if (dir.front() != '/') dir.insert(dir.begin(), '/');
  if (dir.back() != '/') dir.push_back('/');

  const std::string url = "ftp://" + cfg.host + ":" + std::to_string(cfg.port) +
                          dir + remote_filename;

  const std::filesystem::path cfg_path =
      std::filesystem::temp_directory_path() /
      ("torobyte_curl_" + TimestampNow("%Y%m%d%H%M%S") + ".cfg");
  {
    std::ofstream out(cfg_path, std::ios::binary | std::ios::trunc);
    if (!out) {
      if (error) *error = "cannot_create_curl_config";
      return false;
    }
    out << "url = \"" << EscapeCurlConfigValue(url) << "\"\n";
    if (!cfg.username.empty() || !cfg.password.empty()) {
      out << "user = \""
          << EscapeCurlConfigValue(cfg.username + ":" + cfg.password) << "\"\n";
    }
    out.close();
    chmod(cfg_path.c_str(), 0600);
  }

  std::vector<std::string> args = {
      "curl",        "--silent",         "--show-error",     "--fail",
      "--ftp-create-dirs",
      "--connect-timeout", "20",
      "--max-time",  "300",
      "-K",          cfg_path.string(),
      "-T",          local_path};
  if (cfg.protocol == "ftps") {
    args.push_back("--ssl-reqd");
  }

  std::string curl_err;
  const bool ok = RunProcessNoShell(args, &curl_err);
  std::error_code ec;
  std::filesystem::remove(cfg_path, ec);
  if (!ok) {
    if (error) *error = curl_err.empty() ? "ftp_upload_failed" : curl_err;
    return false;
  }
  return true;
#endif
}

bool BackupManager::RunFtpBackupNow(std::string* out_filename,
                                    std::string* error) {
  std::lock_guard<std::mutex> lock(backup_mutex_);
  if (!store_) {
    if (error) *error = "store_unavailable";
    return false;
  }
  const auto cfg = store_->GetBackupConfig();
  if (cfg.host.empty()) {
    if (error) *error = "ftp_host_required";
    store_->RecordBackupRun("error", "Servidor FTP no configurado", "");
    return false;
  }

  const std::string stamp = TimestampNow("%Y%m%d-%H%M%S");
  const std::filesystem::path tmp_tar =
      std::filesystem::temp_directory_path() /
      ("torobyte_ftp_" + stamp + ".tar.gz");
  std::error_code ec;

  std::string filename;
  std::string err;
  if (!CreateArchiveFile(tmp_tar.string(), &filename, &err)) {
    std::filesystem::remove(tmp_tar, ec);
    store_->RecordBackupRun("error", err, "");
    if (error) *error = err;
    return false;
  }

  const bool uploaded = UploadFileToFtp(cfg, tmp_tar.string(), filename, &err);
  std::filesystem::remove(tmp_tar, ec);
  if (!uploaded) {
    store_->RecordBackupRun("error", err, filename);
    if (error) *error = err;
    return false;
  }

  store_->RecordBackupRun("ok", "Respaldo subido correctamente al FTP", filename);
  if (out_filename) *out_filename = filename;
  return true;
}
