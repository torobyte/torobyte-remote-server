#include "alert_monitor.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "log.h"

namespace {

int64_t NowSeconds() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

#ifndef _WIN32
bool RunCurlNoShell(const std::vector<std::string>& args,
                    std::string* stderr_out) {
  int pipefd[2]{-1, -1};
  if (pipe(pipefd) != 0) {
    if (stderr_out) *stderr_out = "pipe_failed";
    return false;
  }
  pid_t pid = fork();
  if (pid < 0) {
    close(pipefd[0]);
    close(pipefd[1]);
    if (stderr_out) *stderr_out = "fork_failed";
    return false;
  }
  if (pid == 0) {
    close(pipefd[0]);
    int devnull = open("/dev/null", O_RDONLY);
    if (devnull >= 0) {
      dup2(devnull, STDIN_FILENO);
      close(devnull);
    }
    dup2(pipefd[1], STDOUT_FILENO);
    dup2(pipefd[1], STDERR_FILENO);
    close(pipefd[1]);
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());
    _exit(127);
  }
  close(pipefd[1]);
  std::string output;
  char buf[512];
  ssize_t n = 0;
  while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
    if (output.size() < 2048) output.append(buf, static_cast<size_t>(n));
  }
  close(pipefd[0]);
  int status = 0;
  while (waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) break;
  }
  if (stderr_out) *stderr_out = output;
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
#else
bool RunCurlNoShell(const std::vector<std::string>&, std::string* stderr_out) {
  if (stderr_out) *stderr_out = "unsupported_on_windows_server";
  return false;
}
#endif

}  // namespace

AlertMonitor::AlertMonitor(AccountStore* store, PresenceManager* presence)
    : store_(store), presence_(presence) {
  worker_ = std::thread([this]() { WorkerLoop(); });
}

AlertMonitor::~AlertMonitor() {
  stop_.store(true);
  cv_.notify_all();
  if (worker_.joinable()) worker_.join();
}

void AlertMonitor::WorkerLoop() {
  while (!stop_.load()) {
    int wait_secs = 60;
    try {
      if (store_) {
        const auto cfg = store_->GetAlertConfig();
        wait_secs = std::clamp(cfg.check_interval_seconds, 15, 600);
        if (cfg.enabled) {
          CheckCriticalDevicesOnce();
        }
        CheckExpiringLicensesOnce();
      }
    } catch (const std::exception& e) {
      LOG_WARN("AlertMonitor tick error: {}", e.what());
    }
    std::unique_lock<std::mutex> lock(cv_mutex_);
    cv_.wait_for(lock, std::chrono::seconds(wait_secs),
                 [this]() { return stop_.load(); });
  }
}

void AlertMonitor::CheckCriticalDevicesOnce() {
  if (!store_) return;
  const auto cfg = store_->GetAlertConfig();
  if (!cfg.enabled) return;

  const auto watches = store_->ListCriticalDevices();
  const auto telemetry = store_->GetAllTelemetryMap();
  const int64_t now = NowSeconds();

  for (const auto& w : watches) {
    bool online = presence_ ? presence_->IsOnline(w.device_id) : false;
    if (!online) {
      auto it = telemetry.find(w.device_id);
      if (it != telemetry.end() && now - it->second.updated_at <= 120) {
        online = true;
      }
    }

    if (online) {
      first_offline_seen_.erase(w.device_row_id);
      if (w.last_alert_state == "offline") {
        store_->UpdateDeviceAlertState(w.device_row_id, "ok", now);
        const std::string title =
            "[RECUPERADO] " + w.device_name + " (" + w.device_id + ")";
        const std::string msg = "El equipo crítico " + w.device_name +
                                " (ID " + w.device_id + ", carpeta " +
                                w.folder_name + ") volvió a estar EN LÍNEA.";
        std::string status = "solo registro";
        if (cfg.notify_recovery) {
          bool ok = false;
          nlohmann::json payload = {
              {"event", "recovery"},
              {"title", title},
              {"text", msg},
              {"content", title + "\n" + msg},
              {"device_id", w.device_id},
              {"device_name", w.device_name},
              {"folder_name", w.folder_name},
              {"company_name", w.company_name},
              {"timestamp", now},
          };
          status = DispatchChannels(cfg, title, msg, payload, &ok);
        }
        store_->RecordAlertEvent(w.device_id, w.device_name, w.company_name,
                                 w.folder_name, "recovery", msg, status);
      }
      continue;
    }

    // Device is offline.
    auto it_off = first_offline_seen_.find(w.device_row_id);
    if (it_off == first_offline_seen_.end()) {
      first_offline_seen_[w.device_row_id] = now;
      continue;
    }
    const int64_t offline_secs = now - it_off->second;
    const int64_t threshold_secs =
        static_cast<int64_t>(std::max(1, w.alert_offline_minutes)) * 60;
    if (offline_secs >= threshold_secs && w.last_alert_state != "offline") {
      store_->UpdateDeviceAlertState(w.device_row_id, "offline", now);
      const int mins_down = static_cast<int>(offline_secs / 60);
      const std::string title =
          "[ALERTA CRÍTICA] " + w.device_name + " desconectado";
      const std::string msg =
          "El equipo crítico " + w.device_name + " (ID " + w.device_id +
          ", carpeta " + w.folder_name + ") lleva " +
          std::to_string(std::max(1, mins_down)) +
          " min sin conexión en Torobyte Remoto.";
      bool ok = false;
      nlohmann::json payload = {
          {"event", "offline"},
          {"title", title},
          {"text", msg},
          {"content", title + "\n" + msg},
          {"device_id", w.device_id},
          {"device_name", w.device_name},
          {"folder_name", w.folder_name},
          {"company_name", w.company_name},
          {"offline_minutes", std::max(1, mins_down)},
          {"timestamp", now},
      };
      const std::string status = DispatchChannels(cfg, title, msg, payload, &ok);
      store_->RecordAlertEvent(w.device_id, w.device_name, w.company_name,
                               w.folder_name, "offline", msg, status);
      LOG_WARN("Critical device alert fired for {} ({}): {}", w.device_name,
               w.device_id, status);
    }
  }
}

std::string AlertMonitor::DispatchChannels(const AlertConfig& cfg,
                                           const std::string& title,
                                           const std::string& body,
                                           const nlohmann::json& payload,
                                           bool* any_success) {
  std::vector<std::string> results;
  bool ok_any = false;

  // 1. Webhook (Slack / Discord / n8n / Custom JSON POST)
  if (!cfg.webhook_url.empty() &&
      (cfg.webhook_url.rfind("https://", 0) == 0 ||
       cfg.webhook_url.rfind("http://", 0) == 0)) {
    std::string err;
    const std::string dumped = payload.dump();
    const bool ok = RunCurlNoShell(
        {"curl", "-sS", "--fail", "--max-time", "10", "-X", "POST", "-H",
         "Content-Type: application/json", "-d", dumped, cfg.webhook_url},
        &err);
    results.push_back(ok ? "Webhook: OK" : ("Webhook: Error"));
    if (ok) ok_any = true;
  }

  // 2. Telegram Bot API
  if (!cfg.telegram_bot_token.empty() && !cfg.telegram_chat_id.empty()) {
    std::string err;
    const std::string url =
        "https://api.telegram.org/bot" + cfg.telegram_bot_token + "/sendMessage";
    const std::string tg_body =
        nlohmann::json{{"chat_id", cfg.telegram_chat_id},
                       {"text", title + "\n\n" + body}}
            .dump();
    const bool ok = RunCurlNoShell(
        {"curl", "-sS", "--fail", "--max-time", "10", "-X", "POST", "-H",
         "Content-Type: application/json", "-d", tg_body, url},
        &err);
    results.push_back(ok ? "Telegram: OK" : ("Telegram: Error"));
    if (ok) ok_any = true;
  }

  // 3. SMTP Email via curl
  if (!cfg.smtp_host.empty() && !cfg.smtp_to.empty() && !cfg.smtp_from.empty()) {
    const std::string tmp_mail =
        "/tmp/torobyte_alert_" + std::to_string(NowSeconds()) + ".eml";
    {
      std::ofstream out(tmp_mail, std::ios::binary | std::ios::trunc);
      out << "From: " << cfg.smtp_from << "\r\n";
      out << "To: " << cfg.smtp_to << "\r\n";
      out << "Subject: " << title << "\r\n";
      out << "Content-Type: text/plain; charset=UTF-8\r\n\r\n";
      out << body << "\r\n";
    }
    const std::string scheme = (cfg.smtp_port == 465) ? "smtps://" : "smtp://";
    std::vector<std::string> args = {
        "curl", "-sS", "--fail", "--max-time", "12", "--url",
        scheme + cfg.smtp_host + ":" + std::to_string(cfg.smtp_port),
        "--mail-from", cfg.smtp_from, "--mail-rcpt", cfg.smtp_to,
        "--upload-file", tmp_mail};
    if (cfg.smtp_port == 587) args.push_back("--ssl-reqd");
    if (!cfg.smtp_user.empty()) {
      args.push_back("--user");
      args.push_back(cfg.smtp_user + ":" + cfg.smtp_pass);
    }
    std::string err;
    const bool ok = RunCurlNoShell(args, &err);
    std::error_code ec;
    std::filesystem::remove(tmp_mail, ec);
    results.push_back(ok ? "Email: OK" : ("Email: Error"));
    if (ok) ok_any = true;
  }

  if (any_success) *any_success = ok_any;
  if (results.empty()) return "Sin canales configurados";
  std::ostringstream oss;
  for (size_t i = 0; i < results.size(); ++i) {
    if (i > 0) oss << " · ";
    oss << results[i];
  }
  return oss.str();
}

bool AlertMonitor::SendTestAlert(std::string* summary_out) {
  if (!store_) {
    if (summary_out) *summary_out = "store_unavailable";
    return false;
  }
  const auto cfg = store_->GetAlertConfig();
  const int64_t now = NowSeconds();
  const std::string title = "[PRUEBA] Alerta de monitoreo Torobyte Remoto";
  const std::string body =
      "Esta es una alerta de prueba enviada desde el Panel de Administración de Torobyte Remoto. Si recibes este mensaje, el canal funciona correctamente.";
  nlohmann::json payload = {
      {"event", "test"},
      {"title", title},
      {"text", body},
      {"content", title + "\n" + body},
      {"timestamp", now},
  };
  bool any_ok = false;
  const std::string status = DispatchChannels(cfg, title, body, payload, &any_ok);
  store_->RecordAlertEvent("000000000", "Prueba de sistema", "Torobyte",
                           "Monitoreo", "test", body, status);
  if (summary_out) *summary_out = status;
  return any_ok;
}

int AlertMonitor::SendExpiryRemindersNow(std::string* summary_out) {
  if (!store_) {
    if (summary_out) *summary_out = "store_unavailable";
    return 0;
  }
  const auto cfg = store_->GetAlertConfig();
  const auto accounts = store_->ListAccountsNeedingExpiryReminder();
  if (accounts.empty()) {
    if (summary_out) *summary_out = "No hay licencias pendientes de aviso (7d / 1d).";
    return 0;
  }
  int sent = 0;
  const int64_t now = NowSeconds();
  for (const auto& a : accounts) {
    const std::string tag = (a.reminder_level == 1) ? "VENCE MAÑANA (1 día)" : "POR VENCER (≤ 7 días)";
    const std::string title = "[LICENCIA " + tag + "] " +
                              (a.company_name.empty() ? a.username : a.company_name);
    const std::string body =
        "La licencia del cliente " +
        (a.display_name.empty() ? a.username : a.display_name) +
        " (" + a.username + ", Plan " + a.plan_name +
        (a.company_name.empty() ? "" : (", empresa " + a.company_name)) +
        ") vence en " + std::to_string(std::max(1, a.days_remaining)) +
        " día(s). Recuerda gestionar la renovación.";
    nlohmann::json payload = {
        {"event", "license_expiry_reminder"},
        {"level_days", a.reminder_level},
        {"username", a.username},
        {"company_name", a.company_name},
        {"plan_name", a.plan_name},
        {"days_remaining", a.days_remaining},
        {"title", title},
        {"text", body},
        {"content", title + "\n" + body},
        {"timestamp", now},
    };
    bool ok = false;
    const std::string ch = DispatchChannels(cfg, title, body, payload, &ok);
    store_->MarkAccountExpiryNotified(a.user_id, a.reminder_level);
    store_->RecordAlertEvent("000000000", a.username, a.company_name,
                             "Licencias", "expiry", body, ch);
    store_->RecordAuditLog("system", "license_expiry_reminder", a.username,
                           tag + " · " + ch);
    ++sent;
  }
  if (summary_out) {
    *summary_out = "Recordatorios enviados para " + std::to_string(sent) + " cuenta(s).";
  }
  return sent;
}

void AlertMonitor::CheckExpiringLicensesOnce() {
  static int64_t last_check_ts = 0;
  const int64_t now = NowSeconds();
  if (now - last_check_ts < 1800) return;  // Check every 30 min
  last_check_ts = now;
  std::string summary;
  const int count = SendExpiryRemindersNow(&summary);
  if (count > 0) {
    LOG_INFO("License expiry reminders processed: {}", summary);
  }
}
