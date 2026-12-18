#include "account_store.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <map>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <sstream>
#include <vector>

#include "device_password.h"
#include "log.h"

namespace {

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

std::string Base32Encode(const unsigned char* data, size_t len) {
  static constexpr char kAlpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
  std::string out;
  out.reserve((len * 8 + 4) / 5);
  int buffer = 0;
  int bits_left = 0;
  for (size_t i = 0; i < len; ++i) {
    buffer = (buffer << 8) | data[i];
    bits_left += 8;
    while (bits_left >= 5) {
      out.push_back(kAlpha[(buffer >> (bits_left - 5)) & 0x1F]);
      bits_left -= 5;
    }
  }
  if (bits_left > 0) {
    out.push_back(kAlpha[(buffer << (5 - bits_left)) & 0x1F]);
  }
  return out;
}

bool Base32Decode(const std::string& input, std::vector<unsigned char>* out) {
  out->clear();
  int buffer = 0;
  int bits_left = 0;
  for (unsigned char ch : input) {
    if (ch == '=' || std::isspace(ch) || ch == '-') continue;
    int val = -1;
    if (ch >= 'A' && ch <= 'Z') val = ch - 'A';
    else if (ch >= 'a' && ch <= 'z') val = ch - 'a';
    else if (ch >= '2' && ch <= '7') val = 26 + (ch - '2');
    else return false;
    buffer = (buffer << 5) | val;
    bits_left += 5;
    if (bits_left >= 8) {
      out->push_back(static_cast<unsigned char>((buffer >> (bits_left - 8)) & 0xFF));
      bits_left -= 8;
    }
  }
  return !out->empty();
}

std::string UrlEncode(const std::string& raw) {
  std::ostringstream oss;
  oss << std::uppercase << std::hex;
  for (unsigned char c : raw) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
        c == '~') {
      oss << static_cast<char>(c);
    } else {
      oss << '%' << std::setw(2) << std::setfill('0') << static_cast<int>(c);
    }
  }
  return oss.str();
}

std::string RandomHex(size_t bytes) {
  std::vector<unsigned char> raw(bytes, 0);
  if (RAND_bytes(raw.data(), static_cast<int>(bytes)) != 1) return "";
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes * 2);
  for (unsigned char b : raw) {
    out.push_back(kHex[(b >> 4) & 0x0F]);
    out.push_back(kHex[b & 0x0F]);
  }
  return out;
}

std::string CsvEscape(const std::string& raw) {
  bool need_quote = false;
  for (char c : raw) {
    if (c == ',' || c == '"' || c == '\n' || c == '\r' || c == ';') {
      need_quote = true;
      break;
    }
  }
  if (!need_quote) return raw;
  std::string out = "\"";
  for (char c : raw) {
    if (c == '"') out += "\"\"";
    else out.push_back(c);
  }
  out.push_back('"');
  return out;
}

std::string FormatUtcTime(int64_t ts) {
  if (ts <= 0) return "";
  std::time_t tt = static_cast<std::time_t>(ts);
  std::tm tm_val{};
#ifdef _WIN32
  gmtime_s(&tm_val, &tt);
#else
  gmtime_r(&tt, &tm_val);
#endif
  char buf[32]{};
  std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_val);
  return std::string(buf);
}

std::string FormatDurationHms(int64_t secs) {
  if (secs < 0) secs = 0;
  const int64_t h = secs / 3600;
  const int64_t m = (secs % 3600) / 60;
  const int64_t s = secs % 60;
  std::ostringstream oss;
  oss << std::setw(2) << std::setfill('0') << h << ":"
      << std::setw(2) << std::setfill('0') << m << ":"
      << std::setw(2) << std::setfill('0') << s;
  return oss.str();
}

uint32_t ComputeTotpStep(const std::vector<unsigned char>& key, int64_t step) {
  unsigned char msg[8]{};
  uint64_t ctr = static_cast<uint64_t>(step);
  for (int i = 7; i >= 0; --i) {
    msg[i] = static_cast<unsigned char>(ctr & 0xFF);
    ctr >>= 8;
  }
  unsigned char digest[EVP_MAX_MD_SIZE]{};
  unsigned int digest_len = 0;
  if (!HMAC(EVP_sha1(), key.data(), static_cast<int>(key.size()), msg,
            sizeof(msg), digest, &digest_len) ||
      digest_len < 20) {
    return 0xFFFFFFFFu;
  }
  const int offset = digest[digest_len - 1] & 0x0F;
  const uint32_t bin =
      ((static_cast<uint32_t>(digest[offset]) & 0x7Fu) << 24) |
      ((static_cast<uint32_t>(digest[offset + 1]) & 0xFFu) << 16) |
      ((static_cast<uint32_t>(digest[offset + 2]) & 0xFFu) << 8) |
      (static_cast<uint32_t>(digest[offset + 3]) & 0xFFu);
  return bin % 1000000u;
}

}  // namespace

std::string AccountStore::NormalizeRole(const std::string& raw) {
  std::string r = Trim(raw);
  std::transform(r.begin(), r.end(), r.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });
  if (r == "super_admin" || r == "company_admin" || r == "technician" ||
      r == "viewer") {
    return r;
  }
  return "technician";
}

bool AccountStore::VerifyTotpCode(const std::string& base32_secret,
                                  const std::string& raw_code,
                                  int64_t now_seconds) {
  std::string digits;
  for (unsigned char ch : raw_code) {
    if (std::isdigit(ch)) digits.push_back(static_cast<char>(ch));
  }
  if (digits.size() != 6) return false;
  uint32_t target = 0;
  try {
    target = static_cast<uint32_t>(std::stoul(digits));
  } catch (...) {
    return false;
  }
  std::vector<unsigned char> key;
  if (!Base32Decode(base32_secret, &key) || key.size() < 10) return false;
  const int64_t ts = now_seconds > 0 ? now_seconds : NowSeconds();
  const int64_t step = ts / 30;
  for (int64_t delta = -1; delta <= 1; ++delta) {
    if (ComputeTotpStep(key, step + delta) == target) return true;
  }
  return false;
}

std::optional<TotpSetupInfo> AccountStore::GenerateTotpSetup(
    int64_t user_id, std::string* error) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::string username;
  {
    StmtGuard g;
    if (sqlite3_prepare_v2(db_, "SELECT username FROM users WHERE id = ?;", -1,
                           &g.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return std::nullopt;
    }
    sqlite3_bind_int64(g.stmt, 1, user_id);
    if (sqlite3_step(g.stmt) != SQLITE_ROW) {
      if (error) *error = "not_found";
      return std::nullopt;
    }
    username = ColumnText(g.stmt, 0);
  }
  unsigned char raw[20]{};
  if (RAND_bytes(raw, sizeof(raw)) != 1) {
    if (error) *error = "random_failed";
    return std::nullopt;
  }
  const std::string secret = Base32Encode(raw, sizeof(raw));
  const std::string issuer = "Torobyte Remoto";
  TotpSetupInfo info;
  info.secret = secret;
  info.issuer = issuer;
  info.account_name = username;
  info.otpauth_uri = "otpauth://totp/" + UrlEncode(issuer + ":" + username) +
                     "?secret=" + secret + "&issuer=" + UrlEncode(issuer) +
                     "&algorithm=SHA1&digits=6&period=30";
  return info;
}

bool AccountStore::EnableTotp(int64_t user_id, const std::string& raw_secret,
                              const std::string& code, std::string* error) {
  const std::string secret = Trim(raw_secret);
  if (secret.size() < 16 || !VerifyTotpCode(secret, code)) {
    if (error) *error = "invalid_2fa_code";
    return false;
  }
  const std::string enc = EncryptSecret(secret);
  if (enc.empty()) {
    if (error) *error = "encrypt_failed";
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE users SET totp_secret_enc = ?, totp_enabled = 1, updated_at = ? "
          "WHERE id = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_text(g.stmt, 1, enc.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 2, NowSeconds());
  sqlite3_bind_int64(g.stmt, 3, user_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE || sqlite3_changes(db_) == 0) {
    if (error) *error = "not_found";
    return false;
  }
  return true;
}

bool AccountStore::DisableTotp(int64_t user_id, const std::string& password,
                               const std::string& code, std::string* error) {
  std::optional<DevicePasswordRecord> existing;
  std::string secret_enc;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    StmtGuard g;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT password_salt, password_hash, totp_secret_enc FROM users WHERE id = ?;",
            -1, &g.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(g.stmt, 1, user_id);
      if (sqlite3_step(g.stmt) == SQLITE_ROW) {
        DevicePasswordRecord r;
        r.salt = ColumnText(g.stmt, 0);
        r.hash = ColumnText(g.stmt, 1);
        secret_enc = ColumnText(g.stmt, 2);
        existing = std::move(r);
      }
    }
  }
  if (!existing) {
    if (error) *error = "not_found";
    return false;
  }
  const bool pw_ok = !password.empty() && DevicePassword::Verify(existing, password);
  const std::string secret = DecryptSecret(secret_enc);
  const bool code_ok = !code.empty() && !secret.empty() && VerifyTotpCode(secret, code);
  if (!pw_ok && !code_ok) {
    if (error) *error = "invalid_credentials";
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE users SET totp_secret_enc = '', totp_enabled = 0, updated_at = ? "
          "WHERE id = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int64(g.stmt, 1, NowSeconds());
  sqlite3_bind_int64(g.stmt, 2, user_id);
  return sqlite3_step(g.stmt) == SQLITE_DONE;
}

bool AccountStore::VerifyTurnstileToken(const std::string& secret_key,
                                        const std::string& token,
                                        const std::string& remote_ip) {
  if (secret_key.empty() || token.empty()) return false;
  auto shell_safe = [](const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
      if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == ':') {
        out.push_back(static_cast<char>(c));
      }
    }
    return out;
  };
  const std::string sec = shell_safe(secret_key);
  const std::string tok = shell_safe(token);
  const std::string ip = shell_safe(remote_ip);
  if (sec.empty() || tok.empty()) return false;
  std::string cmd =
      "curl -sS --max-time 6 -X POST https://challenges.cloudflare.com/turnstile/v0/siteverify "
      "-d \"secret=" + sec + "&response=" + tok +
      (ip.empty() ? "" : ("&remoteip=" + ip)) + "\" 2>/dev/null";
  FILE* pf = popen(cmd.c_str(), "r");
  if (!pf) return false;
  std::string resp;
  char buf[512];
  while (fgets(buf, sizeof(buf), pf)) resp += buf;
  pclose(pf);
  auto j = nlohmann::json::parse(resp, nullptr, false);
  return j.is_object() && j.value("success", false);
}

std::optional<TotpSetupInfo> AccountStore::GenerateAdminTotpSetup(
    std::string* error) {
  unsigned char raw[20]{};
  if (RAND_bytes(raw, sizeof(raw)) != 1) {
    if (error) *error = "random_failed";
    return std::nullopt;
  }
  const std::string secret = Base32Encode(raw, sizeof(raw));
  const std::string issuer = "Torobyte Admin";
  TotpSetupInfo info;
  info.secret = secret;
  info.issuer = issuer;
  info.account_name = "admin";
  info.otpauth_uri = "otpauth://totp/" + UrlEncode(issuer + ":admin") +
                     "?secret=" + secret + "&issuer=" + UrlEncode(issuer) +
                     "&algorithm=SHA1&digits=6&period=30";
  return info;
}

bool AccountStore::EnableAdminTotp(const std::string& raw_secret,
                                   const std::string& code,
                                   std::string* error) {
  const std::string secret = Trim(raw_secret);
  if (secret.size() < 16 || !VerifyTotpCode(secret, code)) {
    if (error) *error = "invalid_2fa_code";
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO branding_settings(id, admin_totp_enabled, admin_totp_secret, updated_at) "
          "VALUES(1, 1, ?, ?) "
          "ON CONFLICT(id) DO UPDATE SET admin_totp_enabled = 1, admin_totp_secret = excluded.admin_totp_secret, updated_at = excluded.updated_at;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_text(g.stmt, 1, secret.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 2, NowSeconds());
  return sqlite3_step(g.stmt) == SQLITE_DONE;
}

bool AccountStore::DisableAdminTotp(const std::string& code,
                                    std::string* error) {
  if (!VerifyAdminTotp(code)) {
    if (error) *error = "invalid_2fa_code";
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE branding_settings SET admin_totp_enabled = 0, admin_totp_secret = '', updated_at = ? WHERE id = 1;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int64(g.stmt, 1, NowSeconds());
  return sqlite3_step(g.stmt) == SQLITE_DONE;
}

bool AccountStore::IsAdminTotpEnabled() const {
  const auto b = GetBrandingConfig();
  return b.admin_totp_enabled && !b.admin_totp_secret.empty();
}

bool AccountStore::VerifyAdminTotp(const std::string& code) const {
  const auto b = GetBrandingConfig();
  if (!b.admin_totp_enabled || b.admin_totp_secret.empty()) return true;
  return VerifyTotpCode(b.admin_totp_secret, code);
}

bool AccountStore::ResetTotpAdmin(int64_t user_id, std::string* error) {
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE users SET totp_secret_enc = '', totp_enabled = 0, updated_at = ? "
          "WHERE id = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int64(g.stmt, 1, NowSeconds());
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

bool AccountStore::SetDeviceCritical(int64_t user_id, int64_t device_row_id,
                                     bool is_critical,
                                     int alert_offline_minutes,
                                     std::string* error) {
  const int mins = std::clamp(alert_offline_minutes, 1, 1440);
  std::lock_guard<std::mutex> lock(mutex_);
  int64_t folder_id = 0;
  {
    StmtGuard g;
    if (sqlite3_prepare_v2(db_, "SELECT folder_id FROM saved_devices WHERE id = ?;",
                           -1, &g.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_int64(g.stmt, 1, device_row_id);
    if (sqlite3_step(g.stmt) != SQLITE_ROW) {
      if (error) *error = "not_found";
      return false;
    }
    folder_id = sqlite3_column_int64(g.stmt, 0);
  }
  if (!CanEditFolderLocked(user_id, folder_id)) {
    if (error) *error = "forbidden";
    return false;
  }
  StmtGuard upd;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE saved_devices SET is_critical = ?, alert_offline_minutes = ?, "
          "last_alert_state = CASE WHEN ? = 0 THEN 'ok' ELSE last_alert_state END, "
          "updated_at = ? WHERE id = ?;",
          -1, &upd.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int(upd.stmt, 1, is_critical ? 1 : 0);
  sqlite3_bind_int(upd.stmt, 2, mins);
  sqlite3_bind_int(upd.stmt, 3, is_critical ? 1 : 0);
  sqlite3_bind_int64(upd.stmt, 4, NowSeconds());
  sqlite3_bind_int64(upd.stmt, 5, device_row_id);
  if (sqlite3_step(upd.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return true;
}

bool AccountStore::UserHasAccessToDevice(int64_t user_id,
                                         const std::string& raw_device_id,
                                         bool require_edit,
                                         std::string* folder_name_out,
                                         std::string* device_name_out) const {
  const std::string dev_id = NormalizeDeviceId(raw_device_id);
  if (dev_id.size() != 9) return false;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  const char* sql = require_edit
      ? R"SQL(
          SELECT f.name, d.name
          FROM saved_devices d
          JOIN folders f ON f.id = d.folder_id
          LEFT JOIN folder_shares fs ON fs.folder_id = f.id AND fs.shared_with_user_id = ?
          WHERE d.device_id = ? AND (f.owner_user_id = ? OR fs.permission = 'edit')
          LIMIT 1;
        )SQL"
      : R"SQL(
          SELECT f.name, d.name
          FROM saved_devices d
          JOIN folders f ON f.id = d.folder_id
          LEFT JOIN folder_shares fs ON fs.folder_id = f.id AND fs.shared_with_user_id = ?
          WHERE d.device_id = ? AND (f.owner_user_id = ? OR fs.shared_with_user_id IS NOT NULL)
          LIMIT 1;
        )SQL";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return false;
  }
  sqlite3_bind_int64(g.stmt, 1, user_id);
  sqlite3_bind_text(g.stmt, 2, dev_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 3, user_id);
  if (sqlite3_step(g.stmt) != SQLITE_ROW) return false;
  if (folder_name_out) *folder_name_out = ColumnText(g.stmt, 0);
  if (device_name_out) *device_name_out = ColumnText(g.stmt, 1);
  return true;
}

std::optional<SessionReportRecord> AccountStore::StartSessionReport(
    const AccountUser& user, const std::string& raw_device_id,
    const std::string& raw_device_name, const std::string& raw_folder_name,
    const std::string& raw_source, bool view_only,
    const std::string& requested_uid, std::string* error) {
  const std::string dev_id = NormalizeDeviceId(raw_device_id);
  if (dev_id.size() != 9) {
    if (error) *error = "invalid_device_id";
    return std::nullopt;
  }
  std::string uid = Trim(requested_uid);
  if (uid.size() < 8 || uid.size() > 80) {
    uid = "sr_" + RandomHex(12);
  }
  std::string source = Trim(raw_source);
  if (source != "web" && source != "mobile" && source != "desktop") {
    source = "desktop";
  }

  std::string folder_name = Trim(raw_folder_name);
  std::string device_name = Trim(raw_device_name);
  if (folder_name.empty() || device_name.empty()) {
    std::string f_lookup, d_lookup;
    if (UserHasAccessToDevice(user.id, dev_id, false, &f_lookup, &d_lookup)) {
      if (folder_name.empty()) folder_name = f_lookup;
      if (device_name.empty()) device_name = d_lookup;
    }
  }
  if (device_name.empty()) device_name = dev_id;
  if (folder_name.empty()) folder_name = "Conexión directa";

  const int64_t now = NowSeconds();
  const std::string company = user.company_name.empty() ? folder_name : user.company_name;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT OR IGNORE INTO session_reports("
          "session_uid, user_id, username, display_name, company_name, folder_name, "
          "device_id, device_name, source, view_only, started_at, ended_at, "
          "duration_seconds, notes, status) "
          "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 0, 0, '', 'active');",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_text(g.stmt, 1, uid.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 2, user.id);
  sqlite3_bind_text(g.stmt, 3, user.username.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, user.display_name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 5, company.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 6, folder_name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 7, dev_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 8, device_name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 9, source.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 10, view_only ? 1 : 0);
  sqlite3_bind_int64(g.stmt, 11, now);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return std::nullopt;
  }

  SessionReportRecord rec;
  rec.id = sqlite3_last_insert_rowid(db_);
  rec.session_uid = uid;
  rec.user_id = user.id;
  rec.username = user.username;
  rec.display_name = user.display_name;
  rec.company_name = company;
  rec.folder_name = folder_name;
  rec.device_id = dev_id;
  rec.device_name = device_name;
  rec.source = source;
  rec.view_only = view_only;
  rec.started_at = now;
  rec.status = "active";
  return rec;
}

bool AccountStore::EndSessionReport(const std::string& session_uid,
                                    int64_t user_id,
                                    int64_t duration_seconds,
                                    const std::string& raw_notes,
                                    std::string* error) {
  const std::string uid = Trim(session_uid);
  if (uid.empty()) {
    if (error) *error = "invalid_session_uid";
    return false;
  }
  const int64_t now = NowSeconds();
  const std::string notes = Trim(raw_notes).substr(0, 1000);
  std::lock_guard<std::mutex> lock(mutex_);
  int64_t started_at = 0;
  int64_t owner_uid = 0;
  {
    StmtGuard q;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT user_id, started_at FROM session_reports WHERE session_uid = ?;",
            -1, &q.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_text(q.stmt, 1, uid.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(q.stmt) != SQLITE_ROW) {
      if (error) *error = "not_found";
      return false;
    }
    owner_uid = sqlite3_column_int64(q.stmt, 0);
    started_at = sqlite3_column_int64(q.stmt, 1);
  }
  if (user_id > 0 && owner_uid > 0 && owner_uid != user_id) {
    if (error) *error = "forbidden";
    return false;
  }
  int64_t dur = duration_seconds;
  if (dur <= 0 && started_at > 0 && now >= started_at) {
    dur = now - started_at;
  }
  if (dur < 0) dur = 0;

  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE session_reports SET ended_at = ?, duration_seconds = ?, "
          "notes = CASE WHEN ? != '' THEN ? ELSE notes END, status = 'completed' "
          "WHERE session_uid = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int64(g.stmt, 1, now);
  sqlite3_bind_int64(g.stmt, 2, dur);
  sqlite3_bind_text(g.stmt, 3, notes.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, notes.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 5, uid.c_str(), -1, SQLITE_TRANSIENT);
  return sqlite3_step(g.stmt) == SQLITE_DONE;
}

bool AccountStore::UpdateSessionReportNotes(int64_t report_id,
                                            int64_t actor_user_id,
                                            bool is_admin_override,
                                            const std::string& raw_notes,
                                            std::string* error) {
  const std::string notes = Trim(raw_notes).substr(0, 1000);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!is_admin_override) {
    StmtGuard q;
    if (sqlite3_prepare_v2(db_, "SELECT user_id FROM session_reports WHERE id = ?;",
                           -1, &q.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_int64(q.stmt, 1, report_id);
    if (sqlite3_step(q.stmt) != SQLITE_ROW) {
      if (error) *error = "not_found";
      return false;
    }
    if (sqlite3_column_int64(q.stmt, 0) != actor_user_id) {
      if (error) *error = "forbidden";
      return false;
    }
  }
  StmtGuard g;
  if (sqlite3_prepare_v2(db_, "UPDATE session_reports SET notes = ? WHERE id = ?;",
                         -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_text(g.stmt, 1, notes.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 2, report_id);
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

std::vector<SessionReportRecord> AccountStore::ListSessionReports(
    const SessionReportFilter& f) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<SessionReportRecord> rows;
  std::string sql =
      "SELECT id, session_uid, user_id, username, display_name, company_name, "
      "folder_name, device_id, device_name, source, view_only, started_at, "
      "ended_at, duration_seconds, notes, status, csat_rating, csat_comment, csat_at "
      "FROM session_reports WHERE 1=1";
  if (f.from_ts > 0) sql += " AND started_at >= ?";
  if (f.to_ts > 0) sql += " AND started_at <= ?";
  if (!f.company_name.empty()) sql += " AND (LOWER(company_name) LIKE LOWER(?) OR LOWER(folder_name) LIKE LOWER(?))";
  if (!f.username.empty()) sql += " AND LOWER(username) = LOWER(?)";
  if (!f.device_id.empty()) sql += " AND device_id = ?";
  if (f.restrict_user_id > 0) sql += " AND user_id = ?";
  if (!f.restrict_company_name.empty()) sql += " AND LOWER(company_name) = LOWER(?)";
  sql += " ORDER BY started_at DESC, id DESC LIMIT ?;";

  StmtGuard g;
  if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &g.stmt, nullptr) != SQLITE_OK) {
    return rows;
  }
  int idx = 1;
  if (f.from_ts > 0) sqlite3_bind_int64(g.stmt, idx++, f.from_ts);
  if (f.to_ts > 0) sqlite3_bind_int64(g.stmt, idx++, f.to_ts);
  std::string comp_like;
  if (!f.company_name.empty()) {
    comp_like = "%" + Trim(f.company_name) + "%";
    sqlite3_bind_text(g.stmt, idx++, comp_like.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, idx++, comp_like.c_str(), -1, SQLITE_TRANSIENT);
  }
  if (!f.username.empty()) {
    sqlite3_bind_text(g.stmt, idx++, f.username.c_str(), -1, SQLITE_TRANSIENT);
  }
  const std::string dev_norm = NormalizeDeviceId(f.device_id);
  if (!f.device_id.empty()) {
    sqlite3_bind_text(g.stmt, idx++, dev_norm.c_str(), -1, SQLITE_TRANSIENT);
  }
  if (f.restrict_user_id > 0) sqlite3_bind_int64(g.stmt, idx++, f.restrict_user_id);
  if (!f.restrict_company_name.empty()) {
    sqlite3_bind_text(g.stmt, idx++, f.restrict_company_name.c_str(), -1,
                      SQLITE_TRANSIENT);
  }
  sqlite3_bind_int(g.stmt, idx++, std::clamp(f.limit, 1, 2000));

  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    SessionReportRecord r;
    r.id = sqlite3_column_int64(g.stmt, 0);
    r.session_uid = ColumnText(g.stmt, 1);
    r.user_id = sqlite3_column_int64(g.stmt, 2);
    r.username = ColumnText(g.stmt, 3);
    r.display_name = ColumnText(g.stmt, 4);
    r.company_name = ColumnText(g.stmt, 5);
    r.folder_name = ColumnText(g.stmt, 6);
    r.device_id = ColumnText(g.stmt, 7);
    r.device_name = ColumnText(g.stmt, 8);
    r.source = ColumnText(g.stmt, 9);
    r.view_only = sqlite3_column_int(g.stmt, 10) != 0;
    r.started_at = sqlite3_column_int64(g.stmt, 11);
    r.ended_at = sqlite3_column_int64(g.stmt, 12);
    r.duration_seconds = sqlite3_column_int64(g.stmt, 13);
    r.notes = ColumnText(g.stmt, 14);
    r.status = ColumnText(g.stmt, 15);
    r.csat_rating = sqlite3_column_int(g.stmt, 16);
    r.csat_comment = ColumnText(g.stmt, 17);
    r.csat_at = sqlite3_column_int64(g.stmt, 18);
    rows.push_back(std::move(r));
  }
  return rows;
}

std::string AccountStore::BuildSessionReportsCsv(
    const std::vector<SessionReportRecord>& rows) {
  std::ostringstream out;
  // UTF-8 BOM for clean Excel compatibility in Spanish
  out << "\xEF\xBB\xBF";
  out << "ID,Inicio (UTC),Fin (UTC),Duracion (HH:MM:SS),Duracion (min),Tecnico,Usuario,Empresa,Carpeta,Equipo,ID Equipo,Origen,Modo,Estado,Notas de cierre,Calificacion CSAT,Comentario CSAT\r\n";
  for (const auto& r : rows) {
    const double mins = static_cast<double>(r.duration_seconds) / 60.0;
    std::ostringstream mins_s;
    mins_s << std::fixed << std::setprecision(1) << mins;
    out << r.id << ","
        << CsvEscape(FormatUtcTime(r.started_at)) << ","
        << CsvEscape(FormatUtcTime(r.ended_at)) << ","
        << CsvEscape(FormatDurationHms(r.duration_seconds)) << ","
        << mins_s.str() << ","
        << CsvEscape(r.display_name.empty() ? r.username : r.display_name) << ","
        << CsvEscape(r.username) << ","
        << CsvEscape(r.company_name) << ","
        << CsvEscape(r.folder_name) << ","
        << CsvEscape(r.device_name) << ","
        << CsvEscape(r.device_id) << ","
        << CsvEscape(r.source) << ","
        << (r.view_only ? "Solo ver" : "Control total") << ","
        << (r.status == "completed" ? "Finalizada" : "Activa") << ","
        << CsvEscape(r.notes) << ","
        << (r.csat_rating > 0 ? std::to_string(r.csat_rating) + "/5" : "") << ","
        << CsvEscape(r.csat_comment) << "\r\n";
  }
  return out.str();
}

bool AccountStore::UpsertDeviceTelemetry(const DeviceTelemetryRecord& raw,
                                         std::string* error) {
  const std::string dev_id = NormalizeDeviceId(raw.device_id);
  if (dev_id.size() != 9) {
    if (error) *error = "invalid_device_id";
    return false;
  }
  const int64_t now = NowSeconds();
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO device_telemetry("
          "device_id, hostname, os_name, os_version, app_version, cpu_percent, "
          "ram_used_mb, ram_total_mb, disk_used_gb, disk_total_gb, uptime_seconds, "
          "logged_user, ip_local, mac_address, subnet_broadcast, updated_at) "
          "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
          "ON CONFLICT(device_id) DO UPDATE SET "
          "hostname=excluded.hostname, os_name=excluded.os_name, "
          "os_version=excluded.os_version, app_version=excluded.app_version, "
          "cpu_percent=excluded.cpu_percent, ram_used_mb=excluded.ram_used_mb, "
          "ram_total_mb=excluded.ram_total_mb, disk_used_gb=excluded.disk_used_gb, "
          "disk_total_gb=excluded.disk_total_gb, uptime_seconds=excluded.uptime_seconds, "
          "logged_user=excluded.logged_user, ip_local=excluded.ip_local, "
          "mac_address=CASE WHEN excluded.mac_address != '' THEN excluded.mac_address ELSE device_telemetry.mac_address END, "
          "subnet_broadcast=CASE WHEN excluded.subnet_broadcast != '' THEN excluded.subnet_broadcast ELSE device_telemetry.subnet_broadcast END, "
          "updated_at=excluded.updated_at;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_text(g.stmt, 1, dev_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 2, raw.hostname.substr(0, 120).c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 3, raw.os_name.substr(0, 64).c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, raw.os_version.substr(0, 64).c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 5, raw.app_version.substr(0, 32).c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_double(g.stmt, 6, std::clamp(raw.cpu_percent, 0.0, 100.0));
  sqlite3_bind_int64(g.stmt, 7, std::max<int64_t>(0, raw.ram_used_mb));
  sqlite3_bind_int64(g.stmt, 8, std::max<int64_t>(0, raw.ram_total_mb));
  sqlite3_bind_double(g.stmt, 9, std::max(0.0, raw.disk_used_gb));
  sqlite3_bind_double(g.stmt, 10, std::max(0.0, raw.disk_total_gb));
  sqlite3_bind_int64(g.stmt, 11, std::max<int64_t>(0, raw.uptime_seconds));
  sqlite3_bind_text(g.stmt, 12, raw.logged_user.substr(0, 80).c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 13, raw.ip_local.substr(0, 64).c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 14, raw.mac_address.substr(0, 32).c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 15, raw.subnet_broadcast.substr(0, 64).c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 16, now);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return true;
}

std::optional<DeviceTelemetryRecord> AccountStore::GetDeviceTelemetry(
    const std::string& raw_device_id) const {
  const std::string dev_id = NormalizeDeviceId(raw_device_id);
  if (dev_id.size() != 9) return std::nullopt;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT device_id, hostname, os_name, os_version, app_version, cpu_percent, "
          "ram_used_mb, ram_total_mb, disk_used_gb, disk_total_gb, uptime_seconds, "
          "logged_user, ip_local, mac_address, subnet_broadcast, updated_at "
          "FROM device_telemetry WHERE device_id = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::nullopt;
  }
  sqlite3_bind_text(g.stmt, 1, dev_id.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(g.stmt) != SQLITE_ROW) return std::nullopt;
  DeviceTelemetryRecord r;
  r.device_id = ColumnText(g.stmt, 0);
  r.hostname = ColumnText(g.stmt, 1);
  r.os_name = ColumnText(g.stmt, 2);
  r.os_version = ColumnText(g.stmt, 3);
  r.app_version = ColumnText(g.stmt, 4);
  r.cpu_percent = sqlite3_column_double(g.stmt, 5);
  r.ram_used_mb = sqlite3_column_int64(g.stmt, 6);
  r.ram_total_mb = sqlite3_column_int64(g.stmt, 7);
  r.disk_used_gb = sqlite3_column_double(g.stmt, 8);
  r.disk_total_gb = sqlite3_column_double(g.stmt, 9);
  r.uptime_seconds = sqlite3_column_int64(g.stmt, 10);
  r.logged_user = ColumnText(g.stmt, 11);
  r.ip_local = ColumnText(g.stmt, 12);
  r.mac_address = ColumnText(g.stmt, 13);
  r.subnet_broadcast = ColumnText(g.stmt, 14);
  r.updated_at = sqlite3_column_int64(g.stmt, 15);
  return r;
}

std::map<std::string, DeviceTelemetryRecord> AccountStore::GetAllTelemetryMap() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::map<std::string, DeviceTelemetryRecord> out;
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT device_id, hostname, os_name, os_version, app_version, cpu_percent, "
          "ram_used_mb, ram_total_mb, disk_used_gb, disk_total_gb, uptime_seconds, "
          "logged_user, ip_local, mac_address, subnet_broadcast, updated_at FROM device_telemetry;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return out;
  }
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    DeviceTelemetryRecord r;
    r.device_id = ColumnText(g.stmt, 0);
    r.hostname = ColumnText(g.stmt, 1);
    r.os_name = ColumnText(g.stmt, 2);
    r.os_version = ColumnText(g.stmt, 3);
    r.app_version = ColumnText(g.stmt, 4);
    r.cpu_percent = sqlite3_column_double(g.stmt, 5);
    r.ram_used_mb = sqlite3_column_int64(g.stmt, 6);
    r.ram_total_mb = sqlite3_column_int64(g.stmt, 7);
    r.disk_used_gb = sqlite3_column_double(g.stmt, 8);
    r.disk_total_gb = sqlite3_column_double(g.stmt, 9);
    r.uptime_seconds = sqlite3_column_int64(g.stmt, 10);
    r.logged_user = ColumnText(g.stmt, 11);
    r.ip_local = ColumnText(g.stmt, 12);
    r.mac_address = ColumnText(g.stmt, 13);
    r.subnet_broadcast = ColumnText(g.stmt, 14);
    r.updated_at = sqlite3_column_int64(g.stmt, 15);
    out[r.device_id] = std::move(r);
  }
  return out;
}

std::optional<RemoteCommandRecord> AccountStore::CreateRemoteCommand(
    const std::string& raw_device_id, const std::string& requested_by,
    const std::string& raw_cmd_type, const std::string& raw_arg,
    std::string* error) {
  const std::string dev_id = NormalizeDeviceId(raw_device_id);
  if (dev_id.size() != 9) {
    if (error) *error = "invalid_device_id";
    return std::nullopt;
  }
  const std::string cmd_type = Trim(raw_cmd_type);
  static const std::array<const char*, 25> kAllowed = {
      "remote_update", "diag_ping", "diag_net", "diag_sysinfo",
      "diag_processes", "diag_disk", "diag_services",
      "maint_full", "maint_clean", "maint_optimize",
      "shell", "cmd", "terminal", "powershell", "bash", "script",
      "wake_on_lan", "fs_list", "fs_download", "fs_upload", "fs_upload_chunk",
      "fs_mkdir", "fs_delete", "fs_rename", "open_call"};
  if (std::find(kAllowed.begin(), kAllowed.end(), cmd_type) == kAllowed.end()) {
    if (error) *error = "invalid_command_type";
    return std::nullopt;
  }
  const size_t max_arg =
      (cmd_type == "fs_upload" || cmd_type == "fs_upload_chunk") ? (18 * 1024 * 1024) : 24576;
  const std::string arg = (cmd_type == "fs_upload" || cmd_type == "fs_upload_chunk")
                              ? raw_arg.substr(0, max_arg)
                              : Trim(raw_arg).substr(0, max_arg);
  const int64_t now = NowSeconds();
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO remote_commands(device_id, requested_by, command_type, "
          "command_arg, status, output, exit_code, created_at, updated_at) "
          "VALUES(?, ?, ?, ?, 'pending', '', 0, ?, ?);",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_text(g.stmt, 1, dev_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 2, requested_by.substr(0, 80).c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 3, cmd_type.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, arg.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 5, now);
  sqlite3_bind_int64(g.stmt, 6, now);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  RemoteCommandRecord rec;
  rec.id = sqlite3_last_insert_rowid(db_);
  rec.device_id = dev_id;
  rec.requested_by = requested_by;
  rec.command_type = cmd_type;
  rec.command_arg = arg;
  rec.status = "pending";
  rec.created_at = now;
  rec.updated_at = now;
  return rec;
}

std::vector<RemoteCommandRecord> AccountStore::ClaimPendingCommandsForDevice(
    const std::string& raw_device_id) {
  const std::string dev_id = NormalizeDeviceId(raw_device_id);
  std::vector<RemoteCommandRecord> out;
  if (dev_id.size() != 9) return out;
  const int64_t now = NowSeconds();
  std::lock_guard<std::mutex> lock(mutex_);
  {
    StmtGuard g;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT id, device_id, requested_by, command_type, command_arg, "
            "created_at FROM remote_commands "
            "WHERE device_id = ? AND status = 'pending' AND created_at > ? "
            "ORDER BY id ASC LIMIT 5;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
      return out;
    }
    sqlite3_bind_text(g.stmt, 1, dev_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(g.stmt, 2, now - 900);  // ignore stale commands > 15m old
    while (sqlite3_step(g.stmt) == SQLITE_ROW) {
      RemoteCommandRecord r;
      r.id = sqlite3_column_int64(g.stmt, 0);
      r.device_id = ColumnText(g.stmt, 1);
      r.requested_by = ColumnText(g.stmt, 2);
      r.command_type = ColumnText(g.stmt, 3);
      r.command_arg = ColumnText(g.stmt, 4);
      r.status = "running";
      r.created_at = sqlite3_column_int64(g.stmt, 5);
      r.updated_at = now;
      out.push_back(std::move(r));
    }
  }
  for (const auto& r : out) {
    StmtGuard upd;
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE remote_commands SET status = 'running', updated_at = ? WHERE id = ?;",
            -1, &upd.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(upd.stmt, 1, now);
      sqlite3_bind_int64(upd.stmt, 2, r.id);
      sqlite3_step(upd.stmt);
    }
  }
  return out;
}

bool AccountStore::CompleteRemoteCommand(int64_t command_id,
                                         const std::string& raw_device_id,
                                         const std::string& raw_status,
                                         const std::string& output,
                                         int exit_code, std::string* error) {
  const std::string dev_id = NormalizeDeviceId(raw_device_id);
  const std::string st = (raw_status == "failed") ? "failed" : "completed";
  const std::string clipped = output.substr(0, 18 * 1024 * 1024);
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE remote_commands SET status = ?, output = ?, exit_code = ?, "
          "updated_at = ? WHERE id = ? AND device_id = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_text(g.stmt, 1, st.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 2, clipped.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 3, exit_code);
  sqlite3_bind_int64(g.stmt, 4, NowSeconds());
  sqlite3_bind_int64(g.stmt, 5, command_id);
  sqlite3_bind_text(g.stmt, 6, dev_id.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return sqlite3_changes(db_) > 0;
}

std::vector<RemoteCommandRecord> AccountStore::ListDeviceCommands(
    const std::string& raw_device_id, int limit) const {
  const std::string dev_id = NormalizeDeviceId(raw_device_id);
  std::vector<RemoteCommandRecord> out;
  if (dev_id.size() != 9) return out;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT id, device_id, requested_by, command_type, command_arg, "
          "status, output, exit_code, created_at, updated_at "
          "FROM remote_commands WHERE device_id = ? ORDER BY id DESC LIMIT ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return out;
  }
  sqlite3_bind_text(g.stmt, 1, dev_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 2, std::clamp(limit, 1, 100));
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    RemoteCommandRecord r;
    r.id = sqlite3_column_int64(g.stmt, 0);
    r.device_id = ColumnText(g.stmt, 1);
    r.requested_by = ColumnText(g.stmt, 2);
    r.command_type = ColumnText(g.stmt, 3);
    r.command_arg = ColumnText(g.stmt, 4);
    r.status = ColumnText(g.stmt, 5);
    r.output = ColumnText(g.stmt, 6);
    r.exit_code = sqlite3_column_int(g.stmt, 7);
    r.created_at = sqlite3_column_int64(g.stmt, 8);
    r.updated_at = sqlite3_column_int64(g.stmt, 9);
    out.push_back(std::move(r));
  }
  return out;
}

std::vector<CriticalDeviceWatch> AccountStore::ListCriticalDevices() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<CriticalDeviceWatch> out;
  StmtGuard g;
  const char* sql = R"SQL(
    SELECT d.id, d.device_id, d.name, f.name, u.username, u.company_name,
           d.alert_offline_minutes, d.last_alert_state, d.last_alert_at
    FROM saved_devices d
    JOIN folders f ON f.id = d.folder_id
    JOIN users u ON u.id = f.owner_user_id
    WHERE d.is_critical = 1 AND u.active = 1;
  )SQL";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return out;
  }
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    CriticalDeviceWatch w;
    w.device_row_id = sqlite3_column_int64(g.stmt, 0);
    w.device_id = ColumnText(g.stmt, 1);
    w.device_name = ColumnText(g.stmt, 2);
    w.folder_name = ColumnText(g.stmt, 3);
    w.owner_username = ColumnText(g.stmt, 4);
    w.company_name = ColumnText(g.stmt, 5);
    w.alert_offline_minutes = std::max(1, sqlite3_column_int(g.stmt, 6));
    w.last_alert_state = ColumnText(g.stmt, 7);
    if (w.last_alert_state.empty()) w.last_alert_state = "ok";
    w.last_alert_at = sqlite3_column_int64(g.stmt, 8);
    out.push_back(std::move(w));
  }
  return out;
}

void AccountStore::UpdateDeviceAlertState(int64_t device_row_id,
                                          const std::string& state,
                                          int64_t alerted_at) {
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE saved_devices SET last_alert_state = ?, last_alert_at = ? WHERE id = ?;",
          -1, &g.stmt, nullptr) == SQLITE_OK) {
    sqlite3_bind_text(g.stmt, 1, state.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(g.stmt, 2, alerted_at);
    sqlite3_bind_int64(g.stmt, 3, device_row_id);
    sqlite3_step(g.stmt);
  }
}

AlertConfig AccountStore::GetAlertConfig() const {
  std::lock_guard<std::mutex> lock(mutex_);
  AlertConfig cfg;
  StmtGuard g;
  const char* sql =
      "SELECT enabled, check_interval_seconds, webhook_url, "
      "telegram_bot_token_enc, telegram_chat_id, smtp_host, smtp_port, "
      "smtp_user, smtp_pass_enc, smtp_from, smtp_to, notify_recovery, updated_at "
      "FROM alert_config WHERE id = 1;";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return cfg;
  }
  if (sqlite3_step(g.stmt) == SQLITE_ROW) {
    cfg.enabled = sqlite3_column_int(g.stmt, 0) != 0;
    cfg.check_interval_seconds = std::clamp(sqlite3_column_int(g.stmt, 1), 15, 3600);
    cfg.webhook_url = ColumnText(g.stmt, 2);
    const std::string tg_enc = ColumnText(g.stmt, 3);
    cfg.has_telegram_token = !tg_enc.empty();
    cfg.telegram_bot_token = DecryptSecret(tg_enc);
    cfg.telegram_chat_id = ColumnText(g.stmt, 4);
    cfg.smtp_host = ColumnText(g.stmt, 5);
    cfg.smtp_port = sqlite3_column_int(g.stmt, 6);
    if (cfg.smtp_port <= 0) cfg.smtp_port = 465;
    cfg.smtp_user = ColumnText(g.stmt, 7);
    const std::string smtp_enc = ColumnText(g.stmt, 8);
    cfg.has_smtp_pass = !smtp_enc.empty();
    cfg.smtp_pass = DecryptSecret(smtp_enc);
    cfg.smtp_from = ColumnText(g.stmt, 9);
    cfg.smtp_to = ColumnText(g.stmt, 10);
    cfg.notify_recovery = sqlite3_column_int(g.stmt, 11) != 0;
    cfg.updated_at = sqlite3_column_int64(g.stmt, 12);
  }
  return cfg;
}

bool AccountStore::SaveAlertConfig(const AlertConfig& raw,
                                   bool keep_telegram_token,
                                   bool keep_smtp_pass, std::string* error) {
  auto clean_line = [](const std::string& s, size_t max_len) {
    std::string out = Trim(s).substr(0, max_len);
    out.erase(std::remove_if(out.begin(), out.end(), [](unsigned char c) {
      return c < 0x20 || c == 0x7F;
    }), out.end());
    return out;
  };
  const std::string webhook = clean_line(raw.webhook_url, 512);
  const std::string tg_chat = clean_line(raw.telegram_chat_id, 64);
  const std::string smtp_host = clean_line(raw.smtp_host, 200);
  const std::string smtp_user = clean_line(raw.smtp_user, 160);
  const std::string smtp_from = clean_line(raw.smtp_from, 160);
  const std::string smtp_to = clean_line(raw.smtp_to, 320);
  const int interval = std::clamp(raw.check_interval_seconds, 15, 3600);
  const int port = std::clamp(raw.smtp_port, 1, 65535);
  const int64_t now = NowSeconds();

  std::lock_guard<std::mutex> lock(mutex_);
  std::string tg_enc;
  std::string smtp_enc;
  if (keep_telegram_token || keep_smtp_pass) {
    StmtGuard q;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT telegram_bot_token_enc, smtp_pass_enc FROM alert_config WHERE id = 1;",
            -1, &q.stmt, nullptr) == SQLITE_OK &&
        sqlite3_step(q.stmt) == SQLITE_ROW) {
      if (keep_telegram_token) tg_enc = ColumnText(q.stmt, 0);
      if (keep_smtp_pass) smtp_enc = ColumnText(q.stmt, 1);
    }
  }
  if (!keep_telegram_token) {
    tg_enc = EncryptSecret(clean_line(raw.telegram_bot_token, 256));
  }
  if (!keep_smtp_pass) {
    smtp_enc = EncryptSecret(clean_line(raw.smtp_pass, 256));
  }

  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE alert_config SET enabled = ?, check_interval_seconds = ?, "
          "webhook_url = ?, telegram_bot_token_enc = ?, telegram_chat_id = ?, "
          "smtp_host = ?, smtp_port = ?, smtp_user = ?, smtp_pass_enc = ?, "
          "smtp_from = ?, smtp_to = ?, notify_recovery = ?, updated_at = ? "
          "WHERE id = 1;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int(g.stmt, 1, raw.enabled ? 1 : 0);
  sqlite3_bind_int(g.stmt, 2, interval);
  sqlite3_bind_text(g.stmt, 3, webhook.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, tg_enc.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 5, tg_chat.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 6, smtp_host.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 7, port);
  sqlite3_bind_text(g.stmt, 8, smtp_user.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 9, smtp_enc.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 10, smtp_from.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 11, smtp_to.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 12, raw.notify_recovery ? 1 : 0);
  sqlite3_bind_int64(g.stmt, 13, now);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return true;
}

void AccountStore::RecordAlertEvent(const std::string& device_id,
                                    const std::string& device_name,
                                    const std::string& company_name,
                                    const std::string& folder_name,
                                    const std::string& event_type,
                                    const std::string& message,
                                    const std::string& channel_status) {
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO alert_events(device_id, device_name, company_name, "
          "folder_name, event_type, message, channel_status, created_at) "
          "VALUES(?, ?, ?, ?, ?, ?, ?, ?);",
          -1, &g.stmt, nullptr) == SQLITE_OK) {
    sqlite3_bind_text(g.stmt, 1, device_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 2, device_name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 3, company_name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 4, folder_name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 5, event_type.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 6, message.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 7, channel_status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(g.stmt, 8, NowSeconds());
    sqlite3_step(g.stmt);
  }
}

std::vector<AlertEventRecord> AccountStore::ListAlertEvents(int limit) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<AlertEventRecord> out;
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT id, device_id, device_name, company_name, folder_name, "
          "event_type, message, channel_status, created_at "
          "FROM alert_events ORDER BY id DESC LIMIT ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return out;
  }
  sqlite3_bind_int(g.stmt, 1, std::clamp(limit, 1, 500));
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    AlertEventRecord e;
    e.id = sqlite3_column_int64(g.stmt, 0);
    e.device_id = ColumnText(g.stmt, 1);
    e.device_name = ColumnText(g.stmt, 2);
    e.company_name = ColumnText(g.stmt, 3);
    e.folder_name = ColumnText(g.stmt, 4);
    e.event_type = ColumnText(g.stmt, 5);
    e.message = ColumnText(g.stmt, 6);
    e.channel_status = ColumnText(g.stmt, 7);
    e.created_at = sqlite3_column_int64(g.stmt, 8);
    out.push_back(std::move(e));
  }
  return out;
}

std::vector<AlertEventRecord> AccountStore::ListAlertEventsForUser(
    int64_t user_id, int limit) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<AlertEventRecord> out;
  StmtGuard g;
  const char* sql = R"SQL(
    SELECT ae.id, ae.device_id, ae.device_name, ae.company_name, ae.folder_name,
           ae.event_type, ae.message, ae.channel_status, ae.created_at
    FROM alert_events ae
    WHERE ae.device_id IN (
      SELECT d.device_id
      FROM saved_devices d
      JOIN folders f ON f.id = d.folder_id
      LEFT JOIN folder_shares fs ON fs.folder_id = f.id AND fs.shared_with_user_id = ?
      WHERE f.owner_user_id = ? OR fs.shared_with_user_id IS NOT NULL
    )
    ORDER BY ae.id DESC LIMIT ?;
  )SQL";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return out;
  }
  sqlite3_bind_int64(g.stmt, 1, user_id);
  sqlite3_bind_int64(g.stmt, 2, user_id);
  sqlite3_bind_int(g.stmt, 3, std::clamp(limit, 1, 200));
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    AlertEventRecord e;
    e.id = sqlite3_column_int64(g.stmt, 0);
    e.device_id = ColumnText(g.stmt, 1);
    e.device_name = ColumnText(g.stmt, 2);
    e.company_name = ColumnText(g.stmt, 3);
    e.folder_name = ColumnText(g.stmt, 4);
    e.event_type = ColumnText(g.stmt, 5);
    e.message = ColumnText(g.stmt, 6);
    e.channel_status = ColumnText(g.stmt, 7);
    e.created_at = sqlite3_column_int64(g.stmt, 8);
    out.push_back(std::move(e));
  }
  return out;
}
