#include "account_store.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <set>
#include <sstream>
#include <vector>

#include "log.h"

namespace {

int64_t NowSeconds() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string Trim(const std::string& s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return s.substr(a, b - a);
}

std::string ColumnText(sqlite3_stmt* stmt, int col) {
  const unsigned char* text = sqlite3_column_text(stmt, col);
  return text ? reinterpret_cast<const char*>(text) : "";
}

struct StmtGuard {
  sqlite3_stmt* stmt = nullptr;
  ~StmtGuard() {
    if (stmt) sqlite3_finalize(stmt);
  }
};

std::vector<SavedScriptRecord> BuiltinScripts() {
  return {
      {-1, 0, "Reiniciar Spooler de impresión",
       "Reinicia la cola de impresión de Windows y muestra su estado actual.",
       "windows", "powershell",
       "Restart-Service Spooler -Force; Get-Service Spooler | Format-Table Name,Status,StartType -AutoSize",
       true, 0},
      {-2, 0, "Limpiar archivos temporales",
       "Elimina archivos temporales antiguos del usuario y sistema para liberar espacio.",
       "windows", "powershell",
       "Remove-Item -Path \"$env:TEMP\\*\" -Recurse -Force -ErrorAction SilentlyContinue; Remove-Item -Path 'C:\\Windows\\Temp\\*' -Recurse -Force -ErrorAction SilentlyContinue; Write-Output 'Temporales limpiados correctamente.'",
       true, 0},
      {-3, 0, "Vaciar caché DNS (Flush DNS)",
       "Limpia la caché de resolución DNS para resolver problemas de red o navegación.",
       "all", "shell", "ipconfig /flushdns", true, 0},
      {-4, 0, "Revisar servicios automáticos caídos",
       "Lista servicios de Windows configurados como Automáticos que están detenidos.",
       "windows", "powershell",
       "Get-Service | Where-Object {$_.StartType -eq 'Automatic' -and $_.Status -ne 'Running'} | Select-Object Name,DisplayName,Status | Format-Table -AutoSize",
       true, 0},
      {-5, 0, "Espacio libre en todos los discos",
       "Muestra todas las unidades locales, tamaño total y espacio disponible.",
       "windows", "powershell",
       "Get-PSDrive -PSProvider FileSystem | Select-Object Name,@{N='Usado_GB';E={[math]::Round($_.Used/1GB,2)}},@{N='Libre_GB';E={[math]::Round($_.Free/1GB,2)}} | Format-Table -AutoSize",
       true, 0},
      {-6, 0, "Reiniciar equipo (15 seg)",
       "Programa un reinicio seguro del equipo en 15 segundos con aviso al usuario.",
       "windows", "shell",
       "shutdown /r /t 15 /c \"Reinicio programado por Soporte Torobyte\"",
       true, 0},
  };
}

}  // namespace

std::vector<SavedScriptRecord> AccountStore::ListScripts(int64_t user_id) const {
  auto out = BuiltinScripts();
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT id, user_id, name, description, os_target, command_type, "
          "command_text, is_builtin, created_at FROM saved_scripts "
          "WHERE user_id = ? OR user_id = 0 ORDER BY id DESC;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return out;
  }
  sqlite3_bind_int64(g.stmt, 1, user_id);
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    SavedScriptRecord r;
    r.id = sqlite3_column_int64(g.stmt, 0);
    r.user_id = sqlite3_column_int64(g.stmt, 1);
    r.name = ColumnText(g.stmt, 2);
    r.description = ColumnText(g.stmt, 3);
    r.os_target = ColumnText(g.stmt, 4);
    r.command_type = ColumnText(g.stmt, 5);
    r.command_text = ColumnText(g.stmt, 6);
    r.is_builtin = sqlite3_column_int(g.stmt, 7) != 0;
    r.created_at = sqlite3_column_int64(g.stmt, 8);
    out.push_back(std::move(r));
  }
  return out;
}

std::optional<SavedScriptRecord> AccountStore::CreateScript(
    int64_t user_id, const std::string& raw_name, const std::string& raw_desc,
    const std::string& raw_os, const std::string& raw_cmd_type,
    const std::string& raw_cmd_text, std::string* error) {
  const std::string name = Trim(raw_name).substr(0, 100);
  const std::string desc = Trim(raw_desc).substr(0, 240);
  const std::string cmd_text = Trim(raw_cmd_text).substr(0, 4000);
  if (name.empty() || cmd_text.empty()) {
    if (error) *error = "invalid_script";
    return std::nullopt;
  }
  std::string os_target = Trim(raw_os);
  if (os_target != "windows" && os_target != "macos" && os_target != "linux") {
    os_target = "all";
  }
  std::string cmd_type = Trim(raw_cmd_type);
  if (cmd_type != "powershell" && cmd_type != "bash") cmd_type = "shell";
  const int64_t now = NowSeconds();

  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO saved_scripts(user_id, name, description, os_target, "
          "command_type, command_text, is_builtin, created_at) "
          "VALUES(?, ?, ?, ?, ?, ?, 0, ?);",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_int64(g.stmt, 1, user_id);
  sqlite3_bind_text(g.stmt, 2, name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 3, desc.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, os_target.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 5, cmd_type.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 6, cmd_text.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 7, now);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  SavedScriptRecord rec;
  rec.id = sqlite3_last_insert_rowid(db_);
  rec.user_id = user_id;
  rec.name = name;
  rec.description = desc;
  rec.os_target = os_target;
  rec.command_type = cmd_type;
  rec.command_text = cmd_text;
  rec.created_at = now;
  return rec;
}

bool AccountStore::DeleteScript(int64_t user_id, int64_t script_id,
                                std::string* error) {
  if (script_id <= 0) {
    if (error) *error = "cannot_delete_builtin";
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_, "DELETE FROM saved_scripts WHERE id = ? AND user_id = ?;", -1,
          &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int64(g.stmt, 1, script_id);
  sqlite3_bind_int64(g.stmt, 2, user_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  if (sqlite3_changes(db_) == 0) {
    if (error) *error = "not_found";
    return false;
  }
  return true;
}

std::vector<AccountSavedDevice> AccountStore::ListFolderDevicesForUser(
    int64_t user_id, int64_t folder_id, bool require_edit,
    std::string* error) const {
  std::vector<AccountSavedDevice> out;
  std::lock_guard<std::mutex> lock(mutex_);
  bool allowed = false;
  {
    StmtGuard q;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT owner_user_id FROM folders WHERE id = ?;",
            -1, &q.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(q.stmt, 1, folder_id);
      if (sqlite3_step(q.stmt) == SQLITE_ROW) {
        if (sqlite3_column_int64(q.stmt, 0) == user_id) allowed = true;
      }
    }
  }
  if (!allowed) {
    StmtGuard q;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT permission FROM folder_shares WHERE folder_id = ? AND shared_with_user_id = ?;",
            -1, &q.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(q.stmt, 1, folder_id);
      sqlite3_bind_int64(q.stmt, 2, user_id);
      if (sqlite3_step(q.stmt) == SQLITE_ROW) {
        const std::string perm = ColumnText(q.stmt, 0);
        if (!require_edit || perm == "edit") allowed = true;
      }
    }
  }
  if (!allowed) {
    if (error) *error = "forbidden";
    return out;
  }
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT id, folder_id, name, device_id, notes FROM saved_devices "
          "WHERE folder_id = ? ORDER BY name COLLATE NOCASE ASC;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return out;
  }
  sqlite3_bind_int64(g.stmt, 1, folder_id);
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    AccountSavedDevice d;
    d.id = sqlite3_column_int64(g.stmt, 0);
    d.folder_id = sqlite3_column_int64(g.stmt, 1);
    d.name = ColumnText(g.stmt, 2);
    d.device_id = ColumnText(g.stmt, 3);
    d.notes = ColumnText(g.stmt, 4);
    out.push_back(std::move(d));
  }
  return out;
}

std::vector<AccountSavedDevice> AccountStore::FindPeerDevicesInSameFolders(
    int64_t user_id, const std::string& raw_target_id) const {
  const std::string target = NormalizeDeviceId(raw_target_id);
  std::vector<AccountSavedDevice> out;
  if (target.size() != 9) return out;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  const char* sql = R"SQL(
    SELECT DISTINCT d2.id, d2.folder_id, d2.name, d2.device_id
    FROM saved_devices d1
    JOIN saved_devices d2 ON d2.folder_id = d1.folder_id AND d2.device_id != d1.device_id
    JOIN folders f ON f.id = d1.folder_id
    LEFT JOIN folder_shares fs ON fs.folder_id = f.id AND fs.shared_with_user_id = ?
    WHERE d1.device_id = ? AND (f.owner_user_id = ? OR fs.shared_with_user_id IS NOT NULL);
  )SQL";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) return out;
  sqlite3_bind_int64(g.stmt, 1, user_id);
  sqlite3_bind_text(g.stmt, 2, target.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 3, user_id);
  std::set<std::string> seen;
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    AccountSavedDevice d;
    d.id = sqlite3_column_int64(g.stmt, 0);
    d.folder_id = sqlite3_column_int64(g.stmt, 1);
    d.name = ColumnText(g.stmt, 2);
    d.device_id = ColumnText(g.stmt, 3);
    if (seen.insert(d.device_id).second) out.push_back(std::move(d));
  }
  return out;
}

std::optional<SupportQueueItem> AccountStore::EnqueueSupportRequest(
    const std::string& slug, const std::string& raw_name,
    const std::string& raw_problem, const std::string& raw_dev_id,
    std::string* error) {
  auto prof = FindSoporteRapidoBySlug(slug);
  if (!prof || !prof->enabled) {
    if (error) *error = "not_found";
    return std::nullopt;
  }
  const std::string cname = Trim(raw_name).substr(0, 100);
  const std::string prob = Trim(raw_problem).substr(0, 600);
  const std::string dev = NormalizeDeviceId(raw_dev_id);
  if (cname.empty()) {
    if (error) *error = "name_required";
    return std::nullopt;
  }
  const int64_t now = NowSeconds();
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO sr_support_queue(owner_user_id, slug, client_name, "
          "client_problem, device_id, status, created_at, attended_at) "
          "VALUES(?, ?, ?, ?, ?, 'waiting', ?, 0);",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_int64(g.stmt, 1, prof->user_id);
  sqlite3_bind_text(g.stmt, 2, prof->slug.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 3, cname.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, prob.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 5, dev.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 6, now);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  SupportQueueItem item;
  item.id = sqlite3_last_insert_rowid(db_);
  item.owner_user_id = prof->user_id;
  item.slug = prof->slug;
  item.client_name = cname;
  item.client_problem = prob;
  item.device_id = dev;
  item.status = "waiting";
  item.created_at = now;
  return item;
}

std::vector<SupportQueueItem> AccountStore::ListSupportQueue(
    int64_t owner_user_id, int limit) const {
  std::vector<SupportQueueItem> out;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT id, owner_user_id, slug, client_name, client_problem, "
          "device_id, status, created_at, attended_at FROM sr_support_queue "
          "WHERE owner_user_id = ? ORDER BY "
          "CASE status WHEN 'waiting' THEN 0 WHEN 'attending' THEN 1 ELSE 2 END, "
          "created_at DESC LIMIT ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return out;
  }
  sqlite3_bind_int64(g.stmt, 1, owner_user_id);
  sqlite3_bind_int(g.stmt, 2, std::clamp(limit, 1, 200));
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    SupportQueueItem it;
    it.id = sqlite3_column_int64(g.stmt, 0);
    it.owner_user_id = sqlite3_column_int64(g.stmt, 1);
    it.slug = ColumnText(g.stmt, 2);
    it.client_name = ColumnText(g.stmt, 3);
    it.client_problem = ColumnText(g.stmt, 4);
    it.device_id = ColumnText(g.stmt, 5);
    it.status = ColumnText(g.stmt, 6);
    it.created_at = sqlite3_column_int64(g.stmt, 7);
    it.attended_at = sqlite3_column_int64(g.stmt, 8);
    out.push_back(std::move(it));
  }
  return out;
}

bool AccountStore::UpdateSupportQueueStatus(int64_t owner_user_id,
                                            int64_t item_id,
                                            const std::string& raw_status,
                                            std::string* error) {
  const std::string st = Trim(raw_status);
  if (st != "waiting" && st != "attending" && st != "done" && st != "cancelled") {
    if (error) *error = "invalid_status";
    return false;
  }
  const int64_t now = NowSeconds();
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE sr_support_queue SET status = ?, "
          "attended_at = CASE WHEN ? IN ('attending','done') AND attended_at = 0 THEN ? ELSE attended_at END "
          "WHERE id = ? AND owner_user_id = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_text(g.stmt, 1, st.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 2, st.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 3, now);
  sqlite3_bind_int64(g.stmt, 4, item_id);
  sqlite3_bind_int64(g.stmt, 5, owner_user_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  if (sqlite3_changes(db_) == 0) {
    if (error) *error = "not_found";
    return false;
  }
  return true;
}

bool AccountStore::SubmitSessionCsat(const std::string& raw_uid, int rating,
                                     const std::string& raw_comment,
                                     std::string* error) {
  const std::string uid = Trim(raw_uid);
  if (uid.empty() || rating < 1 || rating > 5) {
    if (error) *error = "invalid_csat";
    return false;
  }
  const std::string comment = Trim(raw_comment).substr(0, 600);
  const int64_t now = NowSeconds();
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE session_reports SET csat_rating = ?, csat_comment = ?, csat_at = ? "
          "WHERE session_uid = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int(g.stmt, 1, rating);
  sqlite3_bind_text(g.stmt, 2, comment.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 3, now);
  sqlite3_bind_text(g.stmt, 4, uid.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  if (sqlite3_changes(db_) == 0) {
    if (error) *error = "not_found";
    return false;
  }
  return true;
}

std::vector<ExpiryReminderAccount> AccountStore::ListAccountsNeedingExpiryReminder() const {
  std::vector<ExpiryReminderAccount> out;
  const int64_t now = NowSeconds();
  const int64_t seven_days = 7 * 86400;
  const int64_t one_day = 86400;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT id, username, display_name, company_name, plan_name, expires_at, "
          "expiry_notified_7d, expiry_notified_1d FROM users "
          "WHERE active = 1 AND expires_at > ? AND expires_at <= ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return out;
  }
  sqlite3_bind_int64(g.stmt, 1, now);
  sqlite3_bind_int64(g.stmt, 2, now + seven_days);
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    const int64_t exp = sqlite3_column_int64(g.stmt, 5);
    const int64_t n7 = sqlite3_column_int64(g.stmt, 6);
    const int64_t n1 = sqlite3_column_int64(g.stmt, 7);
    const int64_t diff = exp - now;
    int level = 0;
    if (diff <= one_day && n1 < exp - one_day * 2) {
      level = 1;
    } else if (diff <= seven_days && n7 < exp - seven_days * 2) {
      level = 7;
    }
    if (level == 0) continue;
    ExpiryReminderAccount a;
    a.user_id = sqlite3_column_int64(g.stmt, 0);
    a.username = ColumnText(g.stmt, 1);
    a.display_name = ColumnText(g.stmt, 2);
    a.company_name = ColumnText(g.stmt, 3);
    a.plan_name = ColumnText(g.stmt, 4);
    a.expires_at = exp;
    a.days_remaining = static_cast<int>((diff + 86399) / 86400);
    a.reminder_level = level;
    out.push_back(std::move(a));
  }
  return out;
}

void AccountStore::MarkAccountExpiryNotified(int64_t user_id, int level) {
  const int64_t now = NowSeconds();
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  const char* sql = (level == 1)
      ? "UPDATE users SET expiry_notified_1d = ? WHERE id = ?;"
      : "UPDATE users SET expiry_notified_7d = ? WHERE id = ?;";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) == SQLITE_OK) {
    sqlite3_bind_int64(g.stmt, 1, now);
    sqlite3_bind_int64(g.stmt, 2, user_id);
    sqlite3_step(g.stmt);
  }
}

PaymentGatewayConfig AccountStore::GetPaymentConfig() const {
  std::lock_guard<std::mutex> lock(mutex_);
  PaymentGatewayConfig cfg;
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT provider, enabled, public_key, access_token_enc, webhook_secret_enc, "
          "currency, plan_prices_json, auto_activate, updated_at FROM payment_config WHERE id = 1;",
          -1, &g.stmt, nullptr) == SQLITE_OK &&
      sqlite3_step(g.stmt) == SQLITE_ROW) {
    cfg.provider = ColumnText(g.stmt, 0);
    cfg.enabled = sqlite3_column_int(g.stmt, 1) != 0;
    cfg.public_key = ColumnText(g.stmt, 2);
    const std::string at_enc = ColumnText(g.stmt, 3);
    cfg.access_token = DecryptSecret(at_enc);
    cfg.has_access_token = !at_enc.empty();
    const std::string ws_enc = ColumnText(g.stmt, 4);
    cfg.webhook_secret = DecryptSecret(ws_enc);
    cfg.has_webhook_secret = !ws_enc.empty();
    const std::string cur = ColumnText(g.stmt, 5);
    if (!cur.empty()) cfg.currency = cur;
    const std::string prices = ColumnText(g.stmt, 6);
    if (!prices.empty()) cfg.plan_prices_json = prices;
    cfg.auto_activate = sqlite3_column_int(g.stmt, 7) != 0;
    cfg.updated_at = sqlite3_column_int64(g.stmt, 8);
  }
  return cfg;
}

bool AccountStore::SavePaymentConfig(const PaymentGatewayConfig& in,
                                     bool keep_access_token,
                                     bool keep_webhook_secret,
                                     std::string* error) {
  std::string prov = Trim(in.provider);
  if (prov != "mercadopago" && prov != "flow" && prov != "paypal") prov = "none";
  std::string cur = Trim(in.currency);
  if (cur.empty() || cur.size() > 8) cur = "CLP";
  std::string prices = Trim(in.plan_prices_json);
  if (prices.empty()) {
    prices = "{\"Starter\":9900,\"Pro\":24900,\"Enterprise\":59900,\"De por vida\":249000}";
  }
  auto parsed = nlohmann::json::parse(prices, nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object()) {
    if (error) *error = "invalid_plan_prices_json";
    return false;
  }

  std::string at_enc, ws_enc;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    StmtGuard q;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT access_token_enc, webhook_secret_enc FROM payment_config WHERE id = 1;",
            -1, &q.stmt, nullptr) == SQLITE_OK &&
        sqlite3_step(q.stmt) == SQLITE_ROW) {
      at_enc = ColumnText(q.stmt, 0);
      ws_enc = ColumnText(q.stmt, 1);
    }
    if (!keep_access_token) at_enc = EncryptSecret(Trim(in.access_token));
    if (!keep_webhook_secret) ws_enc = EncryptSecret(Trim(in.webhook_secret));

    StmtGuard g;
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE payment_config SET provider = ?, enabled = ?, public_key = ?, "
            "access_token_enc = ?, webhook_secret_enc = ?, currency = ?, "
            "plan_prices_json = ?, auto_activate = ?, updated_at = ? WHERE id = 1;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_text(g.stmt, 1, prov.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(g.stmt, 2, in.enabled ? 1 : 0);
    sqlite3_bind_text(g.stmt, 3, Trim(in.public_key).substr(0, 256).c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 4, at_enc.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 5, ws_enc.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 6, cur.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 7, prices.substr(0, 2000).c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(g.stmt, 8, in.auto_activate ? 1 : 0);
    sqlite3_bind_int64(g.stmt, 9, NowSeconds());
    if (sqlite3_step(g.stmt) != SQLITE_DONE) {
      if (error) *error = "db_error";
      return false;
    }
  }
  return true;
}

std::optional<PaymentOrderRecord> AccountStore::CreatePaymentOrder(
    int64_t user_id, const std::string& username, const std::string& plan_name,
    int64_t amount_cents, const std::string& currency,
    const std::string& provider, const std::string& external_ref,
    const std::string& checkout_url, std::string* error) {
  const int64_t now = NowSeconds();
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO payment_orders(user_id, username, plan_name, amount_cents, "
          "currency, provider, external_ref, status, checkout_url, created_at, paid_at) "
          "VALUES(?, ?, ?, ?, ?, ?, ?, 'pending', ?, ?, 0);",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_int64(g.stmt, 1, user_id);
  sqlite3_bind_text(g.stmt, 2, username.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 3, plan_name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 4, amount_cents);
  sqlite3_bind_text(g.stmt, 5, currency.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 6, provider.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 7, external_ref.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 8, checkout_url.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 9, now);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  PaymentOrderRecord r;
  r.id = sqlite3_last_insert_rowid(db_);
  r.user_id = user_id;
  r.username = username;
  r.plan_name = plan_name;
  r.amount_cents = amount_cents;
  r.currency = currency;
  r.provider = provider;
  r.external_ref = external_ref;
  r.status = "pending";
  r.checkout_url = checkout_url;
  r.created_at = now;
  return r;
}

std::vector<PaymentOrderRecord> AccountStore::ListPaymentOrders(
    int64_t restrict_user_id, int limit) const {
  std::vector<PaymentOrderRecord> out;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  const char* sql = (restrict_user_id > 0)
      ? "SELECT id, user_id, username, plan_name, amount_cents, currency, provider, "
        "external_ref, status, checkout_url, created_at, paid_at FROM payment_orders "
        "WHERE user_id = ? ORDER BY created_at DESC LIMIT ?;"
      : "SELECT id, user_id, username, plan_name, amount_cents, currency, provider, "
        "external_ref, status, checkout_url, created_at, paid_at FROM payment_orders "
        "ORDER BY created_at DESC LIMIT ?;";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) return out;
  if (restrict_user_id > 0) {
    sqlite3_bind_int64(g.stmt, 1, restrict_user_id);
    sqlite3_bind_int(g.stmt, 2, std::clamp(limit, 1, 500));
  } else {
    sqlite3_bind_int(g.stmt, 1, std::clamp(limit, 1, 500));
  }
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    PaymentOrderRecord r;
    r.id = sqlite3_column_int64(g.stmt, 0);
    r.user_id = sqlite3_column_int64(g.stmt, 1);
    r.username = ColumnText(g.stmt, 2);
    r.plan_name = ColumnText(g.stmt, 3);
    r.amount_cents = sqlite3_column_int64(g.stmt, 4);
    r.currency = ColumnText(g.stmt, 5);
    r.provider = ColumnText(g.stmt, 6);
    r.external_ref = ColumnText(g.stmt, 7);
    r.status = ColumnText(g.stmt, 8);
    r.checkout_url = ColumnText(g.stmt, 9);
    r.created_at = sqlite3_column_int64(g.stmt, 10);
    r.paid_at = sqlite3_column_int64(g.stmt, 11);
    out.push_back(std::move(r));
  }
  return out;
}

bool AccountStore::CompletePaymentOrder(const std::string& external_ref,
                                        std::string* summary_out,
                                        std::string* error) {
  const std::string ref = Trim(external_ref);
  if (ref.empty()) {
    if (error) *error = "invalid_ref";
    return false;
  }
  const int64_t now = NowSeconds();
  int64_t user_id = 0;
  std::string username, plan_name, status;
  int64_t amount_cents = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    StmtGuard q;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT user_id, username, plan_name, amount_cents, status "
            "FROM payment_orders WHERE external_ref = ?;",
            -1, &q.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_text(q.stmt, 1, ref.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(q.stmt) != SQLITE_ROW) {
      if (error) *error = "order_not_found";
      return false;
    }
    user_id = sqlite3_column_int64(q.stmt, 0);
    username = ColumnText(q.stmt, 1);
    plan_name = ColumnText(q.stmt, 2);
    amount_cents = sqlite3_column_int64(q.stmt, 3);
    status = ColumnText(q.stmt, 4);
    if (status == "paid") {
      if (summary_out) *summary_out = "Orden ya pagada anteriormente.";
      return true;
    }

    StmtGuard u1;
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE payment_orders SET status = 'paid', paid_at = ? WHERE external_ref = ?;",
            -1, &u1.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(u1.stmt, 1, now);
      sqlite3_bind_text(u1.stmt, 2, ref.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_step(u1.stmt);
    }

    // Extend user license by 30 days (or set lifetime = 0 if "De por vida")
    int64_t current_exp = 0;
    {
      StmtGuard ue;
      if (sqlite3_prepare_v2(db_, "SELECT expires_at FROM users WHERE id = ?;", -1,
                             &ue.stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(ue.stmt, 1, user_id);
        if (sqlite3_step(ue.stmt) == SQLITE_ROW) {
          current_exp = sqlite3_column_int64(ue.stmt, 0);
        }
      }
    }
    const bool is_lifetime =
        (plan_name == "De por vida" || plan_name == "Lifetime");
    const int64_t new_exp =
        is_lifetime ? 0 : (std::max(now, current_exp) + 30 * 86400);
    StmtGuard u2;
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE users SET active = 1, plan_name = ?, expires_at = ?, "
            "monthly_price_cents = CASE WHEN ? > 0 THEN ? ELSE monthly_price_cents END, "
            "expiry_notified_7d = 0, expiry_notified_1d = 0, updated_at = ? WHERE id = ?;",
            -1, &u2.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_text(u2.stmt, 1, plan_name.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_int64(u2.stmt, 2, new_exp);
      sqlite3_bind_int64(u2.stmt, 3, is_lifetime ? 0 : amount_cents);
      sqlite3_bind_int64(u2.stmt, 4, is_lifetime ? 0 : amount_cents);
      sqlite3_bind_int64(u2.stmt, 5, now);
      sqlite3_bind_int64(u2.stmt, 6, user_id);
      sqlite3_step(u2.stmt);
    }
  }
  RecordAuditLog("payment", "plan_activated", username,
                 "Orden " + ref + " pagada -> Plan " + plan_name + " activado");
  if (summary_out) {
    *summary_out = "Plan " + plan_name + " activado para " + username;
  }
  return true;
}

std::vector<AdminDeviceRow> AccountStore::ListAllDevicesForAdmin() const {
  std::vector<AdminDeviceRow> out;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  const char* sql = R"SQL(
    SELECT d.id, d.folder_id, f.name, u.username, u.display_name, u.company_name,
           d.name, d.device_id, d.notes, d.password_enc, d.is_favorite,
           d.is_critical, d.updated_at
    FROM saved_devices d
    JOIN folders f ON f.id = d.folder_id
    JOIN users u ON u.id = f.owner_user_id
    ORDER BY d.is_favorite DESC, d.updated_at DESC, d.id DESC;
  )SQL";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) return out;
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    AdminDeviceRow r;
    r.id = sqlite3_column_int64(g.stmt, 0);
    r.folder_id = sqlite3_column_int64(g.stmt, 1);
    r.folder_name = ColumnText(g.stmt, 2);
    r.owner_username = ColumnText(g.stmt, 3);
    r.owner_display_name = ColumnText(g.stmt, 4);
    r.company_name = ColumnText(g.stmt, 5);
    r.name = ColumnText(g.stmt, 6);
    r.device_id = ColumnText(g.stmt, 7);
    r.notes = ColumnText(g.stmt, 8);
    r.has_password = !ColumnText(g.stmt, 9).empty();
    r.is_favorite = sqlite3_column_int(g.stmt, 10) != 0;
    r.is_critical = sqlite3_column_int(g.stmt, 11) != 0;
    r.updated_at = sqlite3_column_int64(g.stmt, 12);
    out.push_back(std::move(r));
  }
  return out;
}

std::vector<SupportQueueItem> AccountStore::ListAllSupportQueueForAdmin(int limit) const {
  std::vector<SupportQueueItem> out;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  const char* sql = R"SQL(
    SELECT q.id, q.owner_user_id, q.slug, q.client_name, q.client_problem,
           q.device_id, q.status, q.created_at, q.attended_at
    FROM sr_support_queue q
    ORDER BY CASE q.status WHEN 'waiting' THEN 0 WHEN 'attending' THEN 1 ELSE 2 END,
             q.created_at DESC
    LIMIT ?;
  )SQL";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) return out;
  sqlite3_bind_int(g.stmt, 1, std::clamp(limit, 1, 500));
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    SupportQueueItem it;
    it.id = sqlite3_column_int64(g.stmt, 0);
    it.owner_user_id = sqlite3_column_int64(g.stmt, 1);
    it.slug = ColumnText(g.stmt, 2);
    it.client_name = ColumnText(g.stmt, 3);
    it.client_problem = ColumnText(g.stmt, 4);
    it.device_id = ColumnText(g.stmt, 5);
    it.status = ColumnText(g.stmt, 6);
    it.created_at = sqlite3_column_int64(g.stmt, 7);
    it.attended_at = sqlite3_column_int64(g.stmt, 8);
    out.push_back(std::move(it));
  }
  return out;
}

bool AccountStore::UpdateSupportQueueStatusAdmin(int64_t id,
                                                 const std::string& raw_status,
                                                 std::string* error) {
  std::string st = Trim(raw_status);
  if (st == "active") st = "attending";
  if (st == "dismissed") st = "cancelled";
  if (st != "waiting" && st != "attending" && st != "done" && st != "cancelled") {
    if (error) *error = "invalid_status";
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE sr_support_queue SET status = ?, attended_at = ? WHERE id = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_text(g.stmt, 1, st.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 2, NowSeconds());
  sqlite3_bind_int64(g.stmt, 3, id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return sqlite3_changes(db_) > 0;
}
