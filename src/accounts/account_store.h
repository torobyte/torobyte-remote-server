#ifndef _TOROBYTE_ACCOUNT_STORE_H_
#define _TOROBYTE_ACCOUNT_STORE_H_

#include <cstdint>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <sqlite3.h>
#include <string>
#include <vector>

struct AccountUser {
  int64_t id = 0;
  std::string username;
  std::string display_name;
  bool active = true;
  std::string role = "technician";  // super_admin, company_admin, technician, viewer
  bool totp_enabled = false;
  std::string company_name;
  std::string plan_name = "Pro";
  int64_t max_devices = 0;          // 0 = ilimitado
  int64_t expires_at = 0;           // 0 = sin vencimiento
  int64_t monthly_price_cents = 0;  // precio mensual en centavos (MRR)
  std::string notes;
  int64_t created_at = 0;
  int64_t updated_at = 0;
  int64_t folder_count = 0;
  int64_t device_count = 0;
};

struct AccountCommercialMeta {
  std::string company_name;
  std::string plan_name = "Pro";
  std::string role = "technician";
  int64_t max_devices = 0;
  int64_t expires_at = 0;
  int64_t monthly_price_cents = 0;
  std::string notes;
};

struct BrandingConfig {
  std::string brand_name = "Torobyte Remoto";
  std::string tagline = "Soporte y control remoto corporativo";
  std::string primary_color = "#0284c7";
  std::string accent_color = "#0b224b";
  std::string logo_url = "/assets/torobyte-logo.png";
  std::string app_icon_url;
  std::string mascot_url;
  bool show_mascot = true;
  std::string mascot_sprite_url;
  int mascot_sprite_frames = 0;
  int mascot_sprite_fps = 15;
  std::string login_title;
  std::string login_subtitle;
  std::string login_bg_url;
  int login_bg_opacity = 35;
  std::string admin_login_title;
  std::string admin_login_subtitle;
  std::string admin_login_logo_url;
  std::string admin_login_bg_url;
  int admin_login_bg_opacity = 45;
  std::string portal_login_title;
  std::string portal_login_subtitle;
  std::string portal_login_logo_url;
  std::string portal_login_bg_url;
  int portal_login_bg_opacity = 45;
  bool turnstile_enabled = false;
  std::string turnstile_site_key;
  std::string turnstile_secret_key;
  bool admin_totp_enabled = false;
  std::string admin_totp_secret;
  std::string support_email = "soporte@torobyte.com";
  std::string support_url = "https://remoto.torobyte.com";
  std::string download_win_url;
  std::string download_mac_url;
  std::string footer_text = "Torobyte Servicios Informáticos";
  std::string custom_domain;
  int guest_session_limit_seconds = 60;  // 0 = ilimitado
  // Server-managed remote video quality & fluidity policy
  std::string video_profile = "ultra";        // ultra | balanced | smooth60 | low_bw | custom
  std::string video_codec = "h265";           // h265 | av1 | h264 | h264_only
  int video_quality = 2;                      // 0=low, 1=medium, 2=high
  int video_fps = 30;                         // 30 or 60
  int video_degradation = 1;                  // 0=framerate, 1=resolution(sharp), 2=balanced
  int video_direct_start_mbps = 8;            // 1..20 Mbps
  int video_relay_start_mbps = 5;             // 1..15 Mbps
  int video_max_bitrate_mbps = 18;            // 0=unlimited, or 2..30 Mbps
  int video_encoding_mode = 1;                // 0=LowLoad, 1=EncoderDefault(sharp)
  int64_t updated_at = 0;
};

struct AuditLogEntry {
  int64_t id = 0;
  std::string actor;
  std::string action;
  std::string target;
  std::string detail;
  int64_t created_at = 0;
};

struct CommercialSummary {
  int64_t total_accounts = 0;
  int64_t active_accounts = 0;
  int64_t suspended_accounts = 0;
  int64_t expired_accounts = 0;
  int64_t expiring_7d_accounts = 0;
  int64_t total_companies = 0;
  int64_t total_folders = 0;
  int64_t total_devices = 0;
  int64_t active_sr_links = 0;
  int64_t mrr_cents = 0;
  nlohmann::json plan_breakdown = nlohmann::json::object();
};

struct SoporteRapidoProfile {
  int64_t user_id = 0;
  std::string owner_username;
  std::string owner_display_name;
  std::string slug;
  std::string token;
  bool enabled = true;
  std::string module_name = "Mi QuickSupport";
  std::string window_title = "Mi QuickSupport";
  std::string title;
  std::string welcome_message;
  std::string accent_color = "#0284c7";
  std::string bg_color = "#ffffff";
  std::string text_color = "#1e293b";
  std::string logo_url;
  int64_t target_folder_id = 0;
  std::string target_folder_name;
  bool auto_add_to_folder = true;
  bool allow_description = false;
  bool allow_chat = true;
  bool show_csat = false;
  bool disclaimer_enabled = false;
  std::string disclaimer_text;
  std::string website_url = "https://remoto.torobyte.com";
  int64_t updated_at = 0;
};

struct AccountFolderShare {
  int64_t user_id = 0;
  std::string username;
  std::string display_name;
  std::string permission;  // "view" or "edit"
};

struct AccountSavedDevice {
  int64_t id = 0;
  int64_t folder_id = 0;
  std::string name;
  std::string device_id;
  std::string password;
  std::string win_username;
  std::string win_password;
  bool win_auto_unlock = false;
  std::string notes;
  bool is_favorite = false;
  bool is_critical = false;
  int alert_offline_minutes = 5;
  std::string last_alert_state = "ok";
  int64_t last_alert_at = 0;
  int64_t created_at = 0;
  int64_t updated_at = 0;
};

struct AccountFolder {
  int64_t id = 0;
  int64_t parent_id = 0;
  int64_t owner_user_id = 0;
  std::string owner_username;
  std::string owner_display_name;
  std::string name;
  std::string color;
  bool owned = false;
  std::string permission;  // "owner", "edit", or "view"
  std::vector<AccountFolderShare> shares;
  std::vector<AccountSavedDevice> devices;
};

struct AdminDeviceRow {
  int64_t id = 0;
  int64_t folder_id = 0;
  std::string folder_name;
  std::string owner_username;
  std::string owner_display_name;
  std::string company_name;
  std::string name;
  std::string device_id;
  std::string notes;
  bool has_password = false;
  bool is_favorite = false;
  bool is_critical = false;
  int64_t updated_at = 0;
};

struct BackupConfig {
  bool enabled = false;
  std::string protocol = "ftps";  // "ftps" or "ftp"
  std::string host;
  int port = 21;
  std::string username;
  std::string password;
  bool has_password = false;
  std::string remote_dir = "/torobyte-backups";
  int schedule_hour = 3;
  bool send_to_telegram = false;
  bool send_to_email = false;
  int64_t last_run_at = 0;
  std::string last_status;
  std::string last_message;
  std::string last_filename;
};

struct ChatMessageRecord {
  int64_t id = 0;
  std::string sender_id;
  std::string recipient_id;
  std::string sender_name;
  std::string text;
  int64_t created_at = 0;
};

struct TotpSetupInfo {
  std::string secret;
  std::string otpauth_uri;
  std::string issuer;
  std::string account_name;
};

struct SessionReportRecord {
  int64_t id = 0;
  std::string session_uid;
  int64_t user_id = 0;
  std::string username;
  std::string display_name;
  std::string company_name;
  std::string folder_name;
  std::string device_id;
  std::string device_name;
  std::string source = "desktop";  // desktop, web, mobile
  bool view_only = false;
  int64_t started_at = 0;
  int64_t ended_at = 0;
  int64_t duration_seconds = 0;
  std::string notes;
  std::string status = "active";  // active, completed
  int csat_rating = 0;            // 0 = sin calificar, 1..5 estrellas
  std::string csat_comment;
  int64_t csat_at = 0;
};

struct SessionReportFilter {
  int64_t from_ts = 0;
  int64_t to_ts = 0;
  std::string company_name;
  std::string username;
  std::string device_id;
  int64_t restrict_user_id = 0;        // >0 filters by user_id
  std::string restrict_company_name;   // non-empty filters by company_name
  int limit = 300;
};

struct DeviceTelemetryRecord {
  std::string device_id;
  std::string hostname;
  std::string os_name;
  std::string os_version;
  std::string app_version;
  double cpu_percent = 0.0;
  int64_t ram_used_mb = 0;
  int64_t ram_total_mb = 0;
  double disk_used_gb = 0.0;
  double disk_total_gb = 0.0;
  int64_t uptime_seconds = 0;
  std::string logged_user;
  std::string ip_local;
  std::string mac_address;
  std::string subnet_broadcast;
  int64_t updated_at = 0;
};

struct SavedScriptRecord {
  int64_t id = 0;
  int64_t user_id = 0;
  std::string name;
  std::string description;
  std::string category = "Personalizado";
  std::string os_target = "all";       // windows, macos, linux, all
  std::string command_type = "shell";  // maint_full, diag_*, powershell, bash, shell, cmd, remote_update
  std::string command_text;
  bool is_builtin = false;
  bool enabled = true;
  int icon_kind = 0;
  std::string color_hex = "#0ea5e9";
  bool warn_confirm = false;
  int sort_order = 100;
  std::string preset_key;
  int64_t created_at = 0;
};

struct SupportQueueItem {
  int64_t id = 0;
  int64_t owner_user_id = 0;
  std::string slug;
  std::string client_name;
  std::string client_problem;
  std::string device_id;
  std::string status = "waiting";  // waiting, attending, done, cancelled
  int64_t created_at = 0;
  int64_t attended_at = 0;
};

struct ExpiryReminderAccount {
  int64_t user_id = 0;
  std::string username;
  std::string display_name;
  std::string company_name;
  std::string plan_name;
  int64_t expires_at = 0;
  int days_remaining = 0;
  int reminder_level = 0;  // 7 or 1
};

struct PaymentGatewayConfig {
  std::string provider = "none";  // none, mercadopago, flow, paypal
  bool enabled = false;
  std::string public_key;
  std::string access_token;
  bool has_access_token = false;
  std::string webhook_secret;
  bool has_webhook_secret = false;
  std::string currency = "CLP";
  std::string plan_prices_json =
      "{\"Starter\":9900,\"Pro\":24900,\"Enterprise\":59900,\"De por vida\":249000}";
  bool auto_activate = true;
  int64_t updated_at = 0;
};

struct PaymentOrderRecord {
  int64_t id = 0;
  int64_t user_id = 0;
  std::string username;
  std::string plan_name;
  int64_t amount_cents = 0;
  std::string currency = "CLP";
  std::string provider;
  std::string external_ref;
  std::string status = "pending";  // pending, paid, failed
  std::string checkout_url;
  int64_t created_at = 0;
  int64_t paid_at = 0;
};

struct RemoteCommandRecord {
  int64_t id = 0;
  std::string device_id;
  std::string requested_by;
  std::string command_type;  // remote_update, diag_ping, diag_net, diag_sysinfo, diag_processes, shell
  std::string command_arg;
  std::string status = "pending";  // pending, running, completed, failed
  std::string output;
  int exit_code = 0;
  int64_t created_at = 0;
  int64_t updated_at = 0;
};

struct AlertConfig {
  bool enabled = false;
  int check_interval_seconds = 60;
  std::string webhook_url;
  std::string telegram_bot_token;
  bool has_telegram_token = false;
  std::string telegram_chat_id;
  std::string smtp_host;
  int smtp_port = 465;
  std::string smtp_user;
  std::string smtp_pass;
  bool has_smtp_pass = false;
  std::string smtp_from;
  std::string smtp_to;
  bool notify_recovery = true;
  int64_t updated_at = 0;
};

struct AlertEventRecord {
  int64_t id = 0;
  std::string device_id;
  std::string device_name;
  std::string company_name;
  std::string folder_name;
  std::string event_type;  // offline, recovery, test
  std::string message;
  std::string channel_status;
  int64_t created_at = 0;
};

struct CriticalDeviceWatch {
  int64_t device_row_id = 0;
  std::string device_id;
  std::string device_name;
  std::string folder_name;
  std::string owner_username;
  std::string company_name;
  int alert_offline_minutes = 5;
  std::string last_alert_state = "ok";
  int64_t last_alert_at = 0;
};

class AccountStore {
 public:
  explicit AccountStore(const std::string& main_db_path);
  ~AccountStore();

  AccountStore(const AccountStore&) = delete;
  AccountStore& operator=(const AccountStore&) = delete;

  // Admin account management
  std::vector<AccountUser> ListAccounts() const;
  std::optional<AccountUser> CreateAccount(const std::string& username,
                                           const std::string& display_name,
                                           const std::string& password,
                                           std::string* error,
                                           const AccountCommercialMeta& meta = {});
  bool UpdateAccount(int64_t user_id, const std::string& display_name,
                     bool active, const std::optional<std::string>& new_password,
                     std::string* error,
                     const std::optional<AccountCommercialMeta>& meta = std::nullopt);
  bool DeleteAccount(int64_t user_id, std::string* error);

  // Commercial KPIs, White-label Branding & Audit Log
  CommercialSummary GetCommercialSummary() const;
  BrandingConfig GetBrandingConfig() const;
  bool SaveBrandingConfig(const BrandingConfig& cfg, std::string* error);
  void RecordAuditLog(const std::string& actor, const std::string& action,
                      const std::string& target, const std::string& detail);
  std::vector<AuditLogEntry> ListAuditLogs(int limit = 100) const;

  // Soporte Rápido (portable custom QuickSupport designer per technician)
  struct SoporteRapidoUpdateInput {
    std::string slug;
    std::string custom_code;  // optional 4..6 uppercase alphanumeric code
    bool enabled = true;
    std::string module_name;
    std::string window_title;
    std::string title;
    std::string welcome_message;
    std::string accent_color;
    std::string bg_color;
    std::string text_color;
    std::string logo_url;
    int64_t target_folder_id = 0;
    bool auto_add_to_folder = true;
    bool allow_description = false;
    bool allow_chat = true;
    bool show_csat = false;
    bool disclaimer_enabled = false;
    std::string disclaimer_text;
    std::string website_url;
  };
  std::optional<SoporteRapidoProfile> GetOrCreateSoporteRapidoProfile(int64_t user_id);
  std::optional<SoporteRapidoProfile> UpdateSoporteRapidoProfile(
      int64_t user_id, const SoporteRapidoUpdateInput& input,
      std::string* error);
  std::optional<SoporteRapidoProfile> FindSoporteRapidoBySlug(const std::string& slug) const;
  std::optional<SoporteRapidoProfile> FindSoporteRapidoByToken(const std::string& token) const;
  bool CheckinSoporteRapidoDevice(const std::string& token,
                                  const std::string& device_id,
                                  const std::string& device_name,
                                  const std::string& password,
                                  const std::string& platform,
                                  const std::string& description,
                                  std::string* owner_name_out,
                                  std::string* folder_name_out,
                                  std::string* error);

  // Technician auth & sessions
  struct LoginResult {
    std::string token;
    AccountUser user;
  };
  std::optional<LoginResult> Login(const std::string& username,
                                   const std::string& password,
                                   std::string* error,
                                   const std::string& totp_code = "");
  bool Logout(const std::string& token);
  std::optional<AccountUser> Authenticate(const std::string& token);
  bool ChangeOwnPassword(int64_t user_id, const std::string& current_token,
                         const std::string& current_password,
                         const std::string& new_password, std::string* error);
  bool UpdateOwnProfile(int64_t user_id, const std::string& display_name,
                        const std::string& company_name, std::string* error);

  // Two-Factor Authentication (TOTP RFC 6238)
  std::optional<TotpSetupInfo> GenerateTotpSetup(int64_t user_id, std::string* error);
  bool EnableTotp(int64_t user_id, const std::string& secret,
                  const std::string& code, std::string* error);
  bool DisableTotp(int64_t user_id, const std::string& password,
                   const std::string& code, std::string* error);
  bool ResetTotpAdmin(int64_t user_id, std::string* error);
  static bool VerifyTotpCode(const std::string& base32_secret,
                             const std::string& code, int64_t now_seconds = 0);
  static bool VerifyTurnstileToken(const std::string& secret_key,
                                   const std::string& token,
                                   const std::string& remote_ip);
  std::optional<TotpSetupInfo> GenerateAdminTotpSetup(std::string* error);
  bool EnableAdminTotp(const std::string& secret, const std::string& code,
                       std::string* error);
  bool DisableAdminTotp(const std::string& code, std::string* error);
  bool IsAdminTotpEnabled() const;
  bool VerifyAdminTotp(const std::string& code) const;
  static std::string NormalizeRole(const std::string& raw);

  // Backup / FTP configuration
  BackupConfig GetBackupConfig() const;
  bool SaveBackupConfig(const BackupConfig& cfg, bool keep_password,
                        std::string* error);
  void RecordBackupRun(const std::string& status, const std::string& message,
                       const std::string& filename);
  std::string AccountsDbPath() const { return accounts_db_path_; }

  // Active users list (for folder sharing selector)
  std::vector<AccountUser> ListActiveTechnicians(int64_t exclude_user_id) const;

  // Address book (owned + shared folders with decrypted passwords)
  std::vector<AccountFolder> GetAddressBook(int64_t user_id) const;

  // Folders (companies & subfolders)
  std::optional<int64_t> CreateFolder(int64_t owner_user_id,
                                      const std::string& name,
                                      std::string* error,
                                      int64_t parent_id = 0);
  bool RenameFolder(int64_t user_id, int64_t folder_id,
                    const std::string& name, std::string* error,
                    int64_t parent_id = -1);
  bool SetFolderColor(int64_t user_id, int64_t folder_id,
                      const std::string& color, std::string* error);
  bool DeleteFolder(int64_t user_id, int64_t folder_id, std::string* error);

  // Per-technician cloud preferences (privacy bg, call bg, show_wol, etc.)
  nlohmann::json GetUserPreferences(int64_t user_id) const;
  bool SaveUserPreferences(int64_t user_id, const nlohmann::json& patch,
                           std::string* error);

  // Admin global inventory & support queue
  std::vector<AdminDeviceRow> ListAllDevicesForAdmin() const;
  std::vector<SupportQueueItem> ListAllSupportQueueForAdmin(int limit = 100) const;
  bool UpdateSupportQueueStatusAdmin(int64_t id, const std::string& status,
                                     std::string* error);

  // Folder sharing (owner only)
  bool ShareFolder(int64_t owner_user_id, int64_t folder_id,
                   const std::string& target_username,
                   const std::string& permission, std::string* error);
  bool UnshareFolder(int64_t owner_user_id, int64_t folder_id,
                     int64_t target_user_id, std::string* error);

  // Saved devices inside folders (owner or edit permission)
  std::optional<int64_t> CreateDevice(int64_t user_id, int64_t folder_id,
                                      const std::string& name,
                                      const std::string& device_id,
                                      const std::string& password,
                                      const std::string& notes,
                                      std::string* error,
                                      const std::string& win_username = "",
                                      const std::string& win_password = "",
                                      bool win_auto_unlock = false);
  bool UpdateDevice(int64_t user_id, int64_t device_row_id, int64_t folder_id,
                    const std::string& name, const std::string& device_id,
                    const std::string& password, bool keep_password,
                    const std::string& notes, std::string* error,
                    const std::string& win_username = "",
                    const std::string& win_password = "",
                    bool keep_win_password = true,
                    bool win_auto_unlock = false,
                    bool update_win_fields = false);
  bool DeleteDevice(int64_t user_id, int64_t device_row_id, std::string* error);
  bool SetDeviceFavorite(int64_t user_id, int64_t device_row_id,
                         bool is_favorite, std::string* error);
  bool SetDeviceCritical(int64_t user_id, int64_t device_row_id,
                         bool is_critical, int alert_offline_minutes,
                         std::string* error);
  bool UserHasAccessToDevice(int64_t user_id, const std::string& device_id,
                             bool require_edit = false,
                             std::string* folder_name_out = nullptr,
                             std::string* device_name_out = nullptr) const;

  // Session Reports & Billing Audit
  std::optional<SessionReportRecord> StartSessionReport(
      const AccountUser& user, const std::string& device_id,
      const std::string& device_name, const std::string& folder_name,
      const std::string& source, bool view_only,
      const std::string& requested_uid, std::string* error);
  bool EndSessionReport(const std::string& session_uid, int64_t user_id,
                        int64_t duration_seconds, const std::string& notes,
                        std::string* error);
  bool UpdateSessionReportNotes(int64_t report_id, int64_t actor_user_id,
                                bool is_admin_override,
                                const std::string& notes, std::string* error);
  std::vector<SessionReportRecord> ListSessionReports(
      const SessionReportFilter& filter) const;
  static std::string BuildSessionReportsCsv(
      const std::vector<SessionReportRecord>& rows);

  // Device Telemetry & Headless Remote Commands
  bool UpsertDeviceTelemetry(const DeviceTelemetryRecord& rec, std::string* error);
  std::optional<DeviceTelemetryRecord> GetDeviceTelemetry(
      const std::string& device_id) const;
  std::map<std::string, DeviceTelemetryRecord> GetAllTelemetryMap() const;
  std::optional<RemoteCommandRecord> CreateRemoteCommand(
      const std::string& device_id, const std::string& requested_by,
      const std::string& command_type, const std::string& command_arg,
      std::string* error);
  std::vector<RemoteCommandRecord> ClaimPendingCommandsForDevice(
      const std::string& device_id);
  bool CompleteRemoteCommand(int64_t command_id, const std::string& device_id,
                             const std::string& status,
                             const std::string& output, int exit_code,
                             std::string* error);
  std::vector<RemoteCommandRecord> ListDeviceCommands(
      const std::string& device_id, int limit = 25) const;

  // Critical Device Monitoring & Alerting
  std::vector<CriticalDeviceWatch> ListCriticalDevices() const;
  void UpdateDeviceAlertState(int64_t device_row_id, const std::string& state,
                              int64_t alerted_at);
  AlertConfig GetAlertConfig() const;
  bool SaveAlertConfig(const AlertConfig& cfg, bool keep_telegram_token,
                       bool keep_smtp_pass, std::string* error);
  void RecordAlertEvent(const std::string& device_id,
                        const std::string& device_name,
                        const std::string& company_name,
                        const std::string& folder_name,
                        const std::string& event_type,
                        const std::string& message,
                        const std::string& channel_status);
  std::vector<AlertEventRecord> ListAlertEvents(int limit = 100) const;
  std::vector<AlertEventRecord> ListAlertEventsForUser(int64_t user_id,
                                                       int limit = 50) const;

  // Pre-connection & persistent device chat (15-day automatic retention)
  std::optional<ChatMessageRecord> SendChatMessage(
      const std::string& sender_id, const std::string& recipient_id,
      const std::string& sender_name, const std::string& text,
      std::string* error);
  std::vector<ChatMessageRecord> FetchChatMessages(
      const std::string& my_id, const std::string& peer_id,
      int64_t since_id, int limit = 200);
  void PurgeExpiredChat();

  // Feature #2: Synced Diagnostics Center Command Catalog & Batch Folder Listing
  std::vector<SavedScriptRecord> ListScripts(int64_t user_id) const;
  std::optional<SavedScriptRecord> CreateScript(
      int64_t user_id, const std::string& name, const std::string& description,
      const std::string& os_target, const std::string& command_type,
      const std::string& command_text, std::string* error,
      const std::string& category = "Personalizado", bool enabled = true,
      int icon_kind = 0, const std::string& color_hex = "#0ea5e9",
      bool warn_confirm = false, int sort_order = 100);
  std::optional<SavedScriptRecord> UpdateScript(
      int64_t user_id, int64_t script_id, const std::string& name,
      const std::string& description, const std::string& category,
      const std::string& os_target, const std::string& command_type,
      const std::string& command_text, bool enabled, int icon_kind,
      const std::string& color_hex, bool warn_confirm, int sort_order,
      std::string* error);
  bool SetScriptEnabled(int64_t user_id, int64_t script_id, bool enabled,
                        std::string* error);
  int ResetDefaultScripts(int64_t user_id, bool overwrite_existing,
                          std::string* error);
  bool DeleteScript(int64_t user_id, int64_t script_id, std::string* error);
  std::string GetDiagCategoriesJson(int64_t user_id) const;
  bool SaveDiagCategoriesJson(int64_t user_id, const std::string& json_str,
                              std::string* error);
  std::vector<AccountSavedDevice> ListFolderDevicesForUser(
      int64_t user_id, int64_t folder_id, bool require_edit,
      std::string* error) const;
  std::vector<AccountSavedDevice> FindPeerDevicesInSameFolders(
      int64_t user_id, const std::string& target_device_id) const;

  // Feature #6: Soporte Rápido Queue & CSAT
  std::optional<SupportQueueItem> EnqueueSupportRequest(
      const std::string& slug, const std::string& client_name,
      const std::string& client_problem, const std::string& device_id,
      std::string* error);
  std::vector<SupportQueueItem> ListSupportQueue(int64_t owner_user_id,
                                                 int limit = 60) const;
  bool UpdateSupportQueueStatus(int64_t owner_user_id, int64_t item_id,
                                const std::string& status, std::string* error);
  bool SubmitSessionCsat(const std::string& session_uid, int rating,
                         const std::string& comment, std::string* error);

  // Feature #7: License Expiry Reminders & Payment Gateways
  std::vector<ExpiryReminderAccount> ListAccountsNeedingExpiryReminder() const;
  void MarkAccountExpiryNotified(int64_t user_id, int level);
  PaymentGatewayConfig GetPaymentConfig() const;
  bool SavePaymentConfig(const PaymentGatewayConfig& cfg, bool keep_access_token,
                         bool keep_webhook_secret, std::string* error);
  std::optional<PaymentOrderRecord> CreatePaymentOrder(
      int64_t user_id, const std::string& username,
      const std::string& plan_name, int64_t amount_cents,
      const std::string& currency, const std::string& provider,
      const std::string& external_ref, const std::string& checkout_url,
      std::string* error);
  std::vector<PaymentOrderRecord> ListPaymentOrders(int64_t restrict_user_id,
                                                    int limit = 100) const;
  bool CompletePaymentOrder(const std::string& external_ref,
                            std::string* summary_out, std::string* error);

  static std::string NormalizeUsername(const std::string& raw);
  static bool ValidUsername(const std::string& normalized);
  static std::string NormalizeDeviceId(const std::string& raw);

 private:
  void InitSchema();
  void LoadOrCreateVaultKey(const std::string& key_path);
  std::string EncryptSecret(const std::string& plaintext) const;
  std::string DecryptSecret(const std::string& ciphertext_hex) const;
  bool CanEditFolderLocked(int64_t user_id, int64_t folder_id) const;
  bool IsFolderOwnerLocked(int64_t user_id, int64_t folder_id) const;
  void PurgeExpiredSessionsLocked();
  void PurgeExpiredChatLocked();

  sqlite3* db_ = nullptr;
  std::string accounts_db_path_;
  mutable std::mutex mutex_;
  unsigned char vault_key_[32]{};
};

#endif  // _TOROBYTE_ACCOUNT_STORE_H_
