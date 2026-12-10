#include "backup_manager.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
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
bool RunProcessNoShellCapture(const std::vector<std::string>& args,
                              std::string* stdout_out,
                              std::string* stderr_out) {
  int out_pipe[2]{-1, -1};
  int err_pipe[2]{-1, -1};
  if (pipe(out_pipe) != 0) {
    if (stderr_out) *stderr_out = "pipe failed";
    return false;
  }
  if (pipe(err_pipe) != 0) {
    close(out_pipe[0]);
    close(out_pipe[1]);
    if (stderr_out) *stderr_out = "pipe failed";
    return false;
  }
  pid_t pid = fork();
  if (pid < 0) {
    close(out_pipe[0]);
    close(out_pipe[1]);
    close(err_pipe[0]);
    close(err_pipe[1]);
    if (stderr_out) *stderr_out = "fork failed";
    return false;
  }
  if (pid == 0) {
    close(out_pipe[0]);
    close(err_pipe[0]);
    dup2(out_pipe[1], STDOUT_FILENO);
    dup2(err_pipe[1], STDERR_FILENO);
    close(out_pipe[1]);
    close(err_pipe[1]);
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());
    _exit(127);
  }
  close(out_pipe[1]);
  close(err_pipe[1]);
  std::string out, err;
  char buf[4096];
  ssize_t n = 0;
  while ((n = read(out_pipe[0], buf, sizeof(buf))) > 0) {
    if (out.size() < 2 * 1024 * 1024) out.append(buf, static_cast<size_t>(n));
  }
  while ((n = read(err_pipe[0], buf, sizeof(buf))) > 0) {
    if (err.size() < 4096) err.append(buf, static_cast<size_t>(n));
  }
  close(out_pipe[0]);
  close(err_pipe[0]);
  int status = 0;
  waitpid(pid, &status, 0);
  while (!err.empty() && (err.back() == '\n' || err.back() == '\r')) {
    err.pop_back();
  }
  if (stdout_out) *stdout_out = std::move(out);
  if (stderr_out) *stderr_out = std::move(err);
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool RunProcessNoShell(const std::vector<std::string>& args,
                       std::string* stderr_out) {
  std::string ignored_out;
  return RunProcessNoShellCapture(args, &ignored_out, stderr_out);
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
    if (!cfg.enabled) continue;
    if (cfg.host.empty() && !cfg.send_to_telegram && !cfg.send_to_email) continue;

    std::string today;
    const int hour = CurrentUtcHour(&today);
    if (hour == cfg.schedule_hour && last_auto_day_ != today) {
      last_auto_day_ = today;
      std::string filename;
      std::string err;
      if (!cfg.host.empty()) {
        LOG_INFO("Running scheduled daily Torobyte FTP backup...");
        if (!RunFtpBackupNow(&filename, &err)) {
          LOG_WARN("Scheduled daily Torobyte FTP backup failed: {}", err);
        } else {
          LOG_INFO("Scheduled daily Torobyte FTP backup uploaded: {}", filename);
        }
      }
      if (cfg.send_to_telegram || cfg.send_to_email) {
        std::string summary;
        if (!RunNotifyBackupNow(&filename, &summary, &err)) {
          LOG_WARN("Scheduled daily Telegram/Email backup failed: {}", err);
        } else {
          LOG_INFO("Scheduled daily Telegram/Email backup completed: {}", summary);
        }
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

bool BackupManager::RunNotifyBackupNow(std::string* out_filename,
                                       std::string* summary,
                                       std::string* error) {
#ifdef _WIN32
  (void)out_filename;
  (void)summary;
  if (error) *error = "not_supported_on_windows";
  return false;
#else
  std::lock_guard<std::mutex> lock(backup_mutex_);
  if (!store_) {
    if (error) *error = "store_unavailable";
    return false;
  }
  const auto alert_cfg = store_->GetAlertConfig();
  const auto bkp_cfg = store_->GetBackupConfig();
  const bool want_tg = !alert_cfg.telegram_bot_token.empty() && !alert_cfg.telegram_chat_id.empty();
  const bool want_mail = !alert_cfg.smtp_host.empty() && !alert_cfg.smtp_to.empty() && !alert_cfg.smtp_from.empty();
  if (!want_tg && !want_mail) {
    if (error) *error = "Configura primero Telegram o Correo SMTP en Alertas y Monitoreo.";
    return false;
  }

  const std::string stamp = TimestampNow("%Y%m%d-%H%M%S");
  const std::filesystem::path tmp_tar =
      std::filesystem::temp_directory_path() / ("torobyte_notify_" + stamp + ".tar.gz");
  std::error_code ec;
  std::string filename, err;
  if (!CreateArchiveFile(tmp_tar.string(), &filename, &err)) {
    std::filesystem::remove(tmp_tar, ec);
    if (error) *error = err;
    return false;
  }
  const uint64_t fsize = std::filesystem::file_size(tmp_tar, ec);
  std::vector<std::string> results;
  bool any_ok = false;

  if (want_tg && (bkp_cfg.send_to_telegram || !want_mail)) {
    const std::string url =
        "https://api.telegram.org/bot" + alert_cfg.telegram_bot_token + "/sendDocument";
    const std::string caption =
        "📦 Respaldo automático Torobyte Remoto (" + filename + ", " +
        std::to_string((fsize + 1023) / 1024) + " KB)";
    std::string tg_err;
    const bool ok = RunProcessNoShell(
        {"curl", "-sS", "--fail", "--max-time", "120", "-F",
         "chat_id=" + alert_cfg.telegram_chat_id, "-F", "caption=" + caption,
         "-F", "document=@" + tmp_tar.string(), url},
        &tg_err);
    results.push_back(ok ? "Telegram: Archivo enviado OK" : ("Telegram: Error"));
    if (ok) any_ok = true;
  }

  if (want_mail && (bkp_cfg.send_to_email || !want_tg)) {
    const std::string tmp_eml =
        (std::filesystem::temp_directory_path() / ("torobyte_bkp_" + stamp + ".eml")).string();
    {
      std::ofstream out(tmp_eml, std::ios::binary | std::ios::trunc);
      out << "From: " << alert_cfg.smtp_from << "\r\n";
      out << "To: " << alert_cfg.smtp_to << "\r\n";
      out << "Subject: [Respaldo Torobyte Remoto] " << filename << "\r\n";
      out << "Content-Type: text/plain; charset=UTF-8\r\n\r\n";
      out << "Se generó correctamente el respaldo diario de Torobyte Remoto.\r\n"
          << "Archivo: " << filename << "\r\n"
          << "Tamaño: " << ((fsize + 1023) / 1024) << " KB\r\n"
          << "Incluye: crossdesk-server.db, torobyte_accounts.db, torobyte_vault.key y admin_password.json.\r\n";
    }
    const std::string scheme = (alert_cfg.smtp_port == 465) ? "smtps://" : "smtp://";
    std::vector<std::string> args = {
        "curl", "-sS", "--fail", "--max-time", "20", "--url",
        scheme + alert_cfg.smtp_host + ":" + std::to_string(alert_cfg.smtp_port),
        "--mail-from", alert_cfg.smtp_from, "--mail-rcpt", alert_cfg.smtp_to,
        "--upload-file", tmp_eml};
    if (alert_cfg.smtp_port == 587) args.push_back("--ssl-reqd");
    if (!alert_cfg.smtp_user.empty()) {
      args.push_back("--user");
      args.push_back(alert_cfg.smtp_user + ":" + alert_cfg.smtp_pass);
    }
    std::string mail_err;
    const bool ok = RunProcessNoShell(args, &mail_err);
    std::filesystem::remove(tmp_eml, ec);
    results.push_back(ok ? "Correo SMTP: Enviado OK" : ("Correo SMTP: Error"));
    if (ok) any_ok = true;
  }

  std::filesystem::remove(tmp_tar, ec);
  std::ostringstream oss;
  for (size_t i = 0; i < results.size(); ++i) {
    if (i > 0) oss << " · ";
    oss << results[i];
  }
  const std::string msg = oss.str();
  store_->RecordBackupRun(any_ok ? "ok" : "error", msg, filename);
  if (out_filename) *out_filename = filename;
  if (summary) *summary = msg;
  if (!any_ok && error) *error = msg;
  return any_ok;
#endif
}

std::string BackupManager::ComputeSha256Hex(const std::string& data) {
  unsigned char digest[EVP_MAX_MD_SIZE]{};
  unsigned int digest_len = 0;
  if (EVP_Digest(data.data(), data.size(), digest, &digest_len, EVP_sha256(),
                 nullptr) != 1) {
    return "";
  }
  std::ostringstream oss;
  oss << std::hex << std::setfill('0');
  for (unsigned int i = 0; i < digest_len; ++i) {
    oss << std::setw(2) << static_cast<unsigned int>(digest[i]);
  }
  return oss.str();
}

static std::vector<std::string> BuildMigrationCandidateUrls(const std::string& raw) {
  std::string s = raw;
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
  if (s.empty()) return {};
  for (unsigned char c : s) {
    if (c <= 0x20 || c == '"' || c == '\'' || c == '\\' || c == '`') return {};
  }
  if (s.rfind("http://", 0) != 0 && s.rfind("https://", 0) != 0) {
    s = "https://" + s;
  }
  while (!s.empty() && s.back() == '/') s.pop_back();
  auto pos = s.find("://");
  if (pos == std::string::npos) return {};
  auto slash = s.find('/', pos + 3);
  if (slash != std::string::npos) s = s.substr(0, slash);
  const std::string hostport = s.substr(pos + 3);
  if (hostport.empty()) return {};
  const bool has_port =
      (hostport.front() == '[')
          ? (hostport.find("]:") != std::string::npos)
          : (hostport.find(':') != std::string::npos);
  if (has_port) {
    return {s};
  }
  // No explicit port: try direct admin port 9099 first, then HTTPS 443 (Nginx proxy).
  return {s + ":9099", s};
}

std::string BackupManager::NormalizeMigrationTargetUrl(const std::string& raw) {
  const auto candidates = BuildMigrationCandidateUrls(raw);
  return candidates.empty() ? std::string{} : candidates.front();
}

bool BackupManager::TestMigrationTarget(const std::string& target_url,
                                        const std::string& migration_token,
                                        std::string* remote_json,
                                        std::string* error) {
#ifdef _WIN32
  (void)target_url;
  (void)migration_token;
  (void)remote_json;
  if (error) *error = "migration_not_supported_on_windows";
  return false;
#else
  const auto candidates = BuildMigrationCandidateUrls(target_url);
  if (candidates.empty()) {
    if (error) *error = "invalid_target_url";
    return false;
  }
  if (migration_token.size() < 16) {
    if (error) *error = "invalid_migration_token";
    return false;
  }
  std::string last_err;
  for (const auto& base : candidates) {
    const std::string url = base + "/api/admin/migrate/ping";
    const std::filesystem::path cfg_path =
        std::filesystem::temp_directory_path() /
        ("torobyte_mig_ping_" + TimestampNow("%Y%m%d%H%M%S") + ".cfg");
    {
      std::ofstream out(cfg_path, std::ios::binary | std::ios::trunc);
      if (!out) {
        if (error) *error = "cannot_create_curl_config";
        return false;
      }
      out << "url = \"" << EscapeCurlConfigValue(url) << "\"\n";
      out << "header = \"X-Torobyte-Migration-Token: "
          << EscapeCurlConfigValue(migration_token) << "\"\n";
      out.close();
      chmod(cfg_path.c_str(), 0600);
    }
    std::string out_body, err_text;
    const bool ok = RunProcessNoShellCapture(
        {"curl", "-k", "--silent", "--show-error", "--connect-timeout", "10",
         "--max-time", "20", "-w", "\n%{http_code}", "-K", cfg_path.string()},
        &out_body, &err_text);
    std::error_code ec;
    std::filesystem::remove(cfg_path, ec);
    if (!ok) {
      last_err = base + " -> " + (err_text.empty() ? "target_unreachable" : err_text);
      continue;
    }
    long http_code = 0;
    auto nl = out_body.rfind('\n');
    std::string body_only = out_body;
    if (nl != std::string::npos) {
      try {
        http_code = std::stol(out_body.substr(nl + 1));
      } catch (...) {
        http_code = 0;
      }
      body_only = out_body.substr(0, nl);
    }
    if (remote_json) *remote_json = body_only;
    if (http_code >= 200 && http_code < 300) {
      return true;
    }
    last_err = base + " -> http_" + std::to_string(http_code) +
               (body_only.empty() ? "" : (": " + body_only));
    // If the server explicitly rejected the token (401), don't retry other port.
    if (http_code == 401) break;
  }
  if (error) *error = last_err.empty() ? "target_unreachable" : last_err;
  return false;
#endif
}

bool BackupManager::PushMigrationToServer(const std::string& target_url,
                                          const std::string& migration_token,
                                          bool include_admin_password,
                                          MigrationPushResult* result) {
  if (!result) return false;
  *result = MigrationPushResult{};
#ifdef _WIN32
  (void)target_url;
  (void)migration_token;
  (void)include_admin_password;
  result->error = "migration_not_supported_on_windows";
  return false;
#else
  std::lock_guard<std::mutex> lock(backup_mutex_);
  const auto candidates = BuildMigrationCandidateUrls(target_url);
  if (candidates.empty()) {
    result->error = "invalid_target_url";
    return false;
  }
  if (migration_token.size() < 16) {
    result->error = "invalid_migration_token";
    return false;
  }

  const std::string stamp = TimestampNow("%Y%m%d-%H%M%S");
  const std::filesystem::path tmp_tar =
      std::filesystem::temp_directory_path() /
      ("torobyte_mig_push_" + stamp + ".tar.gz");
  const std::filesystem::path cfg_path =
      std::filesystem::temp_directory_path() /
      ("torobyte_mig_push_" + stamp + ".cfg");
  std::error_code ec;
  auto cleanup = [&] {
    std::filesystem::remove(tmp_tar, ec);
    std::filesystem::remove(cfg_path, ec);
  };

  std::string filename, err;
  if (!CreateArchiveFile(tmp_tar.string(), &filename, &err)) {
    cleanup();
    result->error = err.empty() ? "archive_failed" : err;
    return false;
  }

  std::string archive_bytes;
  {
    std::ifstream in(tmp_tar, std::ios::binary);
    if (!in) {
      cleanup();
      result->error = "cannot_read_archive";
      return false;
    }
    archive_bytes.assign((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
  }
  result->archive_bytes = archive_bytes.size();
  result->sha256 = ComputeSha256Hex(archive_bytes);
  archive_bytes.clear();
  archive_bytes.shrink_to_fit();

  std::string last_err;
  for (const auto& base : candidates) {
    const std::string url = base + "/api/admin/migrate/receive";
    {
      std::ofstream out(cfg_path, std::ios::binary | std::ios::trunc);
      if (!out) {
        cleanup();
        result->error = "cannot_create_curl_config";
        return false;
      }
      out << "url = \"" << EscapeCurlConfigValue(url) << "\"\n";
      out << "header = \"Content-Type: application/octet-stream\"\n";
      out << "header = \"X-Torobyte-Migration-Token: "
          << EscapeCurlConfigValue(migration_token) << "\"\n";
      out << "header = \"X-Torobyte-Migration-Sha256: "
          << EscapeCurlConfigValue(result->sha256) << "\"\n";
      out << "header = \"X-Torobyte-Include-Admin-Password: "
          << (include_admin_password ? "1" : "0") << "\"\n";
      out.close();
      chmod(cfg_path.c_str(), 0600);
    }

    std::string out_body, err_text;
    const bool ok = RunProcessNoShellCapture(
        {"curl", "-k", "--silent", "--show-error", "-X", "POST",
         "--connect-timeout", "15", "--max-time", "280",
         "--data-binary", "@" + tmp_tar.string(),
         "-w", "\n%{http_code}", "-K", cfg_path.string()},
        &out_body, &err_text);

    if (!ok) {
      last_err = base + " -> " + (err_text.empty() ? "migration_transfer_failed" : err_text);
      continue;
    }
    auto nl = out_body.rfind('\n');
    std::string body_only = out_body;
    result->http_code = 0;
    if (nl != std::string::npos) {
      try {
        result->http_code = std::stol(out_body.substr(nl + 1));
      } catch (...) {
        result->http_code = 0;
      }
      body_only = out_body.substr(0, nl);
    }
    result->remote_response = body_only;
    if (result->http_code >= 200 && result->http_code < 300) {
      cleanup();
      result->ok = true;
      return true;
    }
    last_err = base + " -> remote_http_" + std::to_string(result->http_code) +
               (body_only.empty() ? "" : (": " + body_only));
    if (result->http_code == 401 || result->http_code == 400) break;
  }
  cleanup();
  result->error = last_err.empty() ? "migration_transfer_failed" : last_err;
  return false;
#endif
}

bool BackupManager::ApplyMigrationArchiveBytes(
    const std::string& archive_bytes, const std::string& expected_sha256,
    bool include_admin_password, MigrationApplyResult* result) {
  if (!result) return false;
  *result = MigrationApplyResult{};
#ifdef _WIN32
  (void)archive_bytes;
  (void)expected_sha256;
  (void)include_admin_password;
  result->error = "migration_not_supported_on_windows";
  return false;
#else
  std::lock_guard<std::mutex> lock(backup_mutex_);
  if (archive_bytes.empty()) {
    result->error = "empty_archive";
    return false;
  }
  if (!expected_sha256.empty()) {
    const std::string actual = ComputeSha256Hex(archive_bytes);
    if (actual != expected_sha256) {
      result->error = "sha256_mismatch";
      return false;
    }
  }

  const std::string stamp = TimestampNow("%Y%m%d-%H%M%S");
  const std::filesystem::path stage =
      std::filesystem::temp_directory_path() / ("torobyte_mig_recv_" + stamp);
  const std::filesystem::path tar_path = stage / "incoming.tar.gz";
  const std::filesystem::path extract_dir = stage / "extracted";
  std::error_code ec;
  std::filesystem::remove_all(stage, ec);
  std::filesystem::create_directories(extract_dir, ec);
  auto cleanup = [&] { std::filesystem::remove_all(stage, ec); };

  {
    std::ofstream out(tar_path, std::ios::binary | std::ios::trunc);
    if (!out) {
      cleanup();
      result->error = "cannot_write_incoming_archive";
      return false;
    }
    out.write(archive_bytes.data(), static_cast<std::streamsize>(archive_bytes.size()));
    if (!out.good()) {
      cleanup();
      result->error = "archive_write_failed";
      return false;
    }
  }

  // Inspect archive paths before extraction to prevent ZipSlip / traversal.
  std::string tar_list, tar_err;
  if (!RunProcessNoShellCapture({"tar", "-tzf", tar_path.string()}, &tar_list, &tar_err)) {
    cleanup();
    result->error = tar_err.empty() ? "invalid_tar_archive" : tar_err;
    return false;
  }
  {
    std::istringstream iss(tar_list);
    std::string entry;
    while (std::getline(iss, entry)) {
      if (entry.empty()) continue;
      if (entry.front() == '/' || entry.find("..") != std::string::npos) {
        cleanup();
        result->error = "unsafe_archive_path";
        return false;
      }
    }
  }

  if (!RunProcessNoShell({"tar", "-xzf", tar_path.string(), "-C", extract_dir.string()},
                         &tar_err)) {
    cleanup();
    result->error = tar_err.empty() ? "tar_extract_failed" : tar_err;
    return false;
  }

  const std::filesystem::path src_db_dir = extract_dir / "db";
  if (!std::filesystem::is_regular_file(extract_dir / "manifest.json", ec) ||
      !std::filesystem::is_directory(src_db_dir, ec)) {
    cleanup();
    result->error = "invalid_backup_manifest";
    return false;
  }

  // 1. Safety backup of existing live database files before overwriting.
  const std::filesystem::path live_db_dir(db_dir_);
  const std::filesystem::path safety_dir =
      live_db_dir.parent_path() / ("db-pre-migration-" + stamp);
  std::filesystem::create_directories(safety_dir, ec);
  result->backup_dir = safety_dir.string();
  for (const char* name : {"crossdesk-server.db", "torobyte_accounts.db",
                           "torobyte_vault.key", "admin_password.json"}) {
    const auto live_file = live_db_dir / name;
    if (std::filesystem::is_regular_file(live_file, ec)) {
      std::filesystem::copy_file(
          live_file, safety_dir / name,
          std::filesystem::copy_options::overwrite_existing, ec);
    }
  }

  // 2. Hot in-place SQLite restore using OnlineBackupSqlite (safe even with open handles!).
  std::string restore_err;
  const auto src_main = src_db_dir / "crossdesk-server.db";
  if (std::filesystem::is_regular_file(src_main, ec)) {
    if (!OnlineBackupSqlite(src_main.string(), main_db_path_, &restore_err)) {
      cleanup();
      result->error = restore_err.empty() ? "restore_main_db_failed" : restore_err;
      return false;
    }
    result->restored_files.push_back("db/crossdesk-server.db");
  }

  const auto src_acc = src_db_dir / "torobyte_accounts.db";
  if (store_ && !store_->AccountsDbPath().empty() &&
      std::filesystem::is_regular_file(src_acc, ec)) {
    if (!OnlineBackupSqlite(src_acc.string(), store_->AccountsDbPath(), &restore_err)) {
      cleanup();
      result->error = restore_err.empty() ? "restore_accounts_db_failed" : restore_err;
      return false;
    }
    result->restored_files.push_back("db/torobyte_accounts.db");
  }

  // 3. Copy vault key and (optionally) admin_password.json.
  const auto src_vault = src_db_dir / "torobyte_vault.key";
  if (std::filesystem::is_regular_file(src_vault, ec)) {
    const auto dst_vault = live_db_dir / "torobyte_vault.key";
    std::filesystem::copy_file(
        src_vault, dst_vault,
        std::filesystem::copy_options::overwrite_existing, ec);
    if (!ec) {
      chmod(dst_vault.c_str(), 0600);
      result->restored_files.push_back("db/torobyte_vault.key");
    }
  }

  if (include_admin_password) {
    const auto src_pw = src_db_dir / "admin_password.json";
    if (std::filesystem::is_regular_file(src_pw, ec)) {
      const auto dst_pw = live_db_dir / "admin_password.json";
      std::filesystem::copy_file(
          src_pw, dst_pw,
          std::filesystem::copy_options::overwrite_existing, ec);
      if (!ec) {
        chmod(dst_pw.c_str(), 0600);
        result->restored_files.push_back("db/admin_password.json");
      }
    }
  }

  cleanup();
  result->ok = true;
  return true;
#endif
}
