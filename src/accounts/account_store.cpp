#include "account_store.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <openssl/evp.h>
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

constexpr int64_t kSessionTtlSeconds = 30LL * 24 * 3600;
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
              WHERE f.owner_user_id = u.id) AS device_count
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
    result.push_back(std::move(u));
  }
  return result;
}

std::optional<AccountUser> AccountStore::CreateAccount(
    const std::string& raw_username, const std::string& raw_display_name,
    const std::string& password, std::string* error) {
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

  std::lock_guard<std::mutex> lock(mutex_);
  const int64_t now = NowSeconds();
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO users(username, display_name, password_salt, password_hash, active, created_at, updated_at) "
          "VALUES(?, ?, ?, ?, 1, ?, ?);",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_text(g.stmt, 1, username.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 2, display_name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 3, hashed->salt.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, hashed->hash.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 5, now);
  sqlite3_bind_int64(g.stmt, 6, now);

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
  user.created_at = now;
  user.updated_at = now;
  return user;
}

bool AccountStore::UpdateAccount(int64_t user_id,
                                 const std::string& raw_display_name,
                                 bool active,
                                 const std::optional<std::string>& new_password,
                                 std::string* error) {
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
    std::string* error) {
  const std::string username = NormalizeUsername(raw_username);
  if (username.empty() || password.empty() ||
      !DevicePassword::ValidInput(password)) {
    if (error) *error = "invalid_credentials";
    return std::nullopt;
  }

  std::optional<AccountUser> user;
  std::optional<DevicePasswordRecord> record;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    StmtGuard g;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT id, username, display_name, password_salt, password_hash, active, created_at, updated_at "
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
    SELECT u.id, u.username, u.display_name, u.active, u.created_at, u.updated_at
    FROM sessions s
    JOIN users u ON u.id = s.user_id
    WHERE s.token_hash = ? AND s.expires_at > ? AND u.active = 1;
  )SQL";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::nullopt;
  }
  sqlite3_bind_text(g.stmt, 1, token_hash.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 2, now);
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
  return u;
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
           schedule_hour, last_run_at, last_status, last_message, last_filename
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
  if (raw.enabled && host.empty()) {
    if (error) *error = "ftp_host_required";
    return false;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (keep_password) {
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE backup_settings SET enabled = ?, protocol = ?, host = ?, "
            "port = ?, username = ?, remote_dir = ?, schedule_hour = ? WHERE id = 1;",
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
  } else {
    const std::string enc_pw = EncryptSecret(raw.password);
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE backup_settings SET enabled = ?, protocol = ?, host = ?, "
            "port = ?, username = ?, password_enc = ?, remote_dir = ?, schedule_hour = ? "
            "WHERE id = 1;",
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
      SELECT id, owner_user_id, username, display_name, name, owned, perm
      FROM (
        SELECT f.id AS id, f.owner_user_id AS owner_user_id,
               u.username AS username, u.display_name AS display_name,
               f.name AS name, 1 AS owned, 'owner' AS perm
        FROM folders f
        JOIN users u ON u.id = f.owner_user_id
        WHERE f.owner_user_id = ?
        UNION ALL
        SELECT f.id AS id, f.owner_user_id AS owner_user_id,
               u.username AS username, u.display_name AS display_name,
               f.name AS name, 0 AS owned, fs.permission AS perm
        FROM folder_shares fs
        JOIN folders f ON f.id = fs.folder_id
        JOIN users u ON u.id = f.owner_user_id
        WHERE fs.shared_with_user_id = ? AND u.active = 1
      )
      ORDER BY owned DESC, LOWER(name) ASC, id ASC;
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
      f.owner_user_id = sqlite3_column_int64(g.stmt, 1);
      f.owner_username = ColumnText(g.stmt, 2);
      f.owner_display_name = ColumnText(g.stmt, 3);
      f.name = ColumnText(g.stmt, 4);
      f.owned = sqlite3_column_int(g.stmt, 5) != 0;
      f.permission = ColumnText(g.stmt, 6);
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
      SELECT id, folder_id, name, device_id, password_enc, notes, is_favorite, created_at, updated_at
      FROM saved_devices
      WHERE folder_id = ?
      ORDER BY is_favorite DESC, LOWER(name) ASC, id ASC;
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
        d.created_at = sqlite3_column_int64(gd.stmt, 7);
        d.updated_at = sqlite3_column_int64(gd.stmt, 8);
        folder.devices.push_back(std::move(d));
      }
    }
  }
  return folders;
}

std::optional<int64_t> AccountStore::CreateFolder(int64_t owner_user_id,
                                                  const std::string& raw_name,
                                                  std::string* error) {
  const std::string name = Trim(raw_name);
  if (!ValidLabel(name, 1, 80)) {
    if (error) *error = "invalid_folder_name";
    return std::nullopt;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  const int64_t now = NowSeconds();
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO folders(owner_user_id, name, created_at, updated_at) "
          "VALUES(?, ?, ?, ?);",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_int64(g.stmt, 1, owner_user_id);
  sqlite3_bind_text(g.stmt, 2, name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 3, now);
  sqlite3_bind_int64(g.stmt, 4, now);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  return sqlite3_last_insert_rowid(db_);
}

bool AccountStore::RenameFolder(int64_t user_id, int64_t folder_id,
                                const std::string& raw_name,
                                std::string* error) {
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

bool AccountStore::DeleteFolder(int64_t user_id, int64_t folder_id,
                                std::string* error) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!IsFolderOwnerLocked(user_id, folder_id)) {
    if (error) *error = "forbidden";
    return false;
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
  sqlite3_bind_int64(g.stmt, 1, folder_id);
  sqlite3_bind_int64(g.stmt, 2, target_id);
  sqlite3_bind_text(g.stmt, 3, perm.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 4, NowSeconds());
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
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
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "DELETE FROM folder_shares WHERE folder_id = ? AND shared_with_user_id = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int64(g.stmt, 1, folder_id);
  sqlite3_bind_int64(g.stmt, 2, target_user_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return true;
}

std::optional<int64_t> AccountStore::CreateDevice(
    int64_t user_id, int64_t folder_id, const std::string& raw_name,
    const std::string& raw_device_id, const std::string& password,
    const std::string& raw_notes, std::string* error) {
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

  const std::string enc_password = EncryptSecret(password);
  const int64_t now = NowSeconds();
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO saved_devices(folder_id, name, device_id, password_enc, notes, created_at, updated_at) "
          "VALUES(?, ?, ?, ?, ?, ?, ?);",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_int64(g.stmt, 1, folder_id);
  sqlite3_bind_text(g.stmt, 2, name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 3, device_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, enc_password.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 5, notes.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 6, now);
  sqlite3_bind_int64(g.stmt, 7, now);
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
                                std::string* error) {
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
