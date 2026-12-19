#include "account_store.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <stdexcept>
#include <system_error>

#ifndef _WIN32
#include <sys/stat.h>
#endif

#include "device_password.h"
#include "log.h"

namespace {

constexpr int64_t kSessionTtlSeconds = 90LL * 24 * 3600;
constexpr int64_t kSessionRenewThresholdSeconds = 45LL * 24 * 3600;
constexpr int64_t kChatRetentionSeconds = 15LL * 24 * 3600;

int64_t NowSeconds() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string Trim(const std::string& s) {
  size_t start = 0;
  while (start < s.size() &&
         std::isspace(static_cast<unsigned char>(s[start]))) {
    ++start;
  }
  size_t end = s.size();
  while (end > start &&
         std::isspace(static_cast<unsigned char>(s[end - 1]))) {
    --end;
  }
  return s.substr(start, end - start);
}

std::string HexEncode(const unsigned char* data, size_t len) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(len * 2);
  for (size_t i = 0; i < len; ++i) {
    out.push_back(kHex[(data[i] >> 4) & 0x0F]);
    out.push_back(kHex[data[i] & 0x0F]);
  }
  return out;
}

bool HexDecode(const std::string& hex, std::vector<unsigned char>* out) {
  if (hex.size() % 2 != 0) return false;
  out->clear();
  out->reserve(hex.size() / 2);
  auto nibble = [](char ch) -> int {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
  };
  for (size_t i = 0; i < hex.size(); i += 2) {
    int hi = nibble(hex[i]);
    int lo = nibble(hex[i + 1]);
    if (hi < 0 || lo < 0) return false;
    out->push_back(static_cast<unsigned char>((hi << 4) | lo));
  }
  return true;
}

std::string Sha256Hex(const std::string& value) {
  unsigned char digest[SHA256_DIGEST_LENGTH]{};
  SHA256(reinterpret_cast<const unsigned char*>(value.data()), value.size(),
         digest);
  return HexEncode(digest, sizeof(digest));
}

std::string ColumnText(sqlite3_stmt* stmt, int col) {
  const unsigned char* text = sqlite3_column_text(stmt, col);
  return text ? reinterpret_cast<const char*>(text) : "";
}

bool ValidLabel(const std::string& s, size_t min_len, size_t max_len) {
  if (s.size() < min_len || s.size() > max_len) return false;
  for (unsigned char ch : s) {
    if (ch < 0x20 || ch == 0x7F) return false;
  }
  return true;
}

bool ValidNotes(const std::string& s) {
  if (s.size() > 500) return false;
  for (unsigned char ch : s) {
    if ((ch < 0x20 && ch != '\n' && ch != '\r' && ch != '\t') || ch == 0x7F) {
      return false;
    }
  }
  return true;
}

void ExecSql(sqlite3* db, const char* sql) {
  char* err = nullptr;
  int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err);
  if (rc != SQLITE_OK) {
    std::string msg = err ? err : sqlite3_errmsg(db);
    if (err) sqlite3_free(err);
    throw std::runtime_error("AccountStore SQL error: " + msg);
  }
}

struct StmtGuard {
  sqlite3_stmt* stmt = nullptr;
  ~StmtGuard() {
    if (stmt) sqlite3_finalize(stmt);
  }
};

}  // namespace

std::string AccountStore::NormalizeUsername(const std::string& raw) {
  std::string trimmed = Trim(raw);
  std::transform(trimmed.begin(), trimmed.end(), trimmed.begin(),
                 [](unsigned char ch) {
                   return static_cast<char>(std::tolower(ch));
                 });
  return trimmed;
}

bool AccountStore::ValidUsername(const std::string& normalized) {
  if (normalized.size() < 3 || normalized.size() > 48) return false;
  for (unsigned char ch : normalized) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                    ch == '.' || ch == '_' || ch == '-' || ch == '@';
    if (!ok) return false;
  }
  return true;
}

std::string AccountStore::NormalizeDeviceId(const std::string& raw) {
  std::string digits;
  digits.reserve(raw.size());
  for (unsigned char ch : raw) {
    if (ch >= '0' && ch <= '9') digits.push_back(static_cast<char>(ch));
  }
  return digits;
}

AccountStore::AccountStore(const std::string& main_db_path) {
  std::filesystem::path base_dir = std::filesystem::path(main_db_path).parent_path();
  if (base_dir.empty()) base_dir = ".";
  std::error_code ec;
  std::filesystem::create_directories(base_dir, ec);

  const auto accounts_db_path = (base_dir / "torobyte_accounts.db").string();
  accounts_db_path_ = accounts_db_path;
  const auto vault_key_path = (base_dir / "torobyte_vault.key").string();

  LoadOrCreateVaultKey(vault_key_path);

  if (sqlite3_open_v2(accounts_db_path.c_str(), &db_,
                      SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                          SQLITE_OPEN_FULLMUTEX,
                      nullptr) != SQLITE_OK) {
    std::string msg = db_ ? sqlite3_errmsg(db_) : "unknown error";
    if (db_) {
      sqlite3_close(db_);
      db_ = nullptr;
    }
    throw std::runtime_error("Cannot open accounts DB " + accounts_db_path +
                             ": " + msg);
  }
  InitSchema();
  LOG_INFO("Torobyte AccountStore initialized at {}", accounts_db_path);
}

AccountStore::~AccountStore() {
  if (db_) {
    sqlite3_close(db_);
    db_ = nullptr;
  }
}

void AccountStore::LoadOrCreateVaultKey(const std::string& key_path) {
  std::ifstream in(key_path, std::ios::binary);
  if (in) {
    std::string hex((std::istreambuf_iterator<char>(in)),
                    std::istreambuf_iterator<char>());
    hex = Trim(hex);
    std::vector<unsigned char> raw;
    if (HexDecode(hex, &raw) && raw.size() == sizeof(vault_key_)) {
      std::memcpy(vault_key_, raw.data(), sizeof(vault_key_));
      return;
    }
  }
  if (RAND_bytes(vault_key_, sizeof(vault_key_)) != 1) {
    throw std::runtime_error("Cannot generate Torobyte vault key");
  }
  std::ofstream out(key_path, std::ios::binary | std::ios::trunc);
  if (!out) {
    throw std::runtime_error("Cannot persist Torobyte vault key at " + key_path);
  }
  out << HexEncode(vault_key_, sizeof(vault_key_)) << "\n";
  out.close();
#ifndef _WIN32
  chmod(key_path.c_str(), 0600);
#endif
}

void AccountStore::InitSchema() {
  ExecSql(db_, "PRAGMA journal_mode=WAL;");
  ExecSql(db_, "PRAGMA synchronous=NORMAL;");
  ExecSql(db_, "PRAGMA foreign_keys=ON;");
  ExecSql(db_, "PRAGMA busy_timeout=5000;");

  ExecSql(db_, R"SQL(
    CREATE TABLE IF NOT EXISTS users (
      id INTEGER PRIMARY KEY AUTOINCREMENT,
      username TEXT NOT NULL UNIQUE,
      display_name TEXT NOT NULL,
      password_salt TEXT NOT NULL,
      password_hash TEXT NOT NULL,
      active INTEGER NOT NULL DEFAULT 1,
      created_at INTEGER NOT NULL,
      updated_at INTEGER NOT NULL
    );

    CREATE TABLE IF NOT EXISTS sessions (
      token_hash TEXT PRIMARY KEY,
      user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
      created_at INTEGER NOT NULL,
      expires_at INTEGER NOT NULL
    );

    CREATE TABLE IF NOT EXISTS folders (
      id INTEGER PRIMARY KEY AUTOINCREMENT,
      owner_user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
      name TEXT NOT NULL,
      created_at INTEGER NOT NULL,
      updated_at INTEGER NOT NULL
    );

    CREATE TABLE IF NOT EXISTS folder_shares (
      folder_id INTEGER NOT NULL REFERENCES folders(id) ON DELETE CASCADE,
      shared_with_user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
      permission TEXT NOT NULL CHECK(permission IN ('view', 'edit')),
      created_at INTEGER NOT NULL,
      PRIMARY KEY (folder_id, shared_with_user_id)
    );

    CREATE TABLE IF NOT EXISTS saved_devices (
      id INTEGER PRIMARY KEY AUTOINCREMENT,
      folder_id INTEGER NOT NULL REFERENCES folders(id) ON DELETE CASCADE,
      name TEXT NOT NULL,
      device_id TEXT NOT NULL,
      password_enc TEXT NOT NULL DEFAULT '',
      notes TEXT NOT NULL DEFAULT '',
      is_favorite INTEGER NOT NULL DEFAULT 0,
      created_at INTEGER NOT NULL,
      updated_at INTEGER NOT NULL
    );

    CREATE TABLE IF NOT EXISTS chat_messages (
      id INTEGER PRIMARY KEY AUTOINCREMENT,
      peer_a TEXT NOT NULL,
      peer_b TEXT NOT NULL,
      sender_id TEXT NOT NULL,
      sender_name TEXT NOT NULL DEFAULT '',
      text TEXT NOT NULL,
      created_at INTEGER NOT NULL
    );

    CREATE INDEX IF NOT EXISTS idx_chat_pair_id ON chat_messages(peer_a, peer_b, id);
    CREATE INDEX IF NOT EXISTS idx_chat_peer_a ON chat_messages(peer_a, id);
    CREATE INDEX IF NOT EXISTS idx_chat_peer_b ON chat_messages(peer_b, id);
    CREATE INDEX IF NOT EXISTS idx_chat_created ON chat_messages(created_at);

    CREATE TABLE IF NOT EXISTS branding_settings (
      id INTEGER PRIMARY KEY CHECK(id = 1),
      brand_name TEXT NOT NULL DEFAULT 'Torobyte Remoto',
      tagline TEXT NOT NULL DEFAULT 'Soporte y control remoto corporativo',
      primary_color TEXT NOT NULL DEFAULT '#0284c7',
      accent_color TEXT NOT NULL DEFAULT '#0b224b',
      logo_url TEXT NOT NULL DEFAULT '/assets/torobyte-logo.png',
      support_email TEXT NOT NULL DEFAULT 'soporte@torobyte.com',
      support_url TEXT NOT NULL DEFAULT 'https://remoto.torobyte.com',
      download_win_url TEXT NOT NULL DEFAULT '',
      download_mac_url TEXT NOT NULL DEFAULT '',
      footer_text TEXT NOT NULL DEFAULT 'Torobyte Servicios Informáticos',
      updated_at INTEGER NOT NULL DEFAULT 0
    );

    CREATE TABLE IF NOT EXISTS audit_logs (
      id INTEGER PRIMARY KEY AUTOINCREMENT,
      actor TEXT NOT NULL,
      action TEXT NOT NULL,
      target TEXT NOT NULL DEFAULT '',
      detail TEXT NOT NULL DEFAULT '',
      created_at INTEGER NOT NULL
    );

    CREATE INDEX IF NOT EXISTS idx_audit_created ON audit_logs(created_at DESC);

    CREATE TABLE IF NOT EXISTS soporte_rapido_profiles (
      user_id INTEGER PRIMARY KEY REFERENCES users(id) ON DELETE CASCADE,
      slug TEXT NOT NULL UNIQUE,
      token TEXT NOT NULL UNIQUE,
      enabled INTEGER NOT NULL DEFAULT 1,
      title TEXT NOT NULL DEFAULT '',
      welcome_message TEXT NOT NULL DEFAULT '',
      accent_color TEXT NOT NULL DEFAULT '#0284c7',
      logo_url TEXT NOT NULL DEFAULT '',
      updated_at INTEGER NOT NULL DEFAULT 0
    );

    CREATE TABLE IF NOT EXISTS backup_settings (
      id INTEGER PRIMARY KEY CHECK(id = 1),
      enabled INTEGER NOT NULL DEFAULT 0,
      protocol TEXT NOT NULL DEFAULT 'ftps',
      host TEXT NOT NULL DEFAULT '',
      port INTEGER NOT NULL DEFAULT 21,
      username TEXT NOT NULL DEFAULT '',
      password_enc TEXT NOT NULL DEFAULT '',
      remote_dir TEXT NOT NULL DEFAULT '/torobyte-backups',
      schedule_hour INTEGER NOT NULL DEFAULT 3,
      last_run_at INTEGER NOT NULL DEFAULT 0,
      last_status TEXT NOT NULL DEFAULT '',
      last_message TEXT NOT NULL DEFAULT '',
      last_filename TEXT NOT NULL DEFAULT ''
    );
    INSERT OR IGNORE INTO backup_settings(id) VALUES(1);

    CREATE INDEX IF NOT EXISTS idx_sessions_user ON sessions(user_id);
    CREATE INDEX IF NOT EXISTS idx_folders_owner ON folders(owner_user_id);
    CREATE INDEX IF NOT EXISTS idx_shares_target ON folder_shares(shared_with_user_id);
    CREATE INDEX IF NOT EXISTS idx_devices_folder ON saved_devices(folder_id);
  )SQL");
  sqlite3_exec(
      db_,
      "ALTER TABLE saved_devices ADD COLUMN is_favorite INTEGER NOT NULL DEFAULT 0;",
      nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE users ADD COLUMN company_name TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE users ADD COLUMN plan_name TEXT NOT NULL DEFAULT 'Pro';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE users ADD COLUMN max_devices INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE users ADD COLUMN expires_at INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE users ADD COLUMN monthly_price_cents INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE users ADD COLUMN notes TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN guest_session_limit_seconds INTEGER NOT NULL DEFAULT 60;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN mascot_url TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN app_icon_url TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE saved_devices ADD COLUMN win_username TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE saved_devices ADD COLUMN win_password_enc TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE saved_devices ADD COLUMN win_auto_unlock INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN show_mascot INTEGER NOT NULL DEFAULT 1;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN mascot_sprite_url TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN mascot_sprite_frames INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN mascot_sprite_fps INTEGER NOT NULL DEFAULT 15;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN login_title TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN login_subtitle TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN login_bg_url TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN login_bg_opacity INTEGER NOT NULL DEFAULT 35;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN turnstile_enabled INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN turnstile_site_key TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN turnstile_secret_key TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN admin_totp_enabled INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN admin_totp_secret TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN admin_login_title TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN admin_login_subtitle TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN admin_login_logo_url TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN admin_login_bg_url TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN admin_login_bg_opacity INTEGER NOT NULL DEFAULT 45;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN portal_login_title TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN portal_login_subtitle TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN portal_login_logo_url TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN portal_login_bg_url TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN portal_login_bg_opacity INTEGER NOT NULL DEFAULT 45;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN video_profile TEXT NOT NULL DEFAULT 'ultra';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN video_codec TEXT NOT NULL DEFAULT 'h265';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN video_quality INTEGER NOT NULL DEFAULT 2;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN video_fps INTEGER NOT NULL DEFAULT 30;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN video_degradation INTEGER NOT NULL DEFAULT 1;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN video_direct_start_mbps INTEGER NOT NULL DEFAULT 8;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN video_relay_start_mbps INTEGER NOT NULL DEFAULT 5;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN video_max_bitrate_mbps INTEGER NOT NULL DEFAULT 18;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN video_encoding_mode INTEGER NOT NULL DEFAULT 1;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE users ADD COLUMN role TEXT NOT NULL DEFAULT 'technician';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE users ADD COLUMN totp_secret_enc TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE users ADD COLUMN totp_enabled INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE saved_devices ADD COLUMN is_critical INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE saved_devices ADD COLUMN alert_offline_minutes INTEGER NOT NULL DEFAULT 5;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE saved_devices ADD COLUMN last_alert_state TEXT NOT NULL DEFAULT 'ok';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE saved_devices ADD COLUMN last_alert_at INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE soporte_rapido_profiles ADD COLUMN module_name TEXT NOT NULL DEFAULT 'Mi QuickSupport';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE soporte_rapido_profiles ADD COLUMN window_title TEXT NOT NULL DEFAULT 'Mi QuickSupport';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE soporte_rapido_profiles ADD COLUMN bg_color TEXT NOT NULL DEFAULT '#ffffff';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE soporte_rapido_profiles ADD COLUMN text_color TEXT NOT NULL DEFAULT '#1e293b';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE soporte_rapido_profiles ADD COLUMN target_folder_id INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE soporte_rapido_profiles ADD COLUMN auto_add_to_folder INTEGER NOT NULL DEFAULT 1;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE soporte_rapido_profiles ADD COLUMN allow_description INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE soporte_rapido_profiles ADD COLUMN allow_chat INTEGER NOT NULL DEFAULT 1;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE soporte_rapido_profiles ADD COLUMN show_csat INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE soporte_rapido_profiles ADD COLUMN disclaimer_enabled INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE soporte_rapido_profiles ADD COLUMN disclaimer_text TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE soporte_rapido_profiles ADD COLUMN website_url TEXT NOT NULL DEFAULT 'https://remoto.torobyte.com';", nullptr, nullptr, nullptr);
  // Migrate legacy long (>6 char) Soporte Rápido tokens to crisp 6-char uppercase codes
  {
    static constexpr char kShortAlphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    auto make_code6 = []() -> std::string {
      unsigned char r[6]{};
      RAND_bytes(r, sizeof(r));
      std::string out(6, 'A');
      for (int i = 0; i < 6; ++i) out[i] = kShortAlphabet[r[i] % (sizeof(kShortAlphabet) - 1)];
      return out;
    };
    std::vector<int64_t> long_users;
    StmtGuard q;
    if (sqlite3_prepare_v2(db_, "SELECT user_id FROM soporte_rapido_profiles WHERE LENGTH(token) > 6;",
                           -1, &q.stmt, nullptr) == SQLITE_OK) {
      while (sqlite3_step(q.stmt) == SQLITE_ROW) {
        long_users.push_back(sqlite3_column_int64(q.stmt, 0));
      }
    }
    for (int64_t uid : long_users) {
      for (int attempt = 0; attempt < 10; ++attempt) {
        const std::string c6 = make_code6();
        StmtGuard u;
        if (sqlite3_prepare_v2(db_, "UPDATE soporte_rapido_profiles SET token = ? WHERE user_id = ?;",
                               -1, &u.stmt, nullptr) == SQLITE_OK) {
          sqlite3_bind_text(u.stmt, 1, c6.c_str(), -1, SQLITE_TRANSIENT);
          sqlite3_bind_int64(u.stmt, 2, uid);
          if (sqlite3_step(u.stmt) == SQLITE_DONE) break;
        }
      }
    }
  }

  ExecSql(db_, R"SQL(
    CREATE TABLE IF NOT EXISTS session_reports (
      id INTEGER PRIMARY KEY AUTOINCREMENT,
      session_uid TEXT NOT NULL UNIQUE,
      user_id INTEGER NOT NULL DEFAULT 0,
      username TEXT NOT NULL DEFAULT '',
      display_name TEXT NOT NULL DEFAULT '',
      company_name TEXT NOT NULL DEFAULT '',
      folder_name TEXT NOT NULL DEFAULT '',
      device_id TEXT NOT NULL,
      device_name TEXT NOT NULL DEFAULT '',
      source TEXT NOT NULL DEFAULT 'desktop',
      view_only INTEGER NOT NULL DEFAULT 0,
      started_at INTEGER NOT NULL,
      ended_at INTEGER NOT NULL DEFAULT 0,
      duration_seconds INTEGER NOT NULL DEFAULT 0,
      notes TEXT NOT NULL DEFAULT '',
      status TEXT NOT NULL DEFAULT 'active'
    );
    CREATE INDEX IF NOT EXISTS idx_sr_started ON session_reports(started_at DESC);
    CREATE INDEX IF NOT EXISTS idx_sr_user ON session_reports(user_id, started_at DESC);
    CREATE INDEX IF NOT EXISTS idx_sr_company ON session_reports(company_name, started_at DESC);
    CREATE INDEX IF NOT EXISTS idx_sr_device ON session_reports(device_id, started_at DESC);

    CREATE TABLE IF NOT EXISTS device_telemetry (
      device_id TEXT PRIMARY KEY,
      hostname TEXT NOT NULL DEFAULT '',
      os_name TEXT NOT NULL DEFAULT '',
      os_version TEXT NOT NULL DEFAULT '',
      app_version TEXT NOT NULL DEFAULT '',
      cpu_percent REAL NOT NULL DEFAULT 0,
      ram_used_mb INTEGER NOT NULL DEFAULT 0,
      ram_total_mb INTEGER NOT NULL DEFAULT 0,
      disk_used_gb REAL NOT NULL DEFAULT 0,
      disk_total_gb REAL NOT NULL DEFAULT 0,
      uptime_seconds INTEGER NOT NULL DEFAULT 0,
      logged_user TEXT NOT NULL DEFAULT '',
      ip_local TEXT NOT NULL DEFAULT '',
      updated_at INTEGER NOT NULL DEFAULT 0
    );

    CREATE TABLE IF NOT EXISTS remote_commands (
      id INTEGER PRIMARY KEY AUTOINCREMENT,
      device_id TEXT NOT NULL,
      requested_by TEXT NOT NULL,
      command_type TEXT NOT NULL,
      command_arg TEXT NOT NULL DEFAULT '',
      status TEXT NOT NULL DEFAULT 'pending',
      output TEXT NOT NULL DEFAULT '',
      exit_code INTEGER NOT NULL DEFAULT 0,
      created_at INTEGER NOT NULL,
      updated_at INTEGER NOT NULL
    );
    CREATE INDEX IF NOT EXISTS idx_rc_device_status ON remote_commands(device_id, status, id);

    CREATE TABLE IF NOT EXISTS alert_config (
      id INTEGER PRIMARY KEY CHECK(id = 1),
      enabled INTEGER NOT NULL DEFAULT 0,
      check_interval_seconds INTEGER NOT NULL DEFAULT 60,
      webhook_url TEXT NOT NULL DEFAULT '',
      telegram_bot_token_enc TEXT NOT NULL DEFAULT '',
      telegram_chat_id TEXT NOT NULL DEFAULT '',
      smtp_host TEXT NOT NULL DEFAULT '',
      smtp_port INTEGER NOT NULL DEFAULT 465,
      smtp_user TEXT NOT NULL DEFAULT '',
      smtp_pass_enc TEXT NOT NULL DEFAULT '',
      smtp_from TEXT NOT NULL DEFAULT '',
      smtp_to TEXT NOT NULL DEFAULT '',
      notify_recovery INTEGER NOT NULL DEFAULT 1,
      updated_at INTEGER NOT NULL DEFAULT 0
    );
    INSERT OR IGNORE INTO alert_config(id) VALUES(1);

    CREATE TABLE IF NOT EXISTS alert_events (
      id INTEGER PRIMARY KEY AUTOINCREMENT,
      device_id TEXT NOT NULL,
      device_name TEXT NOT NULL DEFAULT '',
      company_name TEXT NOT NULL DEFAULT '',
      folder_name TEXT NOT NULL DEFAULT '',
      event_type TEXT NOT NULL,
      message TEXT NOT NULL DEFAULT '',
      channel_status TEXT NOT NULL DEFAULT '',
      created_at INTEGER NOT NULL
    );
    CREATE INDEX IF NOT EXISTS idx_ae_created ON alert_events(created_at DESC);
    CREATE INDEX IF NOT EXISTS idx_ae_device ON alert_events(device_id, created_at DESC);

    CREATE TABLE IF NOT EXISTS saved_scripts (
      id INTEGER PRIMARY KEY AUTOINCREMENT,
      user_id INTEGER NOT NULL DEFAULT 0,
      name TEXT NOT NULL,
      description TEXT NOT NULL DEFAULT '',
      os_target TEXT NOT NULL DEFAULT 'all',
      command_type TEXT NOT NULL DEFAULT 'shell',
      command_text TEXT NOT NULL,
      is_builtin INTEGER NOT NULL DEFAULT 0,
      created_at INTEGER NOT NULL
    );
    CREATE INDEX IF NOT EXISTS idx_scripts_user ON saved_scripts(user_id);

    CREATE TABLE IF NOT EXISTS sr_support_queue (
      id INTEGER PRIMARY KEY AUTOINCREMENT,
      owner_user_id INTEGER NOT NULL,
      slug TEXT NOT NULL,
      client_name TEXT NOT NULL,
      client_problem TEXT NOT NULL DEFAULT '',
      device_id TEXT NOT NULL DEFAULT '',
      status TEXT NOT NULL DEFAULT 'waiting',
      created_at INTEGER NOT NULL,
      attended_at INTEGER NOT NULL DEFAULT 0
    );
    CREATE INDEX IF NOT EXISTS idx_srq_owner ON sr_support_queue(owner_user_id, status, created_at DESC);

    CREATE TABLE IF NOT EXISTS payment_config (
      id INTEGER PRIMARY KEY CHECK(id = 1),
      provider TEXT NOT NULL DEFAULT 'none',
      enabled INTEGER NOT NULL DEFAULT 0,
      public_key TEXT NOT NULL DEFAULT '',
      access_token_enc TEXT NOT NULL DEFAULT '',
      webhook_secret_enc TEXT NOT NULL DEFAULT '',
      currency TEXT NOT NULL DEFAULT 'CLP',
      plan_prices_json TEXT NOT NULL DEFAULT '{"Starter":9900,"Pro":24900,"Enterprise":59900,"De por vida":249000}',
      auto_activate INTEGER NOT NULL DEFAULT 1,
      updated_at INTEGER NOT NULL DEFAULT 0
    );
    INSERT OR IGNORE INTO payment_config(id) VALUES(1);

    CREATE TABLE IF NOT EXISTS payment_orders (
      id INTEGER PRIMARY KEY AUTOINCREMENT,
      user_id INTEGER NOT NULL,
      username TEXT NOT NULL DEFAULT '',
      plan_name TEXT NOT NULL DEFAULT 'Pro',
      amount_cents INTEGER NOT NULL DEFAULT 0,
      currency TEXT NOT NULL DEFAULT 'CLP',
      provider TEXT NOT NULL DEFAULT '',
      external_ref TEXT NOT NULL UNIQUE,
      status TEXT NOT NULL DEFAULT 'pending',
      checkout_url TEXT NOT NULL DEFAULT '',
      created_at INTEGER NOT NULL,
      paid_at INTEGER NOT NULL DEFAULT 0
    );
    CREATE INDEX IF NOT EXISTS idx_po_created ON payment_orders(created_at DESC);
  )SQL");
  sqlite3_exec(db_, "ALTER TABLE device_telemetry ADD COLUMN mac_address TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE device_telemetry ADD COLUMN subnet_broadcast TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE session_reports ADD COLUMN csat_rating INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE session_reports ADD COLUMN csat_comment TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE session_reports ADD COLUMN csat_at INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE branding_settings ADD COLUMN custom_domain TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE backup_settings ADD COLUMN send_to_telegram INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE backup_settings ADD COLUMN send_to_email INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE users ADD COLUMN expiry_notified_7d INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE users ADD COLUMN expiry_notified_1d INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE folders ADD COLUMN parent_id INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE folders ADD COLUMN color TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_,
               "CREATE TABLE IF NOT EXISTS user_preferences ("
               "user_id INTEGER PRIMARY KEY, "
               "prefs_json TEXT NOT NULL DEFAULT '{}', "
               "updated_at INTEGER NOT NULL DEFAULT 0);",
               nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE saved_scripts ADD COLUMN category TEXT NOT NULL DEFAULT 'Personalizado';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE saved_scripts ADD COLUMN enabled INTEGER NOT NULL DEFAULT 1;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE saved_scripts ADD COLUMN icon_kind INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE saved_scripts ADD COLUMN color_hex TEXT NOT NULL DEFAULT '#0ea5e9';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE saved_scripts ADD COLUMN warn_confirm INTEGER NOT NULL DEFAULT 0;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE saved_scripts ADD COLUMN sort_order INTEGER NOT NULL DEFAULT 100;", nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE saved_scripts ADD COLUMN preset_key TEXT NOT NULL DEFAULT '';", nullptr, nullptr, nullptr);
  sqlite3_exec(db_,
               "CREATE TABLE IF NOT EXISTS user_diag_seeded ("
               "user_id INTEGER PRIMARY KEY, "
               "seeded_at INTEGER NOT NULL DEFAULT 0);",
               nullptr, nullptr, nullptr);
  sqlite3_exec(db_,
               "CREATE TABLE IF NOT EXISTS user_diag_categories ("
               "user_id INTEGER PRIMARY KEY, "
               "categories_json TEXT NOT NULL DEFAULT '[]', "
               "updated_at INTEGER NOT NULL DEFAULT 0);",
               nullptr, nullptr, nullptr);
  PurgeExpiredChatLocked();
}

std::string AccountStore::EncryptSecret(const std::string& plaintext) const {
  if (plaintext.empty()) return "";
  unsigned char iv[12]{};
  if (RAND_bytes(iv, sizeof(iv)) != 1) return "";

  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (!ctx) return "";
  std::vector<unsigned char> out;
  out.resize(12 + plaintext.size() + 16);
  std::memcpy(out.data(), iv, 12);

  int len = 0;
  int total = 0;
  bool ok =
      EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) == 1 &&
      EVP_EncryptInit_ex(ctx, nullptr, nullptr, vault_key_, iv) == 1 &&
      EVP_EncryptUpdate(ctx, out.data() + 12, &len,
                        reinterpret_cast<const unsigned char*>(plaintext.data()),
                        static_cast<int>(plaintext.size())) == 1;
  total = len;
  if (ok) {
    ok = EVP_EncryptFinal_ex(ctx, out.data() + 12 + total, &len) == 1;
    total += len;
  }
  if (ok) {
    ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16,
                             out.data() + 12 + total) == 1;
  }
  EVP_CIPHER_CTX_free(ctx);
  if (!ok) return "";
  out.resize(12 + static_cast<size_t>(total) + 16);
  return HexEncode(out.data(), out.size());
}

std::string AccountStore::DecryptSecret(const std::string& ciphertext_hex) const {
  if (ciphertext_hex.empty()) return "";
  std::vector<unsigned char> raw;
  if (!HexDecode(ciphertext_hex, &raw) || raw.size() < 28) return "";

  const unsigned char* iv = raw.data();
  const size_t cipher_len = raw.size() - 28;
  const unsigned char* cipher = raw.data() + 12;
  const unsigned char* tag = raw.data() + 12 + cipher_len;

  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (!ctx) return "";
  std::string plaintext(cipher_len, '\0');
  int len = 0;
  int total = 0;
  bool ok =
      EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) == 1 &&
      EVP_DecryptInit_ex(ctx, nullptr, nullptr, vault_key_, iv) == 1;
  if (ok && cipher_len > 0) {
    ok = EVP_DecryptUpdate(
             ctx, reinterpret_cast<unsigned char*>(plaintext.data()), &len,
             cipher, static_cast<int>(cipher_len)) == 1;
    total = len;
  }
  if (ok) {
    ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16,
                             const_cast<unsigned char*>(tag)) == 1 &&
         EVP_DecryptFinal_ex(
             ctx, reinterpret_cast<unsigned char*>(plaintext.data()) + total,
             &len) == 1;
    total += len;
  }
  EVP_CIPHER_CTX_free(ctx);
  if (!ok) return "";
  plaintext.resize(static_cast<size_t>(total));
  return plaintext;
}

void AccountStore::PurgeExpiredSessionsLocked() {
  StmtGuard g;
  if (sqlite3_prepare_v2(db_, "DELETE FROM sessions WHERE expires_at <= ?;", -1,
                         &g.stmt, nullptr) == SQLITE_OK) {
    sqlite3_bind_int64(g.stmt, 1, NowSeconds());
    sqlite3_step(g.stmt);
  }
}

bool AccountStore::IsFolderOwnerLocked(int64_t user_id, int64_t folder_id) const {
  StmtGuard g;
  if (sqlite3_prepare_v2(db_,
                         "SELECT 1 FROM folders WHERE id = ? AND owner_user_id = ?;",
                         -1, &g.stmt, nullptr) != SQLITE_OK) {
    return false;
  }
  sqlite3_bind_int64(g.stmt, 1, folder_id);
  sqlite3_bind_int64(g.stmt, 2, user_id);
  return sqlite3_step(g.stmt) == SQLITE_ROW;
}

bool AccountStore::CanEditFolderLocked(int64_t user_id, int64_t folder_id) const {
  if (IsFolderOwnerLocked(user_id, folder_id)) return true;
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT 1 FROM folder_shares "
          "WHERE folder_id = ? AND shared_with_user_id = ? AND permission = 'edit';",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return false;
  }
  sqlite3_bind_int64(g.stmt, 1, folder_id);
  sqlite3_bind_int64(g.stmt, 2, user_id);
  return sqlite3_step(g.stmt) == SQLITE_ROW;
}

std::vector<AccountUser> AccountStore::ListAccounts() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<AccountUser> result;
  StmtGuard g;
  const char* sql = R"SQL(
    SELECT u.id, u.username, u.display_name, u.active, u.created_at, u.updated_at,
           (SELECT COUNT(*) FROM folders f WHERE f.owner_user_id = u.id) AS folder_count,
           (SELECT COUNT(*) FROM saved_devices d
              JOIN folders f ON f.id = d.folder_id
              WHERE f.owner_user_id = u.id) AS device_count,
           u.company_name, u.plan_name, u.max_devices, u.expires_at,
           u.monthly_price_cents, u.notes, u.role, u.totp_enabled
    FROM users u
    ORDER BY u.username ASC;
  )SQL";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return result;
  }
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    AccountUser u;
    u.id = sqlite3_column_int64(g.stmt, 0);
    u.username = ColumnText(g.stmt, 1);
    u.display_name = ColumnText(g.stmt, 2);
    u.active = sqlite3_column_int(g.stmt, 3) != 0;
    u.created_at = sqlite3_column_int64(g.stmt, 4);
    u.updated_at = sqlite3_column_int64(g.stmt, 5);
    u.folder_count = sqlite3_column_int64(g.stmt, 6);
    u.device_count = sqlite3_column_int64(g.stmt, 7);
    u.company_name = ColumnText(g.stmt, 8);
    u.plan_name = ColumnText(g.stmt, 9);
    if (u.plan_name.empty()) u.plan_name = "Pro";
    u.max_devices = sqlite3_column_int64(g.stmt, 10);
    u.expires_at = sqlite3_column_int64(g.stmt, 11);
    u.monthly_price_cents = sqlite3_column_int64(g.stmt, 12);
    u.notes = ColumnText(g.stmt, 13);
    u.role = NormalizeRole(ColumnText(g.stmt, 14));
    u.totp_enabled = sqlite3_column_int(g.stmt, 15) != 0;
    result.push_back(std::move(u));
  }
  return result;
}

std::optional<AccountUser> AccountStore::CreateAccount(
    const std::string& raw_username, const std::string& raw_display_name,
    const std::string& password, std::string* error,
    const AccountCommercialMeta& meta) {
  const std::string username = NormalizeUsername(raw_username);
  const std::string display_name =
      Trim(raw_display_name).empty() ? username : Trim(raw_display_name);
  if (!ValidUsername(username)) {
    if (error) *error = "invalid_username";
    return std::nullopt;
  }
  if (!ValidLabel(display_name, 1, 80)) {
    if (error) *error = "invalid_display_name";
    return std::nullopt;
  }
  if (password.size() < 6 || password.size() > 64 ||
      !DevicePassword::ValidInput(password)) {
    if (error) *error = "invalid_password";
    return std::nullopt;
  }
  const auto hashed = DevicePassword::Hash(password);
  if (!hashed) {
    if (error) *error = "hash_failed";
    return std::nullopt;
  }
  const std::string company = Trim(meta.company_name).substr(0, 80);
  const std::string plan = Trim(meta.plan_name).empty() ? "Pro" : Trim(meta.plan_name).substr(0, 40);
  const std::string role = NormalizeRole(meta.role);
  const int64_t max_dev = std::max<int64_t>(0, meta.max_devices);
  const bool is_lifetime = (plan == "De por vida" || plan == "de por vida" || plan == "Lifetime");
  const int64_t exp_at = is_lifetime ? 0 : std::max<int64_t>(0, meta.expires_at);
  const int64_t price_c = std::max<int64_t>(0, meta.monthly_price_cents);
  const std::string notes = Trim(meta.notes).substr(0, 500);

  std::lock_guard<std::mutex> lock(mutex_);
  const int64_t now = NowSeconds();
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO users(username, display_name, password_salt, password_hash, active, "
          "company_name, plan_name, role, max_devices, expires_at, monthly_price_cents, notes, "
          "created_at, updated_at) "
          "VALUES(?, ?, ?, ?, 1, ?, ?, ?, ?, ?, ?, ?, ?, ?);",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_text(g.stmt, 1, username.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 2, display_name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 3, hashed->salt.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, hashed->hash.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 5, company.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 6, plan.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 7, role.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 8, max_dev);
  sqlite3_bind_int64(g.stmt, 9, exp_at);
  sqlite3_bind_int64(g.stmt, 10, price_c);
  sqlite3_bind_text(g.stmt, 11, notes.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 12, now);
  sqlite3_bind_int64(g.stmt, 13, now);

  int rc = sqlite3_step(g.stmt);
  if (rc != SQLITE_DONE) {
    if (error) {
      *error = (rc == SQLITE_CONSTRAINT || rc == SQLITE_CONSTRAINT_UNIQUE)
                   ? "username_exists"
                   : "db_error";
    }
    return std::nullopt;
  }

  AccountUser user;
  user.id = sqlite3_last_insert_rowid(db_);
  user.username = username;
  user.display_name = display_name;
  user.active = true;
  user.role = role;
  user.totp_enabled = false;
  user.company_name = company;
  user.plan_name = plan;
  user.max_devices = max_dev;
  user.expires_at = exp_at;
  user.monthly_price_cents = price_c;
  user.notes = notes;
  user.created_at = now;
  user.updated_at = now;
  return user;
}

bool AccountStore::UpdateAccount(int64_t user_id,
                                 const std::string& raw_display_name,
                                 bool active,
                                 const std::optional<std::string>& new_password,
                                 std::string* error,
                                 const std::optional<AccountCommercialMeta>& meta) {
  const std::string display_name = Trim(raw_display_name);
  if (!ValidLabel(display_name, 1, 80)) {
    if (error) *error = "invalid_display_name";
    return false;
  }
  std::optional<DevicePasswordRecord> hashed;
  if (new_password.has_value() && !new_password->empty()) {
    if (new_password->size() < 6 || new_password->size() > 64 ||
        !DevicePassword::ValidInput(*new_password)) {
      if (error) *error = "invalid_password";
      return false;
    }
    hashed = DevicePassword::Hash(*new_password);
    if (!hashed) {
      if (error) *error = "hash_failed";
      return false;
    }
  }

  std::lock_guard<std::mutex> lock(mutex_);
  const int64_t now = NowSeconds();
  StmtGuard g;
  if (hashed) {
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE users SET display_name = ?, active = ?, password_salt = ?, "
            "password_hash = ?, updated_at = ? WHERE id = ?;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_text(g.stmt, 1, display_name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(g.stmt, 2, active ? 1 : 0);
    sqlite3_bind_text(g.stmt, 3, hashed->salt.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 4, hashed->hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(g.stmt, 5, now);
    sqlite3_bind_int64(g.stmt, 6, user_id);
  } else {
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE users SET display_name = ?, active = ?, updated_at = ? "
            "WHERE id = ?;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_text(g.stmt, 1, display_name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(g.stmt, 2, active ? 1 : 0);
    sqlite3_bind_int64(g.stmt, 3, now);
    sqlite3_bind_int64(g.stmt, 4, user_id);
  }

  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  if (sqlite3_changes(db_) == 0) {
    if (error) *error = "not_found";
    return false;
  }

  if (meta.has_value()) {
    const std::string company = Trim(meta->company_name).substr(0, 80);
    const std::string plan = Trim(meta->plan_name).empty() ? "Pro" : Trim(meta->plan_name).substr(0, 40);
    const std::string role = NormalizeRole(meta->role);
    const int64_t max_dev = std::max<int64_t>(0, meta->max_devices);
    const bool is_lifetime = (plan == "De por vida" || plan == "de por vida" || plan == "Lifetime");
    const int64_t exp_at = is_lifetime ? 0 : std::max<int64_t>(0, meta->expires_at);
    const int64_t price_c = std::max<int64_t>(0, meta->monthly_price_cents);
    const std::string notes = Trim(meta->notes).substr(0, 500);
    StmtGuard gm;
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE users SET company_name = ?, plan_name = ?, role = ?, max_devices = ?, "
            "expires_at = ?, monthly_price_cents = ?, notes = ? WHERE id = ?;",
            -1, &gm.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_text(gm.stmt, 1, company.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(gm.stmt, 2, plan.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(gm.stmt, 3, role.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_int64(gm.stmt, 4, max_dev);
      sqlite3_bind_int64(gm.stmt, 5, exp_at);
      sqlite3_bind_int64(gm.stmt, 6, price_c);
      sqlite3_bind_text(gm.stmt, 7, notes.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_int64(gm.stmt, 8, user_id);
      sqlite3_step(gm.stmt);
    }
  }

  if (!active || hashed) {
    StmtGuard s;
    if (sqlite3_prepare_v2(db_, "DELETE FROM sessions WHERE user_id = ?;", -1,
                           &s.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(s.stmt, 1, user_id);
      sqlite3_step(s.stmt);
    }
  }
  return true;
}

bool AccountStore::DeleteAccount(int64_t user_id, std::string* error) {
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(db_, "DELETE FROM users WHERE id = ?;", -1, &g.stmt,
                         nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int64(g.stmt, 1, user_id);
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

std::optional<AccountStore::LoginResult> AccountStore::Login(
    const std::string& raw_username, const std::string& password,
    std::string* error, const std::string& totp_code) {
  const std::string username = NormalizeUsername(raw_username);
  if (username.empty() || password.empty() ||
      !DevicePassword::ValidInput(password)) {
    if (error) *error = "invalid_credentials";
    return std::nullopt;
  }

  std::optional<AccountUser> user;
  std::optional<DevicePasswordRecord> record;
  std::string totp_secret_enc;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    StmtGuard g;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT id, username, display_name, password_salt, password_hash, active, "
            "created_at, updated_at, company_name, plan_name, max_devices, expires_at, "
            "role, totp_enabled, totp_secret_enc "
            "FROM users WHERE username = ?;",
            -1, &g.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_text(g.stmt, 1, username.c_str(), -1, SQLITE_TRANSIENT);
      if (sqlite3_step(g.stmt) == SQLITE_ROW) {
        AccountUser u;
        u.id = sqlite3_column_int64(g.stmt, 0);
        u.username = ColumnText(g.stmt, 1);
        u.display_name = ColumnText(g.stmt, 2);
        DevicePasswordRecord r;
        r.salt = ColumnText(g.stmt, 3);
        r.hash = ColumnText(g.stmt, 4);
        u.active = sqlite3_column_int(g.stmt, 5) != 0;
        u.created_at = sqlite3_column_int64(g.stmt, 6);
        u.updated_at = sqlite3_column_int64(g.stmt, 7);
        u.company_name = ColumnText(g.stmt, 8);
        u.plan_name = ColumnText(g.stmt, 9);
        if (u.plan_name.empty()) u.plan_name = "Pro";
        u.max_devices = sqlite3_column_int64(g.stmt, 10);
        u.expires_at = sqlite3_column_int64(g.stmt, 11);
        u.role = NormalizeRole(ColumnText(g.stmt, 12));
        u.totp_enabled = sqlite3_column_int(g.stmt, 13) != 0;
        totp_secret_enc = ColumnText(g.stmt, 14);
        user = std::move(u);
        record = std::move(r);
      }
    }
  }

  // Always run Argon2id verification outside the DB lock (constant timing).
  const auto verified = DevicePassword::Verify(record, password);
  if (!user || !verified) {
    if (error) *error = "invalid_credentials";
    return std::nullopt;
  }
  if (!user->active) {
    if (error) *error = "account_disabled";
    return std::nullopt;
  }
  if (user->expires_at > 0 && NowSeconds() > user->expires_at) {
    if (error) *error = "plan_expired";
    return std::nullopt;
  }
  if (user->totp_enabled && !totp_secret_enc.empty()) {
    const std::string code_clean = Trim(totp_code);
    if (code_clean.empty()) {
      if (error) *error = "2fa_required";
      return std::nullopt;
    }
    const std::string secret = DecryptSecret(totp_secret_enc);
    if (secret.empty() || !VerifyTotpCode(secret, code_clean)) {
      if (error) *error = "invalid_2fa_code";
      return std::nullopt;
    }
  }

  unsigned char raw_token[32]{};
  if (RAND_bytes(raw_token, sizeof(raw_token)) != 1) {
    if (error) *error = "token_failed";
    return std::nullopt;
  }
  const std::string token = HexEncode(raw_token, sizeof(raw_token));
  const std::string token_hash = Sha256Hex(token);
  const int64_t now = NowSeconds();

  std::lock_guard<std::mutex> lock(mutex_);
  PurgeExpiredSessionsLocked();
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO sessions(token_hash, user_id, created_at, expires_at) "
          "VALUES(?, ?, ?, ?);",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_text(g.stmt, 1, token_hash.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 2, user->id);
  sqlite3_bind_int64(g.stmt, 3, now);
  sqlite3_bind_int64(g.stmt, 4, now + kSessionTtlSeconds);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  return LoginResult{token, std::move(*user)};
}

bool AccountStore::Logout(const std::string& token) {
  if (token.empty()) return false;
  const std::string token_hash = Sha256Hex(token);
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(db_, "DELETE FROM sessions WHERE token_hash = ?;", -1,
                         &g.stmt, nullptr) != SQLITE_OK) {
    return false;
  }
  sqlite3_bind_text(g.stmt, 1, token_hash.c_str(), -1, SQLITE_TRANSIENT);
  return sqlite3_step(g.stmt) == SQLITE_DONE;
}

std::optional<AccountUser> AccountStore::Authenticate(const std::string& token) {
  if (token.size() < 32 || token.size() > 128) return std::nullopt;
  const std::string token_hash = Sha256Hex(token);
  const int64_t now = NowSeconds();
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  const char* sql = R"SQL(
    SELECT u.id, u.username, u.display_name, u.active, u.created_at, u.updated_at,
           u.company_name, u.plan_name, u.max_devices, u.expires_at, s.expires_at,
           u.role, u.totp_enabled
    FROM sessions s
    JOIN users u ON u.id = s.user_id
    WHERE s.token_hash = ? AND s.expires_at > ? AND u.active = 1
      AND (u.expires_at = 0 OR u.expires_at > ?);
  )SQL";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::nullopt;
  }
  sqlite3_bind_text(g.stmt, 1, token_hash.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 2, now);
  sqlite3_bind_int64(g.stmt, 3, now);
  if (sqlite3_step(g.stmt) != SQLITE_ROW) {
    return std::nullopt;
  }
  AccountUser u;
  u.id = sqlite3_column_int64(g.stmt, 0);
  u.username = ColumnText(g.stmt, 1);
  u.display_name = ColumnText(g.stmt, 2);
  u.active = sqlite3_column_int(g.stmt, 3) != 0;
  u.created_at = sqlite3_column_int64(g.stmt, 4);
  u.updated_at = sqlite3_column_int64(g.stmt, 5);
  u.company_name = ColumnText(g.stmt, 6);
  u.plan_name = ColumnText(g.stmt, 7);
  if (u.plan_name.empty()) u.plan_name = "Pro";
  u.max_devices = sqlite3_column_int64(g.stmt, 8);
  u.expires_at = sqlite3_column_int64(g.stmt, 9);
  const int64_t sess_exp = sqlite3_column_int64(g.stmt, 10);
  u.role = NormalizeRole(ColumnText(g.stmt, 11));
  u.totp_enabled = sqlite3_column_int(g.stmt, 12) != 0;
  // Sliding session renewal so active technicians never lose their session unexpectedly.
  if (sess_exp - now < kSessionRenewThresholdSeconds) {
    StmtGuard renew;
    if (sqlite3_prepare_v2(db_, "UPDATE sessions SET expires_at = ? WHERE token_hash = ?;",
                           -1, &renew.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(renew.stmt, 1, now + kSessionTtlSeconds);
      sqlite3_bind_text(renew.stmt, 2, token_hash.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_step(renew.stmt);
    }
  }
  return u;
}

bool AccountStore::UpdateOwnProfile(int64_t user_id,
                                    const std::string& raw_display_name,
                                    const std::string& raw_company_name,
                                    std::string* error) {
  const std::string display = Trim(raw_display_name).substr(0, 80);
  const std::string company = Trim(raw_company_name).substr(0, 80);
  if (display.size() < 2) {
    if (error) *error = "invalid_display_name";
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE users SET display_name = ?, company_name = ?, updated_at = ? "
          "WHERE id = ? AND active = 1;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_text(g.stmt, 1, display.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 2, company.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 3, NowSeconds());
  sqlite3_bind_int64(g.stmt, 4, user_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return true;
}

bool AccountStore::ChangeOwnPassword(int64_t user_id,
                                     const std::string& current_token,
                                     const std::string& current_password,
                                     const std::string& new_password,
                                     std::string* error) {
  if (new_password.size() < 6 || new_password.size() > 64 ||
      !DevicePassword::ValidInput(new_password)) {
    if (error) *error = "invalid_new_password";
    return false;
  }
  std::optional<DevicePasswordRecord> existing;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    StmtGuard g;
    if (sqlite3_prepare_v2(
            db_, "SELECT password_salt, password_hash FROM users WHERE id = ? AND active = 1;",
            -1, &g.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(g.stmt, 1, user_id);
      if (sqlite3_step(g.stmt) == SQLITE_ROW) {
        DevicePasswordRecord r;
        r.salt = ColumnText(g.stmt, 0);
        r.hash = ColumnText(g.stmt, 1);
        existing = std::move(r);
      }
    }
  }
  if (!existing || !DevicePassword::Verify(existing, current_password)) {
    if (error) *error = "invalid_current_password";
    return false;
  }
  const auto hashed = DevicePassword::Hash(new_password);
  if (!hashed) {
    if (error) *error = "hash_failed";
    return false;
  }
  const std::string keep_hash = Sha256Hex(current_token);
  std::lock_guard<std::mutex> lock(mutex_);
  {
    StmtGuard g;
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE users SET password_salt = ?, password_hash = ?, updated_at = ? WHERE id = ?;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_text(g.stmt, 1, hashed->salt.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 2, hashed->hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(g.stmt, 3, NowSeconds());
    sqlite3_bind_int64(g.stmt, 4, user_id);
    if (sqlite3_step(g.stmt) != SQLITE_DONE) {
      if (error) *error = "db_error";
      return false;
    }
  }
  {
    StmtGuard s;
    if (sqlite3_prepare_v2(
            db_, "DELETE FROM sessions WHERE user_id = ? AND token_hash != ?;",
            -1, &s.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(s.stmt, 1, user_id);
      sqlite3_bind_text(s.stmt, 2, keep_hash.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_step(s.stmt);
    }
  }
  return true;
}

BackupConfig AccountStore::GetBackupConfig() const {
  std::lock_guard<std::mutex> lock(mutex_);
  BackupConfig cfg;
  StmtGuard g;
  const char* sql = R"SQL(
    SELECT enabled, protocol, host, port, username, password_enc, remote_dir,
           schedule_hour, last_run_at, last_status, last_message, last_filename,
           send_to_telegram, send_to_email
    FROM backup_settings WHERE id = 1;
  )SQL";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return cfg;
  }
  if (sqlite3_step(g.stmt) == SQLITE_ROW) {
    cfg.enabled = sqlite3_column_int(g.stmt, 0) != 0;
    cfg.protocol = ColumnText(g.stmt, 1);
    if (cfg.protocol != "ftp" && cfg.protocol != "ftps") cfg.protocol = "ftps";
    cfg.host = ColumnText(g.stmt, 2);
    cfg.port = sqlite3_column_int(g.stmt, 3);
    if (cfg.port <= 0 || cfg.port > 65535) cfg.port = 21;
    cfg.username = ColumnText(g.stmt, 4);
    const std::string enc = ColumnText(g.stmt, 5);
    cfg.password = DecryptSecret(enc);
    cfg.has_password = !enc.empty();
    cfg.remote_dir = ColumnText(g.stmt, 6);
    cfg.schedule_hour = sqlite3_column_int(g.stmt, 7);
    cfg.last_run_at = sqlite3_column_int64(g.stmt, 8);
    cfg.last_status = ColumnText(g.stmt, 9);
    cfg.last_message = ColumnText(g.stmt, 10);
    cfg.last_filename = ColumnText(g.stmt, 11);
    cfg.send_to_telegram = sqlite3_column_int(g.stmt, 12) != 0;
    cfg.send_to_email = sqlite3_column_int(g.stmt, 13) != 0;
  }
  return cfg;
}

bool AccountStore::SaveBackupConfig(const BackupConfig& raw, bool keep_password,
                                    std::string* error) {
  const std::string protocol = raw.protocol == "ftp" ? "ftp" : "ftps";
  const std::string host = Trim(raw.host);
  const std::string username = Trim(raw.username);
  std::string remote_dir = Trim(raw.remote_dir);
  if (remote_dir.empty()) remote_dir = "/torobyte-backups";
  if (raw.port <= 0 || raw.port > 65535) {
    if (error) *error = "invalid_port";
    return false;
  }
  if (raw.schedule_hour < 0 || raw.schedule_hour > 23) {
    if (error) *error = "invalid_schedule_hour";
    return false;
  }
  auto has_bad_chars = [](const std::string& s) {
    for (unsigned char c : s) {
      if (c < 0x20 || c == 0x7F || c == '"' || c == '\'') return true;
    }
    return false;
  };
  if (host.size() > 255 || username.size() > 128 || remote_dir.size() > 255 ||
      has_bad_chars(host) || has_bad_chars(username) ||
      has_bad_chars(remote_dir)) {
    if (error) *error = "invalid_ftp_fields";
    return false;
  }
  if (raw.enabled && host.empty() && !raw.send_to_telegram && !raw.send_to_email) {
    if (error) *error = "ftp_host_required";
    return false;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (keep_password) {
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE backup_settings SET enabled = ?, protocol = ?, host = ?, "
            "port = ?, username = ?, remote_dir = ?, schedule_hour = ?, "
            "send_to_telegram = ?, send_to_email = ? WHERE id = 1;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_int(g.stmt, 1, raw.enabled ? 1 : 0);
    sqlite3_bind_text(g.stmt, 2, protocol.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 3, host.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(g.stmt, 4, raw.port);
    sqlite3_bind_text(g.stmt, 5, username.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 6, remote_dir.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(g.stmt, 7, raw.schedule_hour);
    sqlite3_bind_int(g.stmt, 8, raw.send_to_telegram ? 1 : 0);
    sqlite3_bind_int(g.stmt, 9, raw.send_to_email ? 1 : 0);
  } else {
    const std::string enc_pw = EncryptSecret(raw.password);
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE backup_settings SET enabled = ?, protocol = ?, host = ?, "
            "port = ?, username = ?, password_enc = ?, remote_dir = ?, schedule_hour = ?, "
            "send_to_telegram = ?, send_to_email = ? WHERE id = 1;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_int(g.stmt, 1, raw.enabled ? 1 : 0);
    sqlite3_bind_text(g.stmt, 2, protocol.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 3, host.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(g.stmt, 4, raw.port);
    sqlite3_bind_text(g.stmt, 5, username.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 6, enc_pw.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 7, remote_dir.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(g.stmt, 8, raw.schedule_hour);
    sqlite3_bind_int(g.stmt, 9, raw.send_to_telegram ? 1 : 0);
    sqlite3_bind_int(g.stmt, 10, raw.send_to_email ? 1 : 0);
  }
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return true;
}

void AccountStore::RecordBackupRun(const std::string& status,
                                   const std::string& message,
                                   const std::string& filename) {
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE backup_settings SET last_run_at = ?, last_status = ?, "
          "last_message = ?, last_filename = ? WHERE id = 1;",
          -1, &g.stmt, nullptr) == SQLITE_OK) {
    sqlite3_bind_int64(g.stmt, 1, NowSeconds());
    sqlite3_bind_text(g.stmt, 2, status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 3, message.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 4, filename.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(g.stmt);
  }
}

std::vector<AccountUser> AccountStore::ListActiveTechnicians(
    int64_t exclude_user_id) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<AccountUser> result;
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT id, username, display_name FROM users "
          "WHERE active = 1 AND id != ? ORDER BY display_name ASC, username ASC;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return result;
  }
  sqlite3_bind_int64(g.stmt, 1, exclude_user_id);
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    AccountUser u;
    u.id = sqlite3_column_int64(g.stmt, 0);
    u.username = ColumnText(g.stmt, 1);
    u.display_name = ColumnText(g.stmt, 2);
    u.active = true;
    result.push_back(std::move(u));
  }
  return result;
}

std::vector<AccountFolder> AccountStore::GetAddressBook(int64_t user_id) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<AccountFolder> folders;

  {
    StmtGuard g;
    const char* sql = R"SQL(
      SELECT id, parent_id, owner_user_id, username, display_name, name, color, owned, perm
      FROM (
        SELECT f.id AS id, f.parent_id AS parent_id, f.owner_user_id AS owner_user_id,
               u.username AS username, u.display_name AS display_name,
               f.name AS name, COALESCE(f.color, '') AS color, 1 AS owned, 'owner' AS perm
        FROM folders f
        JOIN users u ON u.id = f.owner_user_id
        WHERE f.owner_user_id = ?
        UNION ALL
        SELECT f.id AS id, f.parent_id AS parent_id, f.owner_user_id AS owner_user_id,
               u.username AS username, u.display_name AS display_name,
               f.name AS name, COALESCE(f.color, '') AS color, 0 AS owned, fs.permission AS perm
        FROM folder_shares fs
        JOIN folders f ON f.id = fs.folder_id
        JOIN users u ON u.id = f.owner_user_id
        WHERE fs.shared_with_user_id = ? AND u.active = 1
      )
      ORDER BY owned DESC, parent_id ASC, LOWER(name) ASC, id ASC;
    )SQL";
    if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) {
      LOG_ERROR("GetAddressBook prepare failed: {}", sqlite3_errmsg(db_));
      return folders;
    }
    sqlite3_bind_int64(g.stmt, 1, user_id);
    sqlite3_bind_int64(g.stmt, 2, user_id);
    while (sqlite3_step(g.stmt) == SQLITE_ROW) {
      AccountFolder f;
      f.id = sqlite3_column_int64(g.stmt, 0);
      f.parent_id = sqlite3_column_int64(g.stmt, 1);
      f.owner_user_id = sqlite3_column_int64(g.stmt, 2);
      f.owner_username = ColumnText(g.stmt, 3);
      f.owner_display_name = ColumnText(g.stmt, 4);
      f.name = ColumnText(g.stmt, 5);
      f.color = ColumnText(g.stmt, 6);
      f.owned = sqlite3_column_int(g.stmt, 7) != 0;
      f.permission = ColumnText(g.stmt, 8);
      folders.push_back(std::move(f));
    }
  }

  for (auto& folder : folders) {
    if (folder.owned) {
      StmtGuard gs;
      const char* share_sql = R"SQL(
        SELECT u.id, u.username, u.display_name, fs.permission
        FROM folder_shares fs
        JOIN users u ON u.id = fs.shared_with_user_id
        WHERE fs.folder_id = ? AND u.active = 1
        ORDER BY LOWER(u.username) ASC;
      )SQL";
      if (sqlite3_prepare_v2(db_, share_sql, -1, &gs.stmt, nullptr) ==
          SQLITE_OK) {
        sqlite3_bind_int64(gs.stmt, 1, folder.id);
        while (sqlite3_step(gs.stmt) == SQLITE_ROW) {
          AccountFolderShare sh;
          sh.user_id = sqlite3_column_int64(gs.stmt, 0);
          sh.username = ColumnText(gs.stmt, 1);
          sh.display_name = ColumnText(gs.stmt, 2);
          sh.permission = ColumnText(gs.stmt, 3);
          folder.shares.push_back(std::move(sh));
        }
      }
    }

    StmtGuard gd;
    const char* dev_sql = R"SQL(
      SELECT id, folder_id, name, device_id, password_enc, notes, is_favorite,
             is_critical, alert_offline_minutes, last_alert_state, last_alert_at,
             created_at, updated_at, win_username, win_password_enc, win_auto_unlock
      FROM saved_devices
      WHERE folder_id = ?
      ORDER BY is_favorite DESC, is_critical DESC, LOWER(name) ASC, id ASC;
    )SQL";
    if (sqlite3_prepare_v2(db_, dev_sql, -1, &gd.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(gd.stmt, 1, folder.id);
      while (sqlite3_step(gd.stmt) == SQLITE_ROW) {
        AccountSavedDevice d;
        d.id = sqlite3_column_int64(gd.stmt, 0);
        d.folder_id = sqlite3_column_int64(gd.stmt, 1);
        d.name = ColumnText(gd.stmt, 2);
        d.device_id = ColumnText(gd.stmt, 3);
        d.password = DecryptSecret(ColumnText(gd.stmt, 4));
        d.notes = ColumnText(gd.stmt, 5);
        d.is_favorite = sqlite3_column_int(gd.stmt, 6) != 0;
        d.is_critical = sqlite3_column_int(gd.stmt, 7) != 0;
        d.alert_offline_minutes = std::max(1, sqlite3_column_int(gd.stmt, 8));
        d.last_alert_state = ColumnText(gd.stmt, 9);
        if (d.last_alert_state.empty()) d.last_alert_state = "ok";
        d.last_alert_at = sqlite3_column_int64(gd.stmt, 10);
        d.created_at = sqlite3_column_int64(gd.stmt, 11);
        d.updated_at = sqlite3_column_int64(gd.stmt, 12);
        d.win_username = ColumnText(gd.stmt, 13);
        d.win_password = DecryptSecret(ColumnText(gd.stmt, 14));
        d.win_auto_unlock = sqlite3_column_int(gd.stmt, 15) != 0;
        folder.devices.push_back(std::move(d));
      }
    }
  }
  return folders;
}

std::optional<int64_t> AccountStore::CreateFolder(int64_t owner_user_id,
                                                  const std::string& raw_name,
                                                  std::string* error,
                                                  int64_t parent_id) {
  const std::string name = Trim(raw_name);
  if (!ValidLabel(name, 1, 80)) {
    if (error) *error = "invalid_folder_name";
    return std::nullopt;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (parent_id < 0) parent_id = 0;
  if (parent_id > 0 && !IsFolderOwnerLocked(owner_user_id, parent_id)) {
    if (error) *error = "invalid_parent_folder";
    return std::nullopt;
  }
  const int64_t now = NowSeconds();
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO folders(owner_user_id, parent_id, name, created_at, updated_at) "
          "VALUES(?, ?, ?, ?, ?);",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_int64(g.stmt, 1, owner_user_id);
  sqlite3_bind_int64(g.stmt, 2, parent_id);
  sqlite3_bind_text(g.stmt, 3, name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 4, now);
  sqlite3_bind_int64(g.stmt, 5, now);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  return sqlite3_last_insert_rowid(db_);
}

bool AccountStore::RenameFolder(int64_t user_id, int64_t folder_id,
                                const std::string& raw_name,
                                std::string* error,
                                int64_t parent_id) {
  const std::string name = Trim(raw_name);
  if (!ValidLabel(name, 1, 80)) {
    if (error) *error = "invalid_folder_name";
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!IsFolderOwnerLocked(user_id, folder_id)) {
    if (error) *error = "forbidden";
    return false;
  }
  if (parent_id >= 0) {
    if (parent_id == folder_id) {
      if (error) *error = "invalid_parent_folder";
      return false;
    }
    if (parent_id > 0) {
      if (!IsFolderOwnerLocked(user_id, parent_id)) {
        if (error) *error = "invalid_parent_folder";
        return false;
      }
      // Cycle detection walking ancestors up to 20 hops
      int64_t cur = parent_id;
      for (int hop = 0; hop < 20 && cur > 0; ++hop) {
        if (cur == folder_id) {
          if (error) *error = "folder_cycle";
          return false;
        }
        StmtGuard gp;
        if (sqlite3_prepare_v2(db_, "SELECT parent_id FROM folders WHERE id = ?;", -1,
                               &gp.stmt, nullptr) != SQLITE_OK) {
          break;
        }
        sqlite3_bind_int64(gp.stmt, 1, cur);
        cur = (sqlite3_step(gp.stmt) == SQLITE_ROW) ? sqlite3_column_int64(gp.stmt, 0) : 0;
      }
    }
    StmtGuard g;
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE folders SET name = ?, parent_id = ?, updated_at = ? WHERE id = ?;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_text(g.stmt, 1, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(g.stmt, 2, parent_id);
    sqlite3_bind_int64(g.stmt, 3, NowSeconds());
    sqlite3_bind_int64(g.stmt, 4, folder_id);
    if (sqlite3_step(g.stmt) != SQLITE_DONE) {
      if (error) *error = "db_error";
      return false;
    }
    return true;
  }
  StmtGuard g;
  if (sqlite3_prepare_v2(db_,
                         "UPDATE folders SET name = ?, updated_at = ? WHERE id = ?;",
                         -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_text(g.stmt, 1, name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 2, NowSeconds());
  sqlite3_bind_int64(g.stmt, 3, folder_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return true;
}

bool AccountStore::SetFolderColor(int64_t user_id, int64_t folder_id,
                                  const std::string& raw_color,
                                  std::string* error) {
  std::string color = Trim(raw_color);
  if (color.size() > 16) color.resize(16);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!IsFolderOwnerLocked(user_id, folder_id)) {
    if (error) *error = "forbidden";
    return false;
  }
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_, "UPDATE folders SET color = ?, updated_at = ? WHERE id = ?;", -1,
          &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_text(g.stmt, 1, color.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 2, NowSeconds());
  sqlite3_bind_int64(g.stmt, 3, folder_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return true;
}

nlohmann::json AccountStore::GetUserPreferences(int64_t user_id) const {
  std::lock_guard<std::mutex> lock(mutex_);
  nlohmann::json prefs = {
      {"show_wol", true},
      {"theme_mode", 0},
      {"language", 0},
      {"notify_device_status", false},
      {"save_remote_previews", true},
      {"deskhub_enabled", false},
      {"video_codec", 1},
      {"desktop_realtime_rate_control", false},
      {"force_relay", false},
      {"clipboard_sync", true},
      {"use_remote_cursor", true},
      {"pause_video_when_minimized", true},
      {"swap_macos_ctrl_cmd", false},
      {"mute_local_audio", false},
      {"auto_record_sessions", false},
      {"auto_virtual_display", true},
      {"macos_immersive_fullscreen", true},
      {"trusted_devices_only", false},
      {"privacy_on_connect", false},
      {"privacy_mode", 0},
      {"privacy_theme", 0},
      {"privacy_show_text", true},
      {"privacy_show_image", true},
      {"privacy_show_timer", true},
      {"privacy_show_technician", true},
      {"privacy_image_opacity", 100},
      {"privacy_local_unlock", true},
      {"lock_on_disconnect", false},
      {"privacy_custom_text", "Modo de privacidad activo"},
      {"privacy_custom_image_name", ""},
      {"privacy_custom_image_b64", ""},
      {"call_bg_mode", 0},
      {"call_bg_image_name", ""},
      {"call_bg_image_b64", ""},
      {"wallpaper_mode", 0},
      {"wallpaper_custom_image_name", ""},
      {"wallpaper_custom_image_b64", ""},
  };
  StmtGuard g;
  if (sqlite3_prepare_v2(db_, "SELECT prefs_json FROM user_preferences WHERE user_id = ?;",
                         -1, &g.stmt, nullptr) == SQLITE_OK) {
    sqlite3_bind_int64(g.stmt, 1, user_id);
    if (sqlite3_step(g.stmt) == SQLITE_ROW) {
      const std::string raw = ColumnText(g.stmt, 0);
      auto parsed = nlohmann::json::parse(raw, nullptr, false);
      if (parsed.is_object()) {
        for (auto it = parsed.begin(); it != parsed.end(); ++it) {
          prefs[it.key()] = it.value();
        }
      }
    }
  }
  return prefs;
}

bool AccountStore::SaveUserPreferences(int64_t user_id,
                                       const nlohmann::json& patch,
                                       std::string* error) {
  if (!patch.is_object()) {
    if (error) *error = "invalid_json";
    return false;
  }
  auto current = GetUserPreferences(user_id);
  static const char* kKeys[] = {
      "show_wol",
      "theme_mode",
      "language",
      "notify_device_status",
      "save_remote_previews",
      "deskhub_enabled",
      "video_codec",
      "desktop_realtime_rate_control",
      "force_relay",
      "clipboard_sync",
      "use_remote_cursor",
      "pause_video_when_minimized",
      "swap_macos_ctrl_cmd",
      "mute_local_audio",
      "auto_record_sessions",
      "auto_virtual_display",
      "macos_immersive_fullscreen",
      "trusted_devices_only",
      "privacy_on_connect",
      "privacy_mode",
      "privacy_theme",
      "privacy_show_text",
      "privacy_show_image",
      "privacy_show_timer",
      "privacy_show_technician",
      "privacy_image_opacity",
      "privacy_local_unlock",
      "lock_on_disconnect",
      "privacy_custom_text",
      "privacy_custom_image_name",
      "privacy_custom_image_b64",
      "privacy_slots",
      "privacy_active_slot",
      "call_bg_mode",
      "call_bg_image_name",
      "call_bg_image_b64",
      "call_bg_slots",
      "call_bg_active_slot",
      "wallpaper_mode",
      "wallpaper_custom_image_name",
      "wallpaper_custom_image_b64",
      "wallpaper_slots",
      "wallpaper_active_slot",
  };
  for (const char* k : kKeys) {
    if (patch.contains(k)) {
      if (patch[k].is_string() && patch[k].get<std::string>().size() > 6 * 1024 * 1024) {
        if (error) *error = "image_too_large";
        return false;
      }
      current[k] = patch[k];
    }
  }
  const std::string serialized = current.dump();
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO user_preferences(user_id, prefs_json, updated_at) VALUES(?, ?, ?) "
          "ON CONFLICT(user_id) DO UPDATE SET prefs_json=excluded.prefs_json, updated_at=excluded.updated_at;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int64(g.stmt, 1, user_id);
  sqlite3_bind_text(g.stmt, 2, serialized.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 3, NowSeconds());
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return true;
}

bool AccountStore::DeleteFolder(int64_t user_id, int64_t folder_id,
                                std::string* error) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!IsFolderOwnerLocked(user_id, folder_id)) {
    if (error) *error = "forbidden";
    return false;
  }
  // Re-parent any child subfolders to this folder's parent so nothing is orphaned.
  int64_t old_parent = 0;
  {
    StmtGuard gp;
    if (sqlite3_prepare_v2(db_, "SELECT parent_id FROM folders WHERE id = ?;", -1,
                           &gp.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(gp.stmt, 1, folder_id);
      if (sqlite3_step(gp.stmt) == SQLITE_ROW) {
        old_parent = sqlite3_column_int64(gp.stmt, 0);
      }
    }
  }
  {
    StmtGuard gr;
    if (sqlite3_prepare_v2(db_, "UPDATE folders SET parent_id = ? WHERE parent_id = ?;",
                           -1, &gr.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(gr.stmt, 1, old_parent);
      sqlite3_bind_int64(gr.stmt, 2, folder_id);
      sqlite3_step(gr.stmt);
    }
  }
  StmtGuard g;
  if (sqlite3_prepare_v2(db_, "DELETE FROM folders WHERE id = ?;", -1, &g.stmt,
                         nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int64(g.stmt, 1, folder_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return true;
}

bool AccountStore::ShareFolder(int64_t owner_user_id, int64_t folder_id,
                               const std::string& raw_target_username,
                               const std::string& raw_permission,
                               std::string* error) {
  const std::string target_username = NormalizeUsername(raw_target_username);
  const std::string perm = raw_permission == "edit" ? "edit" : "view";
  std::lock_guard<std::mutex> lock(mutex_);
  if (!IsFolderOwnerLocked(owner_user_id, folder_id)) {
    if (error) *error = "forbidden";
    return false;
  }

  int64_t target_id = 0;
  {
    StmtGuard gu;
    if (sqlite3_prepare_v2(
            db_, "SELECT id FROM users WHERE username = ? AND active = 1;", -1,
            &gu.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_text(gu.stmt, 1, target_username.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(gu.stmt) != SQLITE_ROW) {
      if (error) *error = "user_not_found";
      return false;
    }
    target_id = sqlite3_column_int64(gu.stmt, 0);
  }
  if (target_id == owner_user_id) {
    if (error) *error = "cannot_share_with_self";
    return false;
  }

  // Collect folder_id + all descendant subfolders owned by owner_user_id so sharing a company
  // folder automatically grants access to its entire subfolder tree.
  std::vector<int64_t> all_ids{folder_id};
  for (size_t idx = 0; idx < all_ids.size(); ++idx) {
    StmtGuard ch;
    if (sqlite3_prepare_v2(
            db_, "SELECT id FROM folders WHERE parent_id = ? AND owner_user_id = ?;",
            -1, &ch.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(ch.stmt, 1, all_ids[idx]);
      sqlite3_bind_int64(ch.stmt, 2, owner_user_id);
      while (sqlite3_step(ch.stmt) == SQLITE_ROW) {
        all_ids.push_back(sqlite3_column_int64(ch.stmt, 0));
      }
    }
  }
  const int64_t now = NowSeconds();
  for (int64_t fid : all_ids) {
    StmtGuard g;
    if (sqlite3_prepare_v2(
            db_,
            "INSERT INTO folder_shares(folder_id, shared_with_user_id, permission, created_at) "
            "VALUES(?, ?, ?, ?) "
            "ON CONFLICT(folder_id, shared_with_user_id) DO UPDATE SET permission = excluded.permission;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_int64(g.stmt, 1, fid);
    sqlite3_bind_int64(g.stmt, 2, target_id);
    sqlite3_bind_text(g.stmt, 3, perm.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(g.stmt, 4, now);
    if (sqlite3_step(g.stmt) != SQLITE_DONE) {
      if (error) *error = "db_error";
      return false;
    }
  }
  return true;
}

bool AccountStore::UnshareFolder(int64_t owner_user_id, int64_t folder_id,
                                 int64_t target_user_id, std::string* error) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!IsFolderOwnerLocked(owner_user_id, folder_id)) {
    if (error) *error = "forbidden";
    return false;
  }
  std::vector<int64_t> all_ids{folder_id};
  for (size_t idx = 0; idx < all_ids.size(); ++idx) {
    StmtGuard ch;
    if (sqlite3_prepare_v2(
            db_, "SELECT id FROM folders WHERE parent_id = ? AND owner_user_id = ?;",
            -1, &ch.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(ch.stmt, 1, all_ids[idx]);
      sqlite3_bind_int64(ch.stmt, 2, owner_user_id);
      while (sqlite3_step(ch.stmt) == SQLITE_ROW) {
        all_ids.push_back(sqlite3_column_int64(ch.stmt, 0));
      }
    }
  }
  for (int64_t fid : all_ids) {
    StmtGuard g;
    if (sqlite3_prepare_v2(
            db_,
            "DELETE FROM folder_shares WHERE folder_id = ? AND shared_with_user_id = ?;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_int64(g.stmt, 1, fid);
    sqlite3_bind_int64(g.stmt, 2, target_user_id);
    if (sqlite3_step(g.stmt) != SQLITE_DONE) {
      if (error) *error = "db_error";
      return false;
    }
  }
  return true;
}

std::optional<int64_t> AccountStore::CreateDevice(
    int64_t user_id, int64_t folder_id, const std::string& raw_name,
    const std::string& raw_device_id, const std::string& password,
    const std::string& raw_notes, std::string* error,
    const std::string& win_username, const std::string& win_password,
    bool win_auto_unlock) {
  const std::string name = Trim(raw_name);
  const std::string device_id = NormalizeDeviceId(raw_device_id);
  const std::string notes = Trim(raw_notes);
  if (!ValidLabel(name, 1, 100)) {
    if (error) *error = "invalid_device_name";
    return std::nullopt;
  }
  if (device_id.size() != 9) {
    if (error) *error = "invalid_device_id";
    return std::nullopt;
  }
  if (!password.empty() &&
      (password.size() > 32 || !DevicePassword::ValidInput(password))) {
    if (error) *error = "invalid_device_password";
    return std::nullopt;
  }
  if (!ValidNotes(notes)) {
    if (error) *error = "invalid_notes";
    return std::nullopt;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  if (!CanEditFolderLocked(user_id, folder_id)) {
    if (error) *error = "forbidden";
    return std::nullopt;
  }
  // Prevent duplicate 9-digit device IDs across all folders owned by the same account.
  {
    StmtGuard dup;
    const char* dup_sql = R"SQL(
      SELECT d.id
      FROM saved_devices d
      JOIN folders f ON f.id = d.folder_id
      WHERE f.owner_user_id = (SELECT owner_user_id FROM folders WHERE id = ?)
        AND d.device_id = ?
      LIMIT 1;
    )SQL";
    if (sqlite3_prepare_v2(db_, dup_sql, -1, &dup.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(dup.stmt, 1, folder_id);
      sqlite3_bind_text(dup.stmt, 2, device_id.c_str(), -1, SQLITE_TRANSIENT);
      if (sqlite3_step(dup.stmt) == SQLITE_ROW) {
        if (error) *error = "duplicate_device_id";
        return std::nullopt;
      }
    }
  }
  // Enforce commercial max_devices quota for the folder's owner account (0 = unlimited).
  {
    StmtGuard q;
    const char* quota_sql = R"SQL(
      SELECT u.max_devices,
             (SELECT COUNT(*) FROM saved_devices d
                JOIN folders f2 ON f2.id = d.folder_id
                WHERE f2.owner_user_id = u.id)
      FROM folders f
      JOIN users u ON u.id = f.owner_user_id
      WHERE f.id = ?;
    )SQL";
    if (sqlite3_prepare_v2(db_, quota_sql, -1, &q.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(q.stmt, 1, folder_id);
      if (sqlite3_step(q.stmt) == SQLITE_ROW) {
        const int64_t max_dev = sqlite3_column_int64(q.stmt, 0);
        const int64_t cur_dev = sqlite3_column_int64(q.stmt, 1);
        if (max_dev > 0 && cur_dev >= max_dev) {
          if (error) *error = "device_limit_reached";
          return std::nullopt;
        }
      }
    }
  }

  const std::string enc_password = EncryptSecret(password);
  const std::string clean_win_user = Trim(win_username).substr(0, 128);
  const std::string enc_win_pass = win_password.empty() ? std::string{} : EncryptSecret(win_password.substr(0, 128));
  const int64_t now = NowSeconds();
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO saved_devices(folder_id, name, device_id, password_enc, notes, "
          "win_username, win_password_enc, win_auto_unlock, created_at, updated_at) "
          "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?);",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_int64(g.stmt, 1, folder_id);
  sqlite3_bind_text(g.stmt, 2, name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 3, device_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, enc_password.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 5, notes.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 6, clean_win_user.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 7, enc_win_pass.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 8, win_auto_unlock ? 1 : 0);
  sqlite3_bind_int64(g.stmt, 9, now);
  sqlite3_bind_int64(g.stmt, 10, now);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  return sqlite3_last_insert_rowid(db_);
}

bool AccountStore::UpdateDevice(int64_t user_id, int64_t device_row_id,
                                int64_t target_folder_id,
                                const std::string& raw_name,
                                const std::string& raw_device_id,
                                const std::string& password, bool keep_password,
                                const std::string& raw_notes,
                                std::string* error,
                                const std::string& win_username,
                                const std::string& win_password,
                                bool keep_win_password,
                                bool win_auto_unlock,
                                bool update_win_fields) {
  const std::string name = Trim(raw_name);
  const std::string device_id = NormalizeDeviceId(raw_device_id);
  const std::string notes = Trim(raw_notes);
  if (!ValidLabel(name, 1, 100)) {
    if (error) *error = "invalid_device_name";
    return false;
  }
  if (device_id.size() != 9) {
    if (error) *error = "invalid_device_id";
    return false;
  }
  if (!keep_password && !password.empty() &&
      (password.size() > 32 || !DevicePassword::ValidInput(password))) {
    if (error) *error = "invalid_device_password";
    return false;
  }
  if (!ValidNotes(notes)) {
    if (error) *error = "invalid_notes";
    return false;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  int64_t current_folder_id = 0;
  {
    StmtGuard q;
    if (sqlite3_prepare_v2(db_,
                           "SELECT folder_id FROM saved_devices WHERE id = ?;",
                           -1, &q.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_int64(q.stmt, 1, device_row_id);
    if (sqlite3_step(q.stmt) != SQLITE_ROW) {
      if (error) *error = "not_found";
      return false;
    }
    current_folder_id = sqlite3_column_int64(q.stmt, 0);
  }
  const int64_t final_folder_id =
      target_folder_id > 0 ? target_folder_id : current_folder_id;
  if (!CanEditFolderLocked(user_id, current_folder_id) ||
      !CanEditFolderLocked(user_id, final_folder_id)) {
    if (error) *error = "forbidden";
    return false;
  }
  // Prevent changing a device's ID to one that already exists in this account.
  {
    StmtGuard dup;
    const char* dup_sql = R"SQL(
      SELECT d.id
      FROM saved_devices d
      JOIN folders f ON f.id = d.folder_id
      WHERE f.owner_user_id = (SELECT owner_user_id FROM folders WHERE id = ?)
        AND d.device_id = ?
        AND d.id != ?
      LIMIT 1;
    )SQL";
    if (sqlite3_prepare_v2(db_, dup_sql, -1, &dup.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(dup.stmt, 1, final_folder_id);
      sqlite3_bind_text(dup.stmt, 2, device_id.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_int64(dup.stmt, 3, device_row_id);
      if (sqlite3_step(dup.stmt) == SQLITE_ROW) {
        if (error) *error = "duplicate_device_id";
        return false;
      }
    }
  }

  const int64_t now = NowSeconds();
  StmtGuard g;
  if (keep_password) {
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE saved_devices SET folder_id = ?, name = ?, device_id = ?, "
            "notes = ?, updated_at = ? WHERE id = ?;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_int64(g.stmt, 1, final_folder_id);
    sqlite3_bind_text(g.stmt, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 3, device_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 4, notes.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(g.stmt, 5, now);
    sqlite3_bind_int64(g.stmt, 6, device_row_id);
  } else {
    const std::string enc_password = EncryptSecret(password);
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE saved_devices SET folder_id = ?, name = ?, device_id = ?, "
            "password_enc = ?, notes = ?, updated_at = ? WHERE id = ?;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_int64(g.stmt, 1, final_folder_id);
    sqlite3_bind_text(g.stmt, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 3, device_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 4, enc_password.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 5, notes.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(g.stmt, 6, now);
    sqlite3_bind_int64(g.stmt, 7, device_row_id);
  }

  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  if (update_win_fields) {
    const std::string clean_win_user = Trim(win_username).substr(0, 128);
    StmtGuard gw;
    if (keep_win_password) {
      if (sqlite3_prepare_v2(
              db_,
              "UPDATE saved_devices SET win_username = ?, win_auto_unlock = ? WHERE id = ?;",
              -1, &gw.stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(gw.stmt, 1, clean_win_user.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(gw.stmt, 2, win_auto_unlock ? 1 : 0);
        sqlite3_bind_int64(gw.stmt, 3, device_row_id);
        sqlite3_step(gw.stmt);
      }
    } else {
      const std::string enc_win_pass =
          win_password.empty() ? std::string{} : EncryptSecret(win_password.substr(0, 128));
      if (sqlite3_prepare_v2(
              db_,
              "UPDATE saved_devices SET win_username = ?, win_password_enc = ?, win_auto_unlock = ? WHERE id = ?;",
              -1, &gw.stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(gw.stmt, 1, clean_win_user.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(gw.stmt, 2, enc_win_pass.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(gw.stmt, 3, win_auto_unlock ? 1 : 0);
        sqlite3_bind_int64(gw.stmt, 4, device_row_id);
        sqlite3_step(gw.stmt);
      }
    }
  }
  return true;
}

bool AccountStore::DeleteDevice(int64_t user_id, int64_t device_row_id,
                                std::string* error) {
  std::lock_guard<std::mutex> lock(mutex_);
  int64_t folder_id = 0;
  {
    StmtGuard q;
    if (sqlite3_prepare_v2(db_,
                           "SELECT folder_id FROM saved_devices WHERE id = ?;",
                           -1, &q.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_int64(q.stmt, 1, device_row_id);
    if (sqlite3_step(q.stmt) != SQLITE_ROW) {
      if (error) *error = "not_found";
      return false;
    }
    folder_id = sqlite3_column_int64(q.stmt, 0);
  }
  if (!CanEditFolderLocked(user_id, folder_id)) {
    if (error) *error = "forbidden";
    return false;
  }
  StmtGuard g;
  if (sqlite3_prepare_v2(db_, "DELETE FROM saved_devices WHERE id = ?;", -1,
                         &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int64(g.stmt, 1, device_row_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return true;
}

bool AccountStore::SetDeviceFavorite(int64_t user_id, int64_t device_row_id,
                                     bool is_favorite, std::string* error) {
  std::lock_guard<std::mutex> lock(mutex_);
  int64_t folder_id = 0;
  {
    StmtGuard q;
    if (sqlite3_prepare_v2(db_,
                           "SELECT folder_id FROM saved_devices WHERE id = ?;",
                           -1, &q.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_int64(q.stmt, 1, device_row_id);
    if (sqlite3_step(q.stmt) != SQLITE_ROW) {
      if (error) *error = "not_found";
      return false;
    }
    folder_id = sqlite3_column_int64(q.stmt, 0);
  }
  if (!CanEditFolderLocked(user_id, folder_id)) {
    if (error) *error = "forbidden";
    return false;
  }
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE saved_devices SET is_favorite = ?, updated_at = ? WHERE id = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int(g.stmt, 1, is_favorite ? 1 : 0);
  sqlite3_bind_int64(g.stmt, 2, NowSeconds());
  sqlite3_bind_int64(g.stmt, 3, device_row_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return true;
}

void AccountStore::PurgeExpiredChatLocked() {
  StmtGuard g;
  if (sqlite3_prepare_v2(db_, "DELETE FROM chat_messages WHERE created_at < ?;",
                         -1, &g.stmt, nullptr) != SQLITE_OK) {
    return;
  }
  sqlite3_bind_int64(g.stmt, 1, NowSeconds() - kChatRetentionSeconds);
  sqlite3_step(g.stmt);
}

void AccountStore::PurgeExpiredChat() {
  std::lock_guard<std::mutex> lock(mutex_);
  PurgeExpiredChatLocked();
}

std::optional<ChatMessageRecord> AccountStore::SendChatMessage(
    const std::string& raw_sender_id, const std::string& raw_recipient_id,
    const std::string& raw_sender_name, const std::string& raw_text,
    std::string* error) {
  const std::string sender_id = NormalizeDeviceId(raw_sender_id);
  const std::string recipient_id = NormalizeDeviceId(raw_recipient_id);
  if (sender_id.size() != 9 || recipient_id.size() != 9 || sender_id == recipient_id) {
    if (error) *error = "invalid_peer_id";
    return std::nullopt;
  }
  const std::string text = Trim(raw_text);
  if (text.empty() || text.size() > 2000) {
    if (error) *error = "invalid_message";
    return std::nullopt;
  }
  std::string sender_name = Trim(raw_sender_name);
  if (sender_name.size() > 64) sender_name.resize(64);
  if (sender_name.empty()) sender_name = sender_id;

  const std::string& peer_a = (sender_id < recipient_id) ? sender_id : recipient_id;
  const std::string& peer_b = (sender_id < recipient_id) ? recipient_id : sender_id;
  const int64_t now = NowSeconds();

  std::lock_guard<std::mutex> lock(mutex_);
  PurgeExpiredChatLocked();

  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO chat_messages (peer_a, peer_b, sender_id, sender_name, text, created_at) "
          "VALUES (?, ?, ?, ?, ?, ?);",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_text(g.stmt, 1, peer_a.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 2, peer_b.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 3, sender_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, sender_name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 5, text.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 6, now);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return std::nullopt;
  }

  ChatMessageRecord rec;
  rec.id = sqlite3_last_insert_rowid(db_);
  rec.sender_id = sender_id;
  rec.recipient_id = recipient_id;
  rec.sender_name = sender_name;
  rec.text = text;
  rec.created_at = now;
  return rec;
}

std::vector<ChatMessageRecord> AccountStore::FetchChatMessages(
    const std::string& raw_my_id, const std::string& raw_peer_id,
    int64_t since_id, int limit) {
  std::vector<ChatMessageRecord> result;
  const std::string my_id = NormalizeDeviceId(raw_my_id);
  const std::string peer_id = NormalizeDeviceId(raw_peer_id);
  if (my_id.size() != 9) return result;
  if (!raw_peer_id.empty() && peer_id.size() != 9) return result;
  if (limit <= 0 || limit > 500) limit = 200;

  std::lock_guard<std::mutex> lock(mutex_);
  PurgeExpiredChatLocked();

  StmtGuard g;
  if (!peer_id.empty()) {
    const std::string& peer_a = (my_id < peer_id) ? my_id : peer_id;
    const std::string& peer_b = (my_id < peer_id) ? peer_id : my_id;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT id, peer_a, peer_b, sender_id, sender_name, text, created_at "
            "FROM chat_messages "
            "WHERE peer_a = ? AND peer_b = ? AND id > ? "
            "ORDER BY id ASC LIMIT ?;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
      return result;
    }
    sqlite3_bind_text(g.stmt, 1, peer_a.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 2, peer_b.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(g.stmt, 3, since_id);
    sqlite3_bind_int64(g.stmt, 4, limit);
  } else {
    if (sqlite3_prepare_v2(
            db_,
            "SELECT id, peer_a, peer_b, sender_id, sender_name, text, created_at "
            "FROM chat_messages "
            "WHERE (peer_a = ? OR peer_b = ?) AND id > ? "
            "ORDER BY id ASC LIMIT ?;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
      return result;
    }
    sqlite3_bind_text(g.stmt, 1, my_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 2, my_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(g.stmt, 3, since_id);
    sqlite3_bind_int64(g.stmt, 4, limit);
  }

  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    ChatMessageRecord rec;
    rec.id = sqlite3_column_int64(g.stmt, 0);
    const std::string pa = ColumnText(g.stmt, 1);
    const std::string pb = ColumnText(g.stmt, 2);
    rec.sender_id = ColumnText(g.stmt, 3);
    rec.recipient_id = (rec.sender_id == pa) ? pb : pa;
    rec.sender_name = ColumnText(g.stmt, 4);
    rec.text = ColumnText(g.stmt, 5);
    rec.created_at = sqlite3_column_int64(g.stmt, 6);
    result.push_back(std::move(rec));
  }
  return result;
}

namespace {
std::string NormalizeSlug(const std::string& raw) {
  std::string out;
  bool last_dash = false;
  for (unsigned char c : raw) {
    if (std::isalnum(c)) {
      out.push_back(static_cast<char>(std::tolower(c)));
      last_dash = false;
    } else if ((c == '-' || c == '_' || c == '.' || c == ' ') && !out.empty() && !last_dash) {
      out.push_back('-');
      last_dash = true;
    }
    if (out.size() >= 48) break;
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  return out;
}

std::string SanitizeColor(const std::string& raw, const std::string& fallback) {
  std::string s = Trim(raw);
  if (s.size() == 7 && s[0] == '#') {
    bool ok = true;
    for (size_t i = 1; i < 7; ++i) {
      if (!std::isxdigit(static_cast<unsigned char>(s[i]))) { ok = false; break; }
    }
    if (ok) return s;
  }
  return fallback;
}
}  // namespace

CommercialSummary AccountStore::GetCommercialSummary() const {
  std::lock_guard<std::mutex> lock(mutex_);
  CommercialSummary s;
  const int64_t now = NowSeconds();
  const int64_t in_7d = now + 7LL * 24 * 3600;
  std::map<std::string, int64_t> plans;
  std::set<std::string> companies;

  {
    StmtGuard g;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT active, company_name, plan_name, expires_at, monthly_price_cents "
            "FROM users;",
            -1, &g.stmt, nullptr) == SQLITE_OK) {
      while (sqlite3_step(g.stmt) == SQLITE_ROW) {
        ++s.total_accounts;
        const bool active = sqlite3_column_int(g.stmt, 0) != 0;
        const std::string company = Trim(ColumnText(g.stmt, 1));
        std::string plan = Trim(ColumnText(g.stmt, 2));
        if (plan.empty()) plan = "Pro";
        const int64_t exp = sqlite3_column_int64(g.stmt, 3);
        const int64_t price = sqlite3_column_int64(g.stmt, 4);
        if (!company.empty()) companies.insert(NormalizeUsername(company));
        plans[plan]++;
        const bool expired = (exp > 0 && now > exp);
        if (!active) {
          ++s.suspended_accounts;
        } else if (expired) {
          ++s.expired_accounts;
        } else {
          ++s.active_accounts;
          s.mrr_cents += std::max<int64_t>(0, price);
          if (exp > 0 && exp <= in_7d) ++s.expiring_7d_accounts;
        }
      }
    }
  }
  s.total_companies = static_cast<int64_t>(companies.size());
  for (const auto& [k, v] : plans) s.plan_breakdown[k] = v;

  auto count_query = [&](const char* sql) -> int64_t {
    StmtGuard g;
    if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) == SQLITE_OK &&
        sqlite3_step(g.stmt) == SQLITE_ROW) {
      return sqlite3_column_int64(g.stmt, 0);
    }
    return 0;
  };
  s.total_folders = count_query("SELECT COUNT(*) FROM folders;");
  s.total_devices = count_query("SELECT COUNT(*) FROM saved_devices;");
  s.active_sr_links = count_query(
      "SELECT COUNT(*) FROM soporte_rapido_profiles p "
      "JOIN users u ON u.id = p.user_id WHERE p.enabled = 1 AND u.active = 1;");
  return s;
}

BrandingConfig AccountStore::GetBrandingConfig() const {
  std::lock_guard<std::mutex> lock(mutex_);
  BrandingConfig cfg;
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT brand_name, tagline, primary_color, accent_color, logo_url, "
          "support_email, support_url, download_win_url, download_mac_url, footer_text, "
          "guest_session_limit_seconds, updated_at, custom_domain, mascot_url, "
          "video_profile, video_codec, video_quality, video_fps, video_degradation, "
          "video_direct_start_mbps, video_relay_start_mbps, video_max_bitrate_mbps, video_encoding_mode, show_mascot, "
          "mascot_sprite_url, mascot_sprite_frames, mascot_sprite_fps, "
          "login_title, login_subtitle, login_bg_url, login_bg_opacity, "
          "turnstile_enabled, turnstile_site_key, turnstile_secret_key, admin_totp_enabled, admin_totp_secret, "
          "admin_login_title, admin_login_subtitle, admin_login_logo_url, admin_login_bg_url, admin_login_bg_opacity, "
          "portal_login_title, portal_login_subtitle, portal_login_logo_url, portal_login_bg_url, portal_login_bg_opacity, app_icon_url "
          "FROM branding_settings WHERE id = 1;",
          -1, &g.stmt, nullptr) == SQLITE_OK &&
      sqlite3_step(g.stmt) == SQLITE_ROW) {
    auto v = [&](int col, const std::string& def) {
      std::string t = ColumnText(g.stmt, col);
      return t.empty() ? def : t;
    };
    cfg.brand_name = v(0, cfg.brand_name);
    cfg.tagline = v(1, cfg.tagline);
    cfg.primary_color = SanitizeColor(ColumnText(g.stmt, 2), cfg.primary_color);
    cfg.accent_color = SanitizeColor(ColumnText(g.stmt, 3), cfg.accent_color);
    cfg.logo_url = v(4, cfg.logo_url);
    cfg.support_email = ColumnText(g.stmt, 5);
    cfg.support_url = ColumnText(g.stmt, 6);
    cfg.download_win_url = ColumnText(g.stmt, 7);
    cfg.download_mac_url = ColumnText(g.stmt, 8);
    cfg.footer_text = v(9, cfg.footer_text);
    cfg.guest_session_limit_seconds =
        std::clamp(sqlite3_column_int(g.stmt, 10), 0, 86400);
    cfg.updated_at = sqlite3_column_int64(g.stmt, 11);
    cfg.custom_domain = ColumnText(g.stmt, 12);
    cfg.mascot_url = ColumnText(g.stmt, 13);
    cfg.video_profile = v(14, "ultra");
    cfg.video_codec = v(15, "h265");
    cfg.video_quality = std::clamp(sqlite3_column_int(g.stmt, 16), 0, 2);
    cfg.video_fps = sqlite3_column_int(g.stmt, 17) >= 50 ? 60 : 30;
    cfg.video_degradation = std::clamp(sqlite3_column_int(g.stmt, 18), 0, 2);
    cfg.video_direct_start_mbps = std::clamp(sqlite3_column_int(g.stmt, 19), 1, 20);
    cfg.video_relay_start_mbps = std::clamp(sqlite3_column_int(g.stmt, 20), 1, 15);
    cfg.video_max_bitrate_mbps = std::clamp(sqlite3_column_int(g.stmt, 21), 0, 30);
    cfg.video_encoding_mode = sqlite3_column_int(g.stmt, 22) != 0 ? 1 : 0;
    cfg.show_mascot = sqlite3_column_int(g.stmt, 23) != 0;
    cfg.mascot_sprite_url = ColumnText(g.stmt, 24);
    cfg.mascot_sprite_frames = std::clamp(sqlite3_column_int(g.stmt, 25), 0, 240);
    cfg.mascot_sprite_fps = std::clamp(sqlite3_column_int(g.stmt, 26), 1, 60);
    cfg.login_title = ColumnText(g.stmt, 27);
    cfg.login_subtitle = ColumnText(g.stmt, 28);
    cfg.login_bg_url = ColumnText(g.stmt, 29);
    cfg.login_bg_opacity = std::clamp(sqlite3_column_int(g.stmt, 30), 0, 100);
    cfg.turnstile_enabled = sqlite3_column_int(g.stmt, 31) != 0;
    cfg.turnstile_site_key = ColumnText(g.stmt, 32);
    cfg.turnstile_secret_key = ColumnText(g.stmt, 33);
    cfg.admin_totp_enabled = sqlite3_column_int(g.stmt, 34) != 0;
    cfg.admin_totp_secret = ColumnText(g.stmt, 35);
    cfg.admin_login_title = ColumnText(g.stmt, 36);
    cfg.admin_login_subtitle = ColumnText(g.stmt, 37);
    cfg.admin_login_logo_url = ColumnText(g.stmt, 38);
    cfg.admin_login_bg_url = ColumnText(g.stmt, 39);
    cfg.admin_login_bg_opacity = std::clamp(sqlite3_column_int(g.stmt, 40), 0, 100);
    cfg.portal_login_title = ColumnText(g.stmt, 41);
    cfg.portal_login_subtitle = ColumnText(g.stmt, 42);
    cfg.portal_login_logo_url = ColumnText(g.stmt, 43);
    cfg.portal_login_bg_url = ColumnText(g.stmt, 44);
    cfg.portal_login_bg_opacity = std::clamp(sqlite3_column_int(g.stmt, 45), 0, 100);
    cfg.app_icon_url = ColumnText(g.stmt, 46);
  }
  return cfg;
}

bool AccountStore::SaveBrandingConfig(const BrandingConfig& in, std::string* error) {
  const std::string brand = Trim(in.brand_name).substr(0, 80);
  if (brand.empty()) {
    if (error) *error = "invalid_brand_name";
    return false;
  }
  const std::string tagline = Trim(in.tagline).substr(0, 160);
  const std::string primary = SanitizeColor(in.primary_color, "#0284c7");
  const std::string accent = SanitizeColor(in.accent_color, "#0b224b");
  const std::string logo = Trim(in.logo_url).substr(0, 2800000);
  const std::string app_icon = Trim(in.app_icon_url).substr(0, 4000000);
  const std::string mascot = Trim(in.mascot_url).substr(0, 22000000);
  const int show_mascot = in.show_mascot ? 1 : 0;
  const std::string mascot_sprite = Trim(in.mascot_sprite_url).substr(0, 16000000);
  const int mascot_sprite_frames = std::clamp(in.mascot_sprite_frames, 0, 240);
  const int mascot_sprite_fps = std::clamp(in.mascot_sprite_fps, 1, 60);
  const std::string login_title = Trim(in.login_title).substr(0, 100);
  const std::string login_subtitle = Trim(in.login_subtitle).substr(0, 200);
  const std::string login_bg = Trim(in.login_bg_url).substr(0, 8000000);
  const int login_bg_opacity = std::clamp(in.login_bg_opacity, 0, 100);
  const int turnstile_enabled = in.turnstile_enabled ? 1 : 0;
  const std::string turnstile_site = Trim(in.turnstile_site_key).substr(0, 160);
  const std::string turnstile_secret = Trim(in.turnstile_secret_key).substr(0, 160);
  const std::string adm_l_title = Trim(in.admin_login_title).substr(0, 100);
  const std::string adm_l_sub = Trim(in.admin_login_subtitle).substr(0, 200);
  const std::string adm_l_logo = Trim(in.admin_login_logo_url).substr(0, 2800000);
  const std::string adm_l_bg = Trim(in.admin_login_bg_url).substr(0, 8000000);
  const int adm_l_op = std::clamp(in.admin_login_bg_opacity, 0, 100);
  const std::string por_l_title = Trim(in.portal_login_title).substr(0, 100);
  const std::string por_l_sub = Trim(in.portal_login_subtitle).substr(0, 200);
  const std::string por_l_logo = Trim(in.portal_login_logo_url).substr(0, 2800000);
  const std::string por_l_bg = Trim(in.portal_login_bg_url).substr(0, 8000000);
  const int por_l_op = std::clamp(in.portal_login_bg_opacity, 0, 100);
  const std::string email = Trim(in.support_email).substr(0, 120);
  const std::string surl = Trim(in.support_url).substr(0, 240);
  const std::string dwin = Trim(in.download_win_url).substr(0, 300);
  const std::string dmac = Trim(in.download_mac_url).substr(0, 300);
  const std::string footer = Trim(in.footer_text).substr(0, 160);
  const std::string cdomain = Trim(in.custom_domain).substr(0, 160);
  const int guest_limit = std::clamp(in.guest_session_limit_seconds, 0, 86400);
  const std::string vprof = Trim(in.video_profile).empty() ? "ultra" : Trim(in.video_profile).substr(0, 24);
  const std::string vcodec = (in.video_codec == "av1" || in.video_codec == "h264" || in.video_codec == "h264_only")
                                 ? in.video_codec
                                 : "h265";
  const int vqual = std::clamp(in.video_quality, 0, 2);
  const int vfps = in.video_fps >= 50 ? 60 : 30;
  const int vdeg = std::clamp(in.video_degradation, 0, 2);
  const int vdir = std::clamp(in.video_direct_start_mbps, 1, 20);
  const int vrel = std::clamp(in.video_relay_start_mbps, 1, 15);
  const int vmax = std::clamp(in.video_max_bitrate_mbps, 0, 30);
  const int venc = in.video_encoding_mode != 0 ? 1 : 0;

  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO branding_settings(id, brand_name, tagline, primary_color, accent_color, "
          "logo_url, mascot_url, support_email, support_url, download_win_url, download_mac_url, footer_text, "
          "custom_domain, guest_session_limit_seconds, video_profile, video_codec, video_quality, video_fps, "
          "video_degradation, video_direct_start_mbps, video_relay_start_mbps, video_max_bitrate_mbps, "
          "video_encoding_mode, show_mascot, mascot_sprite_url, mascot_sprite_frames, mascot_sprite_fps, "
          "login_title, login_subtitle, login_bg_url, login_bg_opacity, "
          "turnstile_enabled, turnstile_site_key, turnstile_secret_key, "
          "admin_login_title, admin_login_subtitle, admin_login_logo_url, admin_login_bg_url, admin_login_bg_opacity, "
          "portal_login_title, portal_login_subtitle, portal_login_logo_url, portal_login_bg_url, portal_login_bg_opacity, app_icon_url, updated_at) "
          "VALUES(1, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
          "ON CONFLICT(id) DO UPDATE SET "
          "brand_name=excluded.brand_name, tagline=excluded.tagline, "
          "primary_color=excluded.primary_color, accent_color=excluded.accent_color, "
          "logo_url=excluded.logo_url, mascot_url=excluded.mascot_url, support_email=excluded.support_email, "
          "support_url=excluded.support_url, download_win_url=excluded.download_win_url, "
          "download_mac_url=excluded.download_mac_url, footer_text=excluded.footer_text, "
          "custom_domain=excluded.custom_domain, "
          "guest_session_limit_seconds=excluded.guest_session_limit_seconds, "
          "video_profile=excluded.video_profile, video_codec=excluded.video_codec, "
          "video_quality=excluded.video_quality, video_fps=excluded.video_fps, "
          "video_degradation=excluded.video_degradation, "
          "video_direct_start_mbps=excluded.video_direct_start_mbps, "
          "video_relay_start_mbps=excluded.video_relay_start_mbps, "
          "video_max_bitrate_mbps=excluded.video_max_bitrate_mbps, "
          "video_encoding_mode=excluded.video_encoding_mode, "
          "show_mascot=excluded.show_mascot, "
          "mascot_sprite_url=excluded.mascot_sprite_url, "
          "mascot_sprite_frames=excluded.mascot_sprite_frames, "
          "mascot_sprite_fps=excluded.mascot_sprite_fps, "
          "login_title=excluded.login_title, "
          "login_subtitle=excluded.login_subtitle, "
          "login_bg_url=excluded.login_bg_url, "
          "login_bg_opacity=excluded.login_bg_opacity, "
          "turnstile_enabled=excluded.turnstile_enabled, "
          "turnstile_site_key=excluded.turnstile_site_key, "
          "turnstile_secret_key=excluded.turnstile_secret_key, "
          "admin_login_title=excluded.admin_login_title, "
          "admin_login_subtitle=excluded.admin_login_subtitle, "
          "admin_login_logo_url=excluded.admin_login_logo_url, "
          "admin_login_bg_url=excluded.admin_login_bg_url, "
          "admin_login_bg_opacity=excluded.admin_login_bg_opacity, "
          "portal_login_title=excluded.portal_login_title, "
          "portal_login_subtitle=excluded.portal_login_subtitle, "
          "portal_login_logo_url=excluded.portal_login_logo_url, "
          "portal_login_bg_url=excluded.portal_login_bg_url, "
          "portal_login_bg_opacity=excluded.portal_login_bg_opacity, "
          "app_icon_url=excluded.app_icon_url, "
          "updated_at=excluded.updated_at;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_text(g.stmt, 1, brand.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 2, tagline.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 3, primary.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, accent.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 5, logo.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 6, mascot.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 7, email.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 8, surl.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 9, dwin.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 10, dmac.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 11, footer.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 12, cdomain.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 13, guest_limit);
  sqlite3_bind_text(g.stmt, 14, vprof.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 15, vcodec.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 16, vqual);
  sqlite3_bind_int(g.stmt, 17, vfps);
  sqlite3_bind_int(g.stmt, 18, vdeg);
  sqlite3_bind_int(g.stmt, 19, vdir);
  sqlite3_bind_int(g.stmt, 20, vrel);
  sqlite3_bind_int(g.stmt, 21, vmax);
  sqlite3_bind_int(g.stmt, 22, venc);
  sqlite3_bind_int(g.stmt, 23, show_mascot);
  sqlite3_bind_text(g.stmt, 24, mascot_sprite.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 25, mascot_sprite_frames);
  sqlite3_bind_int(g.stmt, 26, mascot_sprite_fps);
  sqlite3_bind_text(g.stmt, 27, login_title.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 28, login_subtitle.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 29, login_bg.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 30, login_bg_opacity);
  sqlite3_bind_int(g.stmt, 31, turnstile_enabled);
  sqlite3_bind_text(g.stmt, 32, turnstile_site.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 33, turnstile_secret.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 34, adm_l_title.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 35, adm_l_sub.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 36, adm_l_logo.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 37, adm_l_bg.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 38, adm_l_op);
  sqlite3_bind_text(g.stmt, 39, por_l_title.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 40, por_l_sub.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 41, por_l_logo.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 42, por_l_bg.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 43, por_l_op);
  sqlite3_bind_text(g.stmt, 44, app_icon.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 45, NowSeconds());
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return true;
}

void AccountStore::RecordAuditLog(const std::string& actor,
                                  const std::string& action,
                                  const std::string& target,
                                  const std::string& detail) {
  std::lock_guard<std::mutex> lock(mutex_);
  const int64_t now = NowSeconds();
  {
    StmtGuard prune;
    if (sqlite3_prepare_v2(db_, "DELETE FROM audit_logs WHERE created_at < ?;",
                           -1, &prune.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(prune.stmt, 1, now - 90LL * 24 * 3600);
      sqlite3_step(prune.stmt);
    }
  }
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO audit_logs(actor, action, target, detail, created_at) "
          "VALUES(?, ?, ?, ?, ?);",
          -1, &g.stmt, nullptr) == SQLITE_OK) {
    sqlite3_bind_text(g.stmt, 1, actor.substr(0, 64).c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 2, action.substr(0, 64).c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 3, target.substr(0, 120).c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 4, detail.substr(0, 400).c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(g.stmt, 5, now);
    sqlite3_step(g.stmt);
  }
}

std::vector<AuditLogEntry> AccountStore::ListAuditLogs(int limit) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<AuditLogEntry> out;
  if (limit <= 0 || limit > 500) limit = 100;
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT id, actor, action, target, detail, created_at "
          "FROM audit_logs ORDER BY id DESC LIMIT ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return out;
  }
  sqlite3_bind_int(g.stmt, 1, limit);
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    AuditLogEntry e;
    e.id = sqlite3_column_int64(g.stmt, 0);
    e.actor = ColumnText(g.stmt, 1);
    e.action = ColumnText(g.stmt, 2);
    e.target = ColumnText(g.stmt, 3);
    e.detail = ColumnText(g.stmt, 4);
    e.created_at = sqlite3_column_int64(g.stmt, 5);
    out.push_back(std::move(e));
  }
  return out;
}

namespace {
SoporteRapidoProfile ReadSoporteRapidoRow(sqlite3_stmt* stmt) {
  SoporteRapidoProfile p;
  p.user_id = sqlite3_column_int64(stmt, 0);
  p.owner_username = ColumnText(stmt, 1);
  p.owner_display_name = ColumnText(stmt, 2);
  p.slug = ColumnText(stmt, 3);
  p.token = ColumnText(stmt, 4);
  p.enabled = sqlite3_column_int(stmt, 5) != 0;
  p.title = ColumnText(stmt, 6);
  p.welcome_message = ColumnText(stmt, 7);
  p.accent_color = SanitizeColor(ColumnText(stmt, 8), "#0284c7");
  p.logo_url = ColumnText(stmt, 9);
  p.updated_at = sqlite3_column_int64(stmt, 10);
  p.module_name = ColumnText(stmt, 11);
  if (p.module_name.empty()) p.module_name = p.title.empty() ? "Mi QuickSupport" : p.title;
  p.window_title = ColumnText(stmt, 12);
  if (p.window_title.empty()) p.window_title = "Mi QuickSupport";
  p.bg_color = SanitizeColor(ColumnText(stmt, 13), "#ffffff");
  p.text_color = SanitizeColor(ColumnText(stmt, 14), "#1e293b");
  p.target_folder_id = sqlite3_column_int64(stmt, 15);
  p.auto_add_to_folder = sqlite3_column_int(stmt, 16) != 0;
  p.allow_description = sqlite3_column_int(stmt, 17) != 0;
  p.allow_chat = sqlite3_column_int(stmt, 18) != 0;
  p.show_csat = sqlite3_column_int(stmt, 19) != 0;
  p.disclaimer_enabled = sqlite3_column_int(stmt, 20) != 0;
  p.disclaimer_text = ColumnText(stmt, 21);
  p.website_url = ColumnText(stmt, 22);
  if (p.website_url.empty()) p.website_url = "https://remoto.torobyte.com";
  p.target_folder_name = ColumnText(stmt, 23);
  return p;
}

constexpr const char* kSoporteRapidoSelectCols = R"SQL(
      SELECT p.user_id, u.username, u.display_name, p.slug, p.token, p.enabled,
             p.title, p.welcome_message, p.accent_color, p.logo_url, p.updated_at,
             p.module_name, p.window_title, p.bg_color, p.text_color,
             p.target_folder_id, p.auto_add_to_folder, p.allow_description,
             p.allow_chat, p.show_csat, p.disclaimer_enabled, p.disclaimer_text,
             p.website_url, COALESCE(f.name, '')
      FROM soporte_rapido_profiles p
      JOIN users u ON u.id = p.user_id
      LEFT JOIN folders f ON f.id = p.target_folder_id AND f.owner_user_id = p.user_id
)SQL";
}  // namespace

std::optional<SoporteRapidoProfile> AccountStore::GetOrCreateSoporteRapidoProfile(
    int64_t user_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto load = [&]() -> std::optional<SoporteRapidoProfile> {
    StmtGuard g;
    const std::string sql = std::string(kSoporteRapidoSelectCols) + " WHERE p.user_id = ?;";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &g.stmt, nullptr) != SQLITE_OK) return std::nullopt;
    sqlite3_bind_int64(g.stmt, 1, user_id);
    if (sqlite3_step(g.stmt) != SQLITE_ROW) return std::nullopt;
    return ReadSoporteRapidoRow(g.stmt);
  };
  if (auto existing = load()) return existing;

  std::string username, display_name;
  {
    StmtGuard uq;
    if (sqlite3_prepare_v2(db_, "SELECT username, display_name FROM users WHERE id = ?;",
                           -1, &uq.stmt, nullptr) != SQLITE_OK) return std::nullopt;
    sqlite3_bind_int64(uq.stmt, 1, user_id);
    if (sqlite3_step(uq.stmt) != SQLITE_ROW) return std::nullopt;
    username = ColumnText(uq.stmt, 0);
    display_name = ColumnText(uq.stmt, 1);
  }
  std::string base_slug = NormalizeSlug(username);
  if (base_slug.size() < 3) base_slug = "tecnico-" + std::to_string(user_id);
  std::string slug = base_slug;
  static constexpr char kCodeChars[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  auto gen_code6 = []() -> std::string {
    unsigned char raw[6]{};
    if (RAND_bytes(raw, sizeof(raw)) != 1) return "";
    std::string out(6, 'A');
    for (int i = 0; i < 6; ++i) out[i] = kCodeChars[raw[i] % (sizeof(kCodeChars) - 1)];
    return out;
  };
  std::string token = gen_code6();
  if (token.empty()) return std::nullopt;
  const std::string title = "Soporte Rápido — " + (display_name.empty() ? username : display_name);
  const std::string welcome = "Espere hasta que su asociado se conecte a la sesión.";
  const int64_t now = NowSeconds();

  for (int attempt = 0; attempt < 5; ++attempt) {
    StmtGuard ins;
    if (sqlite3_prepare_v2(
            db_,
            "INSERT INTO soporte_rapido_profiles(user_id, slug, token, enabled, title, welcome_message, accent_color, logo_url, updated_at) "
            "VALUES(?, ?, ?, 1, ?, ?, '#0284c7', '', ?);",
            -1, &ins.stmt, nullptr) != SQLITE_OK) {
      return std::nullopt;
    }
    sqlite3_bind_int64(ins.stmt, 1, user_id);
    sqlite3_bind_text(ins.stmt, 2, slug.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins.stmt, 3, token.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins.stmt, 4, title.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins.stmt, 5, welcome.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(ins.stmt, 6, now);
    if (sqlite3_step(ins.stmt) == SQLITE_DONE) return load();
    slug = base_slug + "-" + std::to_string(user_id + attempt + 1);
    token = gen_code6();
  }
  return load();
}

std::optional<SoporteRapidoProfile> AccountStore::UpdateSoporteRapidoProfile(
    int64_t user_id, const SoporteRapidoUpdateInput& input,
    std::string* error) {
  auto cur = GetOrCreateSoporteRapidoProfile(user_id);
  if (!cur) {
    if (error) *error = "not_found";
    return std::nullopt;
  }
  const std::string slug = NormalizeSlug(input.slug.empty() ? cur->slug : input.slug);
  if (slug.size() < 3 || slug.size() > 48) {
    if (error) *error = "invalid_slug";
    return std::nullopt;
  }
  std::string new_token = cur->token;
  if (!input.custom_code.empty()) {
    std::string cleaned;
    for (unsigned char ch : input.custom_code) {
      if (std::isalnum(ch)) {
        cleaned.push_back(static_cast<char>(std::toupper(ch)));
        if (cleaned.size() == 6) break;
      }
    }
    if (cleaned.size() < 4 || cleaned.size() > 6) {
      if (error) *error = "invalid_code";
      return std::nullopt;
    }
    new_token = cleaned;
  }
  const std::string module_name = Trim(input.module_name.empty() ? input.title : input.module_name).substr(0, 80);
  const std::string window_title = Trim(input.window_title.empty() ? "Mi QuickSupport" : input.window_title).substr(0, 80);
  const std::string title = Trim(input.title.empty() ? module_name : input.title).substr(0, 100);
  const std::string welcome = Trim(input.welcome_message).substr(0, 500);
  const std::string accent = SanitizeColor(input.accent_color, "#0284c7");
  const std::string bg_color = SanitizeColor(input.bg_color, "#ffffff");
  const std::string text_color = SanitizeColor(input.text_color, "#1e293b");
  const std::string logo = Trim(input.logo_url).substr(0, 350000);
  const std::string disclaimer = Trim(input.disclaimer_text).substr(0, 600);
  const std::string website = Trim(input.website_url).substr(0, 160);
  int64_t target_folder_id = input.target_folder_id;

  std::lock_guard<std::mutex> lock(mutex_);
  if (target_folder_id > 0) {
    StmtGuard fq;
    bool owns = false;
    if (sqlite3_prepare_v2(
            db_, "SELECT 1 FROM folders WHERE id = ? AND owner_user_id = ? LIMIT 1;",
            -1, &fq.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(fq.stmt, 1, target_folder_id);
      sqlite3_bind_int64(fq.stmt, 2, user_id);
      owns = (sqlite3_step(fq.stmt) == SQLITE_ROW);
    }
    if (!owns) target_folder_id = 0;
  }

  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE soporte_rapido_profiles "
          "SET slug = ?, token = ?, enabled = ?, module_name = ?, window_title = ?, title = ?, "
          "    welcome_message = ?, accent_color = ?, bg_color = ?, text_color = ?, "
          "    logo_url = ?, target_folder_id = ?, auto_add_to_folder = ?, "
          "    allow_description = ?, allow_chat = ?, show_csat = ?, "
          "    disclaimer_enabled = ?, disclaimer_text = ?, website_url = ?, updated_at = ? "
          "WHERE user_id = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_text(g.stmt, 1, slug.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 2, new_token.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 3, input.enabled ? 1 : 0);
  sqlite3_bind_text(g.stmt, 4, module_name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 5, window_title.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 6, title.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 7, welcome.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 8, accent.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 9, bg_color.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 10, text_color.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 11, logo.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 12, target_folder_id);
  sqlite3_bind_int(g.stmt, 13, input.auto_add_to_folder ? 1 : 0);
  sqlite3_bind_int(g.stmt, 14, input.allow_description ? 1 : 0);
  sqlite3_bind_int(g.stmt, 15, input.allow_chat ? 1 : 0);
  sqlite3_bind_int(g.stmt, 16, input.show_csat ? 1 : 0);
  sqlite3_bind_int(g.stmt, 17, input.disclaimer_enabled ? 1 : 0);
  sqlite3_bind_text(g.stmt, 18, disclaimer.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 19, website.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 20, NowSeconds());
  sqlite3_bind_int64(g.stmt, 21, user_id);
  int rc = sqlite3_step(g.stmt);
  if (rc != SQLITE_DONE) {
    if (error) {
      *error = (rc == SQLITE_CONSTRAINT || rc == SQLITE_CONSTRAINT_UNIQUE)
                   ? "slug_taken"
                   : "db_error";
    }
    return std::nullopt;
  }
  StmtGuard reload;
  const std::string rsql = std::string(kSoporteRapidoSelectCols) + " WHERE p.user_id = ?;";
  if (sqlite3_prepare_v2(db_, rsql.c_str(), -1, &reload.stmt, nullptr) == SQLITE_OK) {
    sqlite3_bind_int64(reload.stmt, 1, user_id);
    if (sqlite3_step(reload.stmt) == SQLITE_ROW) {
      return ReadSoporteRapidoRow(reload.stmt);
    }
  }
  return cur;
}

std::optional<SoporteRapidoProfile> AccountStore::FindSoporteRapidoBySlug(
    const std::string& raw_slug) const {
  const std::string slug = NormalizeSlug(raw_slug);
  if (slug.empty()) return std::nullopt;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  const std::string sql =
      std::string(kSoporteRapidoSelectCols) +
      " WHERE p.slug = ? AND p.enabled = 1 AND u.active = 1"
      "   AND (u.expires_at = 0 OR u.expires_at > ?);";
  if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &g.stmt, nullptr) != SQLITE_OK) return std::nullopt;
  sqlite3_bind_text(g.stmt, 1, slug.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 2, NowSeconds());
  if (sqlite3_step(g.stmt) != SQLITE_ROW) return std::nullopt;
  return ReadSoporteRapidoRow(g.stmt);
}

std::optional<SoporteRapidoProfile> AccountStore::FindSoporteRapidoByToken(
    const std::string& raw_token) const {
  std::string norm;
  for (unsigned char ch : raw_token) {
    if (std::isalnum(ch)) norm.push_back(static_cast<char>(std::toupper(ch)));
  }
  if (norm.size() < 4 || norm.size() > 64) return std::nullopt;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  const std::string sql =
      std::string(kSoporteRapidoSelectCols) +
      " WHERE UPPER(p.token) = ? AND p.enabled = 1 AND u.active = 1"
      "   AND (u.expires_at = 0 OR u.expires_at > ?);";
  if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &g.stmt, nullptr) != SQLITE_OK) return std::nullopt;
  sqlite3_bind_text(g.stmt, 1, norm.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 2, NowSeconds());
  if (sqlite3_step(g.stmt) != SQLITE_ROW) return std::nullopt;
  return ReadSoporteRapidoRow(g.stmt);
}

bool AccountStore::CheckinSoporteRapidoDevice(const std::string& token,
                                              const std::string& raw_device_id,
                                              const std::string& raw_device_name,
                                              const std::string& password,
                                              const std::string& platform,
                                              const std::string& raw_description,
                                              std::string* owner_name_out,
                                              std::string* folder_name_out,
                                              std::string* error) {
  auto prof = FindSoporteRapidoByToken(token);
  if (!prof) {
    if (error) *error = "invalid_token";
    return false;
  }
  const std::string device_id = NormalizeDeviceId(raw_device_id);
  if (device_id.size() != 9) {
    if (error) *error = "invalid_device_id";
    return false;
  }
  std::string name = Trim(raw_device_name).substr(0, 80);
  if (name.empty()) name = "Cliente " + device_id.substr(0, 3) + " " + device_id.substr(3, 3) + " " + device_id.substr(6);
  const std::string enc_pw = EncryptSecret(password.substr(0, 32));
  const std::string desc = Trim(raw_description).substr(0, 300);
  std::string notes = "QuickSupport (" + (platform.empty() ? "Portable" : platform.substr(0, 24)) + ")";
  if (!desc.empty()) notes += " — " + desc;
  const int64_t now = NowSeconds();

  if (owner_name_out) {
    *owner_name_out = prof->owner_display_name.empty() ? prof->owner_username
                                                       : prof->owner_display_name;
  }
  if (!prof->auto_add_to_folder) {
    if (folder_name_out) *folder_name_out = "";
    return true;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  // 1. Resolve technician's chosen target folder (or fallback to "QuickSupport" / "Soporte Rápido").
  int64_t folder_id = 0;
  std::string folder_name;
  if (prof->target_folder_id > 0) {
    StmtGuard fq;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT id, name FROM folders WHERE id = ? AND owner_user_id = ? LIMIT 1;",
            -1, &fq.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(fq.stmt, 1, prof->target_folder_id);
      sqlite3_bind_int64(fq.stmt, 2, prof->user_id);
      if (sqlite3_step(fq.stmt) == SQLITE_ROW) {
        folder_id = sqlite3_column_int64(fq.stmt, 0);
        folder_name = ColumnText(fq.stmt, 1);
      }
    }
  }
  if (folder_id == 0) {
    StmtGuard fq;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT id, name FROM folders WHERE owner_user_id = ? "
            "AND lower(name) IN ('quicksupport', 'quick support', 'soporte rápido', 'soporte rapido') "
            "ORDER BY id ASC LIMIT 1;",
            -1, &fq.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(fq.stmt, 1, prof->user_id);
      if (sqlite3_step(fq.stmt) == SQLITE_ROW) {
        folder_id = sqlite3_column_int64(fq.stmt, 0);
        folder_name = ColumnText(fq.stmt, 1);
      }
    }
  }
  if (folder_id == 0) {
    StmtGuard fc;
    if (sqlite3_prepare_v2(
            db_,
            "INSERT INTO folders(owner_user_id, name, created_at, updated_at) "
            "VALUES(?, 'QuickSupport', ?, ?);",
            -1, &fc.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_int64(fc.stmt, 1, prof->user_id);
    sqlite3_bind_int64(fc.stmt, 2, now);
    sqlite3_bind_int64(fc.stmt, 3, now);
    if (sqlite3_step(fc.stmt) != SQLITE_DONE) {
      if (error) *error = "db_error";
      return false;
    }
    folder_id = sqlite3_last_insert_rowid(db_);
    folder_name = "QuickSupport";
  }

  // 2. Upsert device inside the target folder.
  int64_t existing_row_id = 0;
  {
    StmtGuard dq;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT id FROM saved_devices WHERE folder_id = ? AND device_id = ? LIMIT 1;",
            -1, &dq.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(dq.stmt, 1, folder_id);
      sqlite3_bind_text(dq.stmt, 2, device_id.c_str(), -1, SQLITE_TRANSIENT);
      if (sqlite3_step(dq.stmt) == SQLITE_ROW) {
        existing_row_id = sqlite3_column_int64(dq.stmt, 0);
      }
    }
  }
  if (existing_row_id > 0) {
    StmtGuard upd;
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE saved_devices SET name = ?, password_enc = ?, notes = ?, updated_at = ? WHERE id = ?;",
            -1, &upd.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_text(upd.stmt, 1, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(upd.stmt, 2, enc_pw.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(upd.stmt, 3, notes.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(upd.stmt, 4, now);
    sqlite3_bind_int64(upd.stmt, 5, existing_row_id);
    if (sqlite3_step(upd.stmt) != SQLITE_DONE) {
      if (error) *error = "db_error";
      return false;
    }
  } else {
    StmtGuard ins;
    if (sqlite3_prepare_v2(
            db_,
            "INSERT INTO saved_devices(folder_id, name, device_id, password_enc, notes, is_favorite, created_at, updated_at) "
            "VALUES(?, ?, ?, ?, ?, 0, ?, ?);",
            -1, &ins.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_int64(ins.stmt, 1, folder_id);
    sqlite3_bind_text(ins.stmt, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins.stmt, 3, device_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins.stmt, 4, enc_pw.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins.stmt, 5, notes.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(ins.stmt, 6, now);
    sqlite3_bind_int64(ins.stmt, 7, now);
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
      if (error) *error = "db_error";
      return false;
    }
  }
  if (folder_name_out) *folder_name_out = folder_name;
  return true;
}
