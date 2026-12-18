#include "admin_controller.h"

#include <openssl/rand.h>
#include "account_store.h"
#include "alert_monitor.h"
#include "backup_manager.h"
#include "session_recovery.h"
#include "notification_service.h"
#include "log.h"

#include <algorithm>
#include <asio/ip/address.hpp>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>

#ifndef CROSSDESK_SERVER_VERSION
#define CROSSDESK_SERVER_VERSION "dev"
#endif

namespace {

constexpr char kSessionCookieName[] = "cd_admin_session";
constexpr char kDisconnectPrefix[] = "/api/admin/sessions/";
constexpr char kDisconnectSuffix[] = "/disconnect";
constexpr size_t kDefaultPageLimit = 50;
constexpr size_t kMaxPageLimit = 200;
constexpr char kAdminAssetPrefix[] = "/admin/assets/";
constexpr char kServerVersionPlaceholder[] = "{{SERVER_VERSION}}";

std::string ResourcePath(const std::string& resource) {
  size_t query_pos = resource.find('?');
  return query_pos == std::string::npos ? resource
                                        : resource.substr(0, query_pos);
}

std::string ResourceQuery(const std::string& resource) {
  size_t query_pos = resource.find('?');
  return query_pos == std::string::npos ? "" : resource.substr(query_pos + 1);
}

void AddCapacityFields(nlohmann::json& result, const AdminConnectionCapacity& capacity) {
  result["connections"] = capacity.connections;
  result["connection_limit"] = capacity.effective;
  result["configured_limit"] = capacity.configured;
  result["limit_ceiling"] = capacity.ceiling;
  result["environment_limit"] = capacity.environment;
  result["limit_overridden"] = capacity.overridden;
}

bool IsAdminPagePath(std::string path) {
  if (!path.empty() && path.back() == '/') path.pop_back();
  return path == "/admin" || path == "/admin/overview" ||
         path == "/admin/commercial" || path == "/admin/branding" ||
         path == "/admin/devices" || path == "/admin/requests" ||
         path == "/admin/audit" || path == "/admin/reports" ||
         path == "/admin/alerts" || path == "/admin/migration" ||
         path == "/admin/resources" || path == "/admin/data" ||
         path == "/admin/settings" || path == "/admin/about" ||
         path == "/admin/announcements" || path == "/admin/risk" ||
         path == "/admin/accounts" || path == "/admin/backups";
}

int HexValue(char ch) {
  if (ch >= '0' && ch <= '9') return ch - '0';
  if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
  if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
  return -1;
}

std::string UrlDecode(const std::string& value) {
  std::string decoded;
  decoded.reserve(value.size());
  for (size_t i = 0; i < value.size(); ++i) {
    char ch = value[i];
    if (ch == '+') {
      decoded.push_back(' ');
    } else if (ch == '%' && i + 2 < value.size()) {
      int hi = HexValue(value[i + 1]);
      int lo = HexValue(value[i + 2]);
      if (hi >= 0 && lo >= 0) {
        decoded.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
      } else {
        decoded.push_back(ch);
      }
    } else {
      decoded.push_back(ch);
    }
  }
  return decoded;
}

std::map<std::string, std::string> ParseQueryParams(
    const std::string& query_string) {
  std::map<std::string, std::string> params;
  size_t start = 0;
  while (start <= query_string.size()) {
    size_t end = query_string.find('&', start);
    std::string item =
        query_string.substr(start, end == std::string::npos
                                       ? std::string::npos
                                       : end - start);
    if (!item.empty()) {
      size_t equals = item.find('=');
      std::string key = UrlDecode(item.substr(0, equals));
      std::string value = equals == std::string::npos
                              ? ""
                              : UrlDecode(item.substr(equals + 1));
      params[key] = value;
    }
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  return params;
}

bool ParseSize(const std::string& value, size_t* result) {
  if (value.empty()) {
    return false;
  }
  size_t parsed = 0;
  for (unsigned char ch : value) {
    if (!std::isdigit(ch)) {
      return false;
    }
    size_t digit = static_cast<size_t>(ch - '0');
    if (parsed > (static_cast<size_t>(-1) - digit) / 10) {
      return false;
    }
    parsed = parsed * 10 + digit;
  }
  *result = parsed;
  return true;
}

size_t QuerySizeParam(const std::map<std::string, std::string>& params,
                      const std::string& key, size_t fallback,
                      size_t max_value) {
  auto it = params.find(key);
  if (it == params.end()) {
    return fallback;
  }
  size_t value = 0;
  if (!ParseSize(it->second, &value)) {
    return fallback;
  }
  return (std::min)(value, max_value);
}

std::string QueryStringParam(const std::map<std::string, std::string>& params,
                             const std::string& key) {
  auto it = params.find(key);
  return it == params.end() ? "" : it->second;
}

std::string QueryStringParam(const std::map<std::string, std::string>& params,
                             const std::string& key,
                             const std::string& fallback) {
  auto it = params.find(key);
  return it == params.end() || it->second.empty() ? fallback : it->second;
}

std::string LowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char ch) {
                   return static_cast<char>(std::tolower(ch));
                 });
  return value;
}

std::string ClientKind(const OnlineDeviceInfo& device) {
  if (device.device_id.rfind("web-", 0) == 0) return "web";
  if (device.device_id.rfind("cli-", 0) == 0) return "cli";
  const std::string platform = LowerAscii(device.client_platform);
  return platform == "ios" || platform == "android" ? "mobile" : "device";
}

std::string NormalizeDeviceKind(const std::string& kind) {
  std::string normalized = LowerAscii(kind);
  if (normalized == "web" || normalized == "cli" || normalized == "mobile" ||
      normalized == "all") {
    return normalized;
  }
  return "pc";
}

int64_t CountForDeviceFilter(const DevicePresenceCounts& counts,
                             const std::string& filter) {
  std::string normalized = filter;
  std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                 [](unsigned char ch) {
                   return static_cast<char>(std::tolower(ch));
                 });
  if (normalized == "online") {
    return counts.online;
  }
  if (normalized == "offline") {
    return counts.offline;
  }
  if (normalized == "active") {
    return counts.active;
  }
  if (normalized == "web") {
    return counts.web;
  }
  if (normalized == "cli") return counts.cli;
  return counts.all;
}

std::vector<std::filesystem::path> AdminWebRootCandidates() {
  std::vector<std::filesystem::path> roots;
  const char* env_root = std::getenv("CROSSDESK_ADMIN_WEB_DIR");
  if (env_root && *env_root) {
    roots.emplace_back(env_root);
  }
#ifdef _WIN32
  roots.emplace_back("admin");
#else
  roots.emplace_back("/crossdesk-server/admin");
  roots.emplace_back("/usr/share/crossdesk/admin");
#endif
  roots.emplace_back("src/admin/web");
  roots.emplace_back("../src/admin/web");
  std::error_code ec;
  std::filesystem::path cwd = std::filesystem::current_path(ec);
  while (!ec && !cwd.empty()) {
    roots.emplace_back(cwd / "src/admin/web");
    if (cwd == cwd.parent_path()) {
      break;
    }
    cwd = cwd.parent_path();
  }
  return roots;
}

const std::set<std::string>& AdminAllowedWebFiles() {
  static const std::set<std::string> kAllowedFiles = {
      "index.html", "admin.css", "admin-theme.css", "admin.js",
      "crossdesk-logo.png"};
  return kAllowedFiles;
}

std::filesystem::path ResolveAdminWebRoot() {
  for (const auto& root : AdminWebRootCandidates()) {
    std::filesystem::path index_path = root / "index.html";
    std::error_code ec;
    if (std::filesystem::is_regular_file(index_path, ec)) {
      return root;
    }
  }
  return {};
}

const std::filesystem::path& AdminWebRoot() {
  static const std::filesystem::path kRoot = ResolveAdminWebRoot();
  return kRoot;
}

void WarmAdminWebRoot() { (void)AdminWebRoot(); }

bool ReadAdminWebFile(const std::string& file_name, std::string* content) {
  if (!content ||
      AdminAllowedWebFiles().find(file_name) == AdminAllowedWebFiles().end()) {
    return false;
  }

  static std::mutex cache_mutex;
  static std::unordered_map<std::string, std::string> cache;
  std::lock_guard<std::mutex> lock(cache_mutex);
  auto cached = cache.find(file_name);
  if (cached != cache.end()) {
    *content = cached->second;
    return true;
  }

  const auto& root = AdminWebRoot();
  if (root.empty()) {
    return false;
  }

  std::filesystem::path path = root / file_name;
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return false;
  }
  std::string body((std::istreambuf_iterator<char>(file)),
                   std::istreambuf_iterator<char>());
  *content = body;
  cache.emplace(file_name, std::move(body));
  return true;
}

std::string AdminAssetNameFromPath(const std::string& path) {
  if (path.rfind(kAdminAssetPrefix, 0) != 0) {
    return "";
  }
  std::string file_name = path.substr(std::string(kAdminAssetPrefix).size());
  if (file_name.find('/') != std::string::npos ||
      file_name.find('\\') != std::string::npos) {
    return "";
  }
  return file_name;
}

std::string AdminAssetContentType(const std::string& file_name) {
  if (file_name == "admin.css" || file_name == "admin-theme.css") {
    return "text/css; charset=utf-8";
  }
  if (file_name == "admin.js") {
    return "application/javascript; charset=utf-8";
  }
  if (file_name == "crossdesk-logo.png") {
    return "image/png";
  }
  return "application/octet-stream";
}

std::string AdminDisabledHtml() {
  return "<!doctype html><html><head><meta charset=\"utf-8\"><title>CrossDesk "
         "Admin</title></head><body><h1>CrossDesk Admin</h1><p>Admin "
         "dashboard is not enabled. Set ADMIN_USERNAME and ADMIN_PASSWORD to "
         "enable it.</p></body></html>";
}

std::string JsonContentType() { return "application/json; charset=utf-8"; }

}  // namespace

AdminController::AdminController(
    AdminAuth* auth, PresenceManager* presence,
    std::shared_ptr<TransmissionManager> transmission, DeviceDBManager* db,
    std::function<void(const std::string&, nlohmann::json)> send_to_user,
    std::chrono::milliseconds stats_ttl)
    : stats_ttl_(stats_ttl),
      auth_(auth),
      presence_(presence),
      transmission_(std::move(transmission)),
      db_(db),
      send_to_user_(std::move(send_to_user)) {
  WarmAdminWebRoot();
}

bool AdminController::IsAdminRoute(const std::string& resource) {
  std::string path = ResourcePath(resource);
  return IsAdminPagePath(path) || path.rfind(kAdminAssetPrefix, 0) == 0 ||
         path == "/api/admin" || path.rfind("/api/admin/", 0) == 0;
}

std::string AdminController::ExtractDisconnectTransmissionId(
    const std::string& resource) {
  std::string path = ResourcePath(resource);
  if (path.rfind(kDisconnectPrefix, 0) != 0) {
    return "";
  }

  std::string tail = path.substr(std::string(kDisconnectPrefix).size());
  if (tail.size() <= std::string(kDisconnectSuffix).size()) {
    return "";
  }

  size_t suffix_pos = tail.rfind(kDisconnectSuffix);
  if (suffix_pos == std::string::npos ||
      suffix_pos + std::string(kDisconnectSuffix).size() != tail.size()) {
    return "";
  }

  return tail.substr(0, suffix_pos);
}

AdminHttpResponse AdminController::Handle(const AdminHttpRequest& request) {
  std::string path = ResourcePath(request.resource);
  if (IsAdminPagePath(path)) {
    return HandleAdminPage();
  }
  if (path.rfind(kAdminAssetPrefix, 0) == 0) {
    return HandleAdminAsset(request);
  }

  if (!auth_ || !auth_->IsEnabled()) {
    return ErrorResponse(503, "admin_disabled");
  }

  if (path == "/api/admin/login") {
    return HandleLogin(request);
  }
  if (path == "/api/admin/migrate/ping" || path == "/api/admin/migrate/receive") {
    return HandleMigration(request, true);
  }

  if (!IsAuthorized(request)) {
    return ErrorResponse(401, "unauthorized");
  }

  if (path == "/api/admin/update") return HandleUpdate(request, CROSSDESK_SERVER_VERSION);
  if (path == "/api/admin/ops") return HandleHostOps(request);
  if (path == "/api/admin/settings" || path == "/api/admin/settings/retention-preview")
    return HandleRuntimeSettings(request, path == "/api/admin/settings/retention-preview");
  if (path == "/api/admin/capacity") return HandleCapacity(request);
  if (path == "/api/admin/risk") return HandleRiskControl(request);
  if (path == "/api/admin/accounts" ||
      path.rfind("/api/admin/accounts/", 0) == 0) {
    return HandleAccounts(request);
  }
  if (path == "/api/admin/commercial") {
    return HandleCommercial(request);
  }
  if (path == "/api/admin/branding") {
    return HandleBranding(request);
  }
  if (path.rfind("/api/admin/2fa/", 0) == 0) {
    return HandleAdmin2FA(request);
  }
  if (path == "/api/admin/audit") {
    return HandleAudit(request);
  }
  if (path == "/api/admin/change-password") {
    return HandleAdminChangePassword(request);
  }
  if (path == "/api/admin/backups" ||
      path.rfind("/api/admin/backups/", 0) == 0) {
    return HandleBackups(request);
  }
  if (path.rfind("/api/admin/migrate/", 0) == 0) {
    return HandleMigration(request, false);
  }
  if (path == "/api/admin/session-reports" ||
      path.rfind("/api/admin/session-reports/", 0) == 0) {
    return HandleSessionReports(request);
  }
  if (path == "/api/admin/alerts" ||
      path.rfind("/api/admin/alerts/", 0) == 0) {
    return HandleAlerts(request);
  }
  if (path == "/api/admin/payments" ||
      path.rfind("/api/admin/payments/", 0) == 0) {
    return HandlePayments(request);
  }
  if (path == "/api/admin/devices" || path == "/api/admin/devices/") {
    return HandleGlobalDevices(request);
  }
  if (path == "/api/admin/support-queue" ||
      path.rfind("/api/admin/support-queue/", 0) == 0) {
    return HandleGlobalSupportQueue(request);
  }

  if (NotificationService::IsAdminRoute(path)) {
    if (!notifications_) return ErrorResponse(503, "notifications_unavailable");
    if (request.method == "POST") {
      const auto token =
          AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
      if (!auth_->ValidateCsrf(token, request.csrf_token))
        return ErrorResponse(403, "invalid_csrf");
      if (request.content_type != "application/json" &&
          request.content_type != "application/json; charset=utf-8")
        return ErrorResponse(415, "json_required");
    }
    const auto result = notifications_->HandleAdminRequest(
        request.method, request.resource, request.body);
    return JsonResponse(result.status, result.body);
  }

  if (path == "/api/admin/data-session" ||
      path.rfind("/api/admin/device-data/", 0) == 0) {
    return HandleDeviceData(request);
  }

  if (path == "/api/admin/logout") {
    return HandleLogout(request);
  }
  if (path == "/api/admin/resources") {
    if (request.method != "GET") return ErrorResponse(405, "method_not_allowed");
    if (!sample_resources_) return ErrorResponse(503, "resources_unavailable");
    return JsonResponse(200, BuildResources(request.capacity));
  }
  if (path == "/api/admin/stats") {
    return HandleStats(request);
  }
  if (path == "/api/admin/overview") {
    return HandleOverview(request);
  }
  if (!ExtractDisconnectTransmissionId(path).empty()) {
    return HandleDisconnect(request);
  }

  return ErrorResponse(404, "not_found");
}

AdminHttpResponse AdminController::HandleRuntimeSettings(const AdminHttpRequest& request, bool preview) {
  if (!runtime_settings_) return ErrorResponse(503, "settings_unavailable");
  if (request.method == "GET" && !preview)
    return JsonResponse(200, runtime_settings_->Current()->groups);
  if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
  const auto token = AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
  if (!auth_->ValidateCsrf(token, request.csrf_token)) return ErrorResponse(403, "invalid_csrf");
  if (request.content_type != "application/json" &&
      request.content_type != "application/json; charset=utf-8") return ErrorResponse(415, "json_required");
  const auto body = json::parse(request.body, nullptr, false);
  if (preview) {
    if (!body.is_object() || !body.contains("offline_days") ||
        !body.at("offline_days").is_number_integer() || body.at("offline_days") < 1 ||
        body.at("offline_days") > 3650) return ErrorResponse(400, "invalid_settings");
    const auto days = body.at("offline_days").get<int>();
    const auto revision = runtime_settings_->Current()->groups.at("retention").at("revision").get<std::string>();
    const auto count = db_->CountExpiredDevices(days);
    auth_->RecordRetentionPreview(token, days, revision);
    return JsonResponse(200, {{"devices", count}});
  }
  if (!apply_settings_) return ErrorResponse(503, "settings_unavailable");
  if (body.contains("confirmed_offline_days")) {
    if (!body.at("confirmed_offline_days").is_number_integer() ||
        !body.contains("expected") || !body.at("expected").is_string() ||
        !auth_->HasRetentionPreview(token, body.at("confirmed_offline_days").get<int>(),
                                    body.at("expected").get<std::string>()))
      return ErrorResponse(409, "retention_confirmation_required");
  }
  const auto result = runtime_settings_->Update(body, apply_settings_);
  return JsonResponse(result.first, result.second);
}

AdminHttpResponse AdminController::HandleCapacity(const AdminHttpRequest& request) {
  if (request.method == "GET") {
    json settings;
    AddCapacityFields(settings, request.capacity);
    const char* startup_source = has_environment_limit_ ? "environment" : "builtin";
    settings["limit_source"] = request.capacity.overridden ? "override" : startup_source;
    settings["admission_limits"] = nullptr;
    if (runtime_settings_) {
      const auto state = runtime_settings_->Current();
      for (const auto* key : {"max_handshakes", "source_handshake_concurrency",
                              "source_handshakes_per_minute", "auth_queue_capacity"})
        settings["admission_limits"][key] = state->values.at(key);
    }
    return JsonResponse(200, settings);
  }
  if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
  const auto token = AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
  if (!auth_->ValidateCsrf(token, request.csrf_token)) return ErrorResponse(403, "invalid_csrf");
  if (request.content_type != "application/json" &&
      request.content_type != "application/json; charset=utf-8") return ErrorResponse(415, "json_required");
  const auto body = json::parse(request.body, nullptr, false);
  if (!body.is_object() || !body.contains("max_connections")) return ErrorResponse(400, "invalid_capacity");
  const auto& value = body.at("max_connections");
  // JSON null explicitly clears the override. The environment default can
  // exceed the OS ceiling and is clamped the same way as on startup.
  int limit = 0;
  if (!value.is_null()) {
    if (!value.is_number_integer() || value < 1 || value > request.capacity.ceiling)
      return ErrorResponse(400, "invalid_capacity");
    limit = value.get<int>();
  }
  if (!db_ || !apply_connection_limit_ || !db_->WriteConnectionLimit(limit))
    return ErrorResponse(503, "capacity_unavailable");
  apply_connection_limit_(limit);
  const auto configured = limit ? static_cast<size_t>(limit) : request.capacity.environment;
  return JsonResponse(200, {{"ok", true}, {"limit_overridden", limit != 0},
                            {"configured_limit", configured},
                            {"connection_limit", std::min(configured, request.capacity.ceiling)}});
}

AdminHttpResponse AdminController::HandleRiskControl(const AdminHttpRequest& request) {
  if (!db_ || !auth_limiter_) return ErrorResponse(503, "risk_unavailable");
  const auto now = std::chrono::duration_cast<std::chrono::seconds>(
      std::chrono::system_clock::now().time_since_epoch()).count();
  if (request.method == "GET") {
    const auto rules = db_->RiskRules();
    if (!rules.is_array()) return ErrorResponse(503, "risk_unavailable");
    std::map<std::pair<std::string, std::string>, json> entries;
    const auto thresholds = auth_limiter_->Thresholds();
    auto entry = [&](const std::string& scope, const std::string& target) -> json& {
      auto& item = entries[{scope, target}];
      if (item.is_null()) item = {{"scope", scope}, {"target", target}, {"failures", 0},
          {"threshold", scope == "pair" ? thresholds.second : thresholds.first},
          {"retry_after", 0}, {"reset_after", 0}, {"manual", false}, {"reason", ""},
          {"operations", json::array()}, {"expires_at", 0}};
      return item;
    };
    for (const auto& state : auth_limiter_->Snapshot()) {
      const auto key = json::parse(state.target, nullptr, false);
      if (!key.is_array() || key.size() != (state.source ? 2 : 3)) continue;
      auto& item = entry(state.source ? key[0].get<std::string>() : "pair",
                         state.source ? key[1].get<std::string>() : state.target);
      item["source_scope"] = key[0]; item["source"] = key[1];
      if (!state.source) item["destination"] = key[2];
      item["failures"] = state.failures; item["threshold"] = state.threshold;
      item["retry_after"] = state.retry_after; item["reset_after"] = state.reset_after;
      for (const auto& [operation, name] : {
          std::pair{DeviceAuthLimiter::Operation::DeviceLogin, "device_login"},
          std::pair{DeviceAuthLimiter::Operation::RemoteConnection, "remote_connection"},
          std::pair{DeviceAuthLimiter::Operation::MemberQuery, "member_query"},
          std::pair{DeviceAuthLimiter::Operation::DeviceKeyBinding, "device_key_binding"}}) {
        if (state.operations & static_cast<uint8_t>(operation))
          item["operations"].push_back(name);
      }
    }
    for (const auto& rule : rules) {
      const int64_t remaining = rule.at("expires_at").get<int64_t>() - now;
      if (remaining <= 0) continue;
      auto& item = entry(rule.at("scope"), rule.at("target"));
      item["manual"] = true; item["reason"] = rule.at("reason");
      item["expires_at"] = rule.at("expires_at");
      item["retry_after"] = std::max<int64_t>(item["retry_after"].get<int64_t>(), remaining);
    }
    const auto params = ParseQueryParams(ResourceQuery(request.resource));
    const auto search = QueryStringParam(params, "search");
    const auto scope = QueryStringParam(params, "scope", "all");
    const auto kind = QueryStringParam(params, "kind", "all");
    if (search.size() > 128 || (scope != "all" && scope != "controller" && scope != "ip" && scope != "pair") ||
        (kind != "all" && kind != "manual" && kind != "auto"))
      return ErrorResponse(400, "invalid_request");
    std::vector<json> rows;
    size_t manual = 0, blocked = 0;
    for (auto& [key, item] : entries) {
      if ((scope != "all" && key.first != scope) || key.second.find(search) == std::string::npos ||
          (kind == "manual" && !item["manual"].get<bool>()) ||
          (kind == "auto" && item["manual"].get<bool>())) continue;
      manual += item["manual"].get<bool>(); blocked += item["retry_after"].get<int64_t>() > 0;
      rows.push_back(std::move(item));
    }
    std::sort(rows.begin(), rows.end(), [](const json& a, const json& b) {
      if (a["retry_after"] != b["retry_after"]) return a["retry_after"] > b["retry_after"];
      return std::make_pair(a["scope"].get<std::string>(), a["target"].get<std::string>()) <
             std::make_pair(b["scope"].get<std::string>(), b["target"].get<std::string>());
    });
    constexpr size_t limit = 50;
    const size_t offset = std::min(QuerySizeParam(params, "offset", 0, 40000),
        rows.empty() ? size_t(0) : ((rows.size() - 1) / limit) * limit);
    auto items = json::array();
    for (size_t i = offset; i < std::min(rows.size(), offset + limit); ++i)
      items.push_back(std::move(rows[i]));
    return JsonResponse(200, {{"items", items}, {"total", rows.size()}, {"offset", offset},
        {"limit", limit}, {"restricted", blocked}, {"manual", manual}});
  }
  if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
  const auto token = AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
  if (!auth_->ValidateCsrf(token, request.csrf_token)) return ErrorResponse(403, "invalid_csrf");
  if (request.content_type != "application/json" && request.content_type != "application/json; charset=utf-8")
    return ErrorResponse(415, "json_required");
  if (request.body.size() > 2048) return ErrorResponse(413, "request_too_large");
  const auto body = json::parse(request.body, nullptr, false);
  if (!body.is_object()) return ErrorResponse(400, "invalid_json");
  for (const auto* field : {"action", "scope", "target"})
    if (!body.contains(field) || !body[field].is_string()) return ErrorResponse(400, "invalid_request");
  const auto action = body["action"].get<std::string>(), scope = body["scope"].get<std::string>();
  auto target = body["target"].get<std::string>();
  if ((action != "restrict" && action != "clear") ||
      (scope != "controller" && scope != "ip" && !(scope == "pair" && action == "clear")) ||
      target.empty() || target.size() > (scope == "pair" ? 2048 : 128) ||
      target.find('\0') != std::string::npos)
    return ErrorResponse(400, "invalid_risk_target");
  if (scope == "ip" && !(action == "clear" && target == "unknown")) {
    asio::error_code error;
    auto address = asio::ip::make_address(target, error);
    if (error) return ErrorResponse(400, "invalid_risk_target");
    if (address.is_v6() && address.to_v6().is_v4_mapped())
      address = asio::ip::make_address_v4(asio::ip::v4_mapped, address.to_v6());
    target = address.to_string();
  } else if (action == "restrict" && scope == "controller" && (target.rfind("C-", 0) == 0 ||
      !std::all_of(target.begin(), target.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
               (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
      }))) return ErrorResponse(400, "invalid_risk_target");
  if (action == "clear") {
    if (scope == "pair") {
      const auto pair = json::parse(target, nullptr, false);
      if (!pair.is_array() || pair.size() != 3 ||
          !std::all_of(pair.begin(), pair.end(), [](const json& v) { return v.is_string(); }) ||
          (pair[0] != "controller" && pair[0] != "ip"))
        return ErrorResponse(400, "invalid_risk_target");
      target = pair.dump();
      auth_limiter_->Clear(false, target);
    } else {
      if (!db_->DeleteRiskRule(scope, target)) return ErrorResponse(503, "risk_unavailable");
      const auto source = json::array({scope, target});
      // Clearing a source also clears its per-destination records. Preserve
      // in-flight reservations through the limiter's generation checks.
      const auto source_key = source.dump();
      auth_limiter_->ClearMatching([&](bool is_source, const std::string& key) {
        if (is_source) return key == source_key;
        const auto pair = json::parse(key, nullptr, false);
        return pair.is_array() && pair.size() == 3 && pair[0] == source[0] && pair[1] == source[1];
      });
    }
  } else {
    if (!body.contains("duration_seconds") || !body["duration_seconds"].is_number_integer() ||
        body["duration_seconds"] < 60 || body["duration_seconds"] > 30 * 86400 ||
        !body.contains("reason") || !body["reason"].is_string())
      return ErrorResponse(400, "invalid_risk_rule");
    const auto reason = body["reason"].get<std::string>();
    if (reason.size() > 256 || reason.find('\0') != std::string::npos)
      return ErrorResponse(400, "invalid_risk_rule");
    if (!db_->SetRiskRule(scope, target, now + body["duration_seconds"].get<int>(), reason))
      return ErrorResponse(409, "risk_rule_not_saved");
  }
  LOG_INFO("Admin [{}] risk control [{}] scope [{}] target [{}]", auth_->Username(), action, scope, target);
  return JsonResponse(200, {{"ok", true}, {"target", target}});
}

AdminHttpResponse AdminController::HandleAdminPage() {
  if (!auth_ || !auth_->IsEnabled()) {
    return HtmlResponse(200, AdminDisabledHtml());
  }
  std::string body;
  if (!ReadAdminWebFile("index.html", &body)) {
    return HtmlResponse(
        500,
        "<!doctype html><html><head><meta charset=\"utf-8\"><title>CrossDesk "
        "Admin</title></head><body><h1>CrossDesk Admin</h1><p>Admin frontend "
        "assets were not found.</p></body></html>");
  }
  const std::string version = CROSSDESK_SERVER_VERSION;
  size_t version_pos = 0;
  while ((version_pos = body.find(kServerVersionPlaceholder, version_pos)) !=
         std::string::npos) {
    body.replace(version_pos, sizeof(kServerVersionPlaceholder) - 1,
                 version);
    version_pos += version.size();
  }
  return HtmlResponse(200, body);
}

AdminHttpResponse AdminController::HandleLogin(
    const AdminHttpRequest& request) {
  if (request.method != "POST") {
    return ErrorResponse(405, "method_not_allowed");
  }

  nlohmann::json body;
  try {
    body = nlohmann::json::parse(request.body);
  } catch (...) {
    return ErrorResponse(400, "invalid_json");
  }

  struct AdminPreauth {
    std::string session_token;
    std::chrono::steady_clock::time_point expires_at;
  };
  static std::mutex admin_preauth_mu;
  static std::unordered_map<std::string, AdminPreauth> admin_preauth_map;
  auto prune_admin_preauth = [&]() {
    const auto now = std::chrono::steady_clock::now();
    for (auto it = admin_preauth_map.begin(); it != admin_preauth_map.end();) {
      if (now > it->second.expires_at) it = admin_preauth_map.erase(it);
      else ++it;
    }
  };

  // Step 2: 2FA verification using preauth_token issued after Step 1 (user+pass+Turnstile)
  const std::string preauth_tok = body.value("preauth_token", "");
  if (!preauth_tok.empty()) {
    const std::string totp_code = body.value("totp_code", "");
    std::string sess_tok;
    {
      std::lock_guard<std::mutex> lk(admin_preauth_mu);
      prune_admin_preauth();
      auto it = admin_preauth_map.find(preauth_tok);
      if (it == admin_preauth_map.end()) {
        return ErrorResponse(401, "preauth_expired");
      }
      sess_tok = it->second.session_token;
    }
    if (!accounts_ || !accounts_->VerifyAdminTotp(totp_code)) {
      return JsonResponse(401, {{"ok", false},
                                {"requires_2fa", true},
                                {"preauth_token", preauth_tok},
                                {"error", "invalid_2fa_code"}});
    }
    {
      std::lock_guard<std::mutex> lk(admin_preauth_mu);
      admin_preauth_map.erase(preauth_tok);
    }
    AdminHttpResponse response = JsonResponse(200, {{"ok", true}});
    response.headers.push_back({"Set-Cookie", auth_->BuildSessionCookie(sess_tok)});
    return response;
  }

  if (!body.contains("username") || !body["username"].is_string() ||
      !body.contains("password") || !body["password"].is_string()) {
    return ErrorResponse(400, "invalid_json");
  }

  // Step 1: Validate Cloudflare Turnstile if enabled
  if (accounts_) {
    const auto b = accounts_->GetBrandingConfig();
    if (b.turnstile_enabled && !b.turnstile_site_key.empty() && !b.turnstile_secret_key.empty()) {
      const std::string ts_tok = body.value("turnstile_token", "");
      if (!AccountStore::VerifyTurnstileToken(b.turnstile_secret_key, ts_tok, request.source_address)) {
        return ErrorResponse(403, "turnstile_failed");
      }
    }
  }

  const auto result = auth_->Login(body["username"].get<std::string>(),
                                    body["password"].get<std::string>(),
                                    request.source_address);
  if (result.retry_after > 0) {
    auto response = JsonResponse(429, {{"ok", false},
                                       {"error", "too_many_login_attempts"},
                                       {"retry_after", result.retry_after}});
    response.headers.push_back({"Retry-After", std::to_string(result.retry_after)});
    return response;
  }
  if (!result.token.has_value()) {
    return ErrorResponse(401, "unauthorized");
  }

  // If Admin 2FA is active, hold session cookie behind a short-lived preauth_token for Step 2 slider
  if (accounts_ && accounts_->IsAdminTotpEnabled()) {
    const std::string totp_code = body.value("totp_code", "");
    if (totp_code.empty() || !accounts_->VerifyAdminTotp(totp_code)) {
      unsigned char rnd[24]{};
      RAND_bytes(rnd, sizeof(rnd));
      static constexpr char kHex[] = "0123456789abcdef";
      std::string new_tok;
      new_tok.reserve(48);
      for (unsigned char c : rnd) {
        new_tok.push_back(kHex[c >> 4]);
        new_tok.push_back(kHex[c & 0xF]);
      }
      {
        std::lock_guard<std::mutex> lk(admin_preauth_mu);
        prune_admin_preauth();
        admin_preauth_map[new_tok] = {*result.token,
                                      std::chrono::steady_clock::now() + std::chrono::minutes(5)};
      }
      return JsonResponse(200, {{"ok", false},
                                {"requires_2fa", true},
                                {"preauth_token", new_tok},
                                {"error", totp_code.empty() ? "2fa_required" : "invalid_2fa_code"}});
    }
  }

  AdminHttpResponse response = JsonResponse(200, {{"ok", true}});
  response.headers.push_back({"Set-Cookie", auth_->BuildSessionCookie(*result.token)});
  return response;
}

AdminHttpResponse AdminController::HandleLogout(
    const AdminHttpRequest& request) {
  if (request.method != "POST") {
    return ErrorResponse(405, "method_not_allowed");
  }

  std::string token = AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
  if (!token.empty()) {
    auth_->Logout(token);
  }

  AdminHttpResponse response = JsonResponse(200, {{"ok", true}});
  response.headers.push_back({"Set-Cookie", auth_->BuildExpiredCookie()});
  return response;
}

AdminHttpResponse AdminController::HandleStats(
    const AdminHttpRequest& request) {
  if (request.method != "GET") {
    return ErrorResponse(405, "method_not_allowed");
  }

  return JsonResponse(200, {{"stats", BuildAdminStats(request)}});
}

AdminHttpResponse AdminController::HandleOverview(
    const AdminHttpRequest& request) {
  if (request.method != "GET") {
    return ErrorResponse(405, "method_not_allowed");
  }

  auto params = ParseQueryParams(ResourceQuery(request.resource));
  size_t device_limit =
      QuerySizeParam(params, "device_limit", kDefaultPageLimit, kMaxPageLimit);
  size_t device_offset =
      QuerySizeParam(params, "device_offset", 0, static_cast<size_t>(-1));
  std::string device_search = QueryStringParam(params, "device_search");
  std::string device_filter =
      QueryStringParam(params, "device_filter", "online");
  std::string device_kind = NormalizeDeviceKind(
      QueryStringParam(params, "device_kind", "pc"));
  std::string device_platform = QueryStringParam(params, "device_platform");
  std::string device_version = QueryStringParam(params, "device_version");
  std::string device_sort =
      QueryStringParam(params, "device_sort", "status");
  std::string device_order =
      QueryStringParam(params, "device_order", "desc");
  size_t session_limit =
      QuerySizeParam(params, "session_limit", kDefaultPageLimit, kMaxPageLimit);
  size_t session_offset =
      QuerySizeParam(params, "session_offset", 0, static_cast<size_t>(-1));
  std::string session_search = QueryStringParam(params, "session_search");

  nlohmann::json devices = nlohmann::json::array();
  size_t devices_total = 0;
  nlohmann::json device_counts = {{"all", 0},
                                  {"online", 0},
                                  {"offline", 0},
                                  {"active", 0},
                                  {"web", 0},
                                  {"cli", 0}};
  nlohmann::json device_kind_counts = {
      {"pc", 0}, {"mobile", 0}, {"web", 0}, {"cli", 0}};
  DeviceClientFilterOptions client_filter_options;
  if (db_) {
    DevicePresenceCounts counts =
        db_->CountDevicePresenceByFilters(device_search, device_kind,
                                          device_platform, device_version);
    DevicePresenceCounts pc_counts =
        device_kind == "pc"
            ? counts
            : db_->CountDevicePresenceByFilters(device_search, "pc",
                                                device_platform, device_version);
    DevicePresenceCounts web_counts =
        device_kind == "web"
            ? counts
            : db_->CountDevicePresenceByFilters(device_search, "web",
                                                device_platform, device_version);
    DevicePresenceCounts mobile_counts =
        device_kind == "mobile"
            ? counts
            : db_->CountDevicePresenceByFilters(device_search, "mobile",
                                                device_platform, device_version);
    DevicePresenceCounts cli_counts =
        device_kind == "cli"
            ? counts
            : db_->CountDevicePresenceByFilters(device_search, "cli",
                                                device_platform, device_version);
    client_filter_options = db_->ListDeviceClientFilterOptions(device_kind);
    device_counts["all"] = counts.all;
    device_counts["online"] = counts.online;
    device_counts["offline"] = counts.offline;
    device_counts["active"] = counts.active;
    device_counts["web"] = web_counts.all;
    device_counts["cli"] = cli_counts.all;
    device_kind_counts["pc"] = pc_counts.all;
    device_kind_counts["mobile"] = mobile_counts.all;
    device_kind_counts["web"] = web_counts.all;
    device_kind_counts["cli"] = cli_counts.all;
    devices_total =
        static_cast<size_t>(CountForDeviceFilter(counts, device_filter));
    std::vector<OnlineDeviceInfo> device_rows = db_->ListDevicePresence(
        device_limit, device_offset, device_search, device_filter, device_sort,
        device_order, device_kind, device_platform, device_version);
    for (const auto& device : device_rows) {
      int64_t active_control_count = device.active_control_count;
      int64_t active_controlled_count = device.active_controlled_count;
      devices.push_back({{"id", device.device_id},
                         {"online", device.online},
                         {"kind", ClientKind(device)},
                         {"client_version", device.client_version},
                         {"client_platform", device.client_platform},
                         {"updated_at", device.updated_at},
                         {"last_online_at",
                          device.online ? 0 : device.updated_at},
                         {"online_since", device.online_since},
                         {"online_duration_seconds",
                          device.online_duration_seconds},
                         {"current_control_seconds",
                          device.current_control_seconds},
                         {"current_controlled_seconds",
                          device.current_controlled_seconds},
                         {"active_control_count", active_control_count},
                         {"active_controlled_count",
                          active_controlled_count},
                         {"active_control_targets",
                          device.active_control_targets},
                         {"active_controlled_by",
                          device.active_controlled_by},
                         {"control_routes", device.control_routes},
                         {"controlled_by_routes", device.controlled_by_routes},
                         {"active_session_count",
                          active_control_count +
                              active_controlled_count}});
    }
  }

  nlohmann::json sessions = nlohmann::json::array();
  size_t sessions_total = 0;
  if (db_) {
    sessions_total =
        static_cast<size_t>(db_->CountRemoteControlTransmissions(
            session_search));
    for (const auto& session : db_->ListRemoteControlSessions(
             session_limit, session_offset, session_search)) {
      size_t recovering = 0;
      if (recovery_) for (const auto& guest : session.guest_ids)
        if (recovery_->IsRecovering(session.transmission_id, guest)) ++recovering;
      sessions.push_back({{"transmission_id", session.transmission_id},
                          {"host_id", session.host_id},
                          {"guest_ids", session.guest_ids},
                          {"guest_routes", session.guest_routes},
                          {"participant_count", 1 + session.guest_ids.size()},
                          {"recovering_count", recovering},
                          {"active", recovering < session.guest_ids.size()}});
    }
  }
  if (sessions_total == 0 && transmission_) {
    for (const auto& snapshot : transmission_->GetTransmissionSnapshots(
             session_limit, session_offset, session_search, &sessions_total,
             true)) {
      sessions.push_back({{"transmission_id", snapshot.transmission_id},
                          {"host_id", snapshot.host_id},
                          {"guest_ids", snapshot.guest_ids},
                          {"participant_count", snapshot.participant_count},
                          {"active", snapshot.active}});
    }
  }

  nlohmann::json stats = BuildAdminStats(request);

  nlohmann::json devices_page = {{"limit", device_limit},
                                 {"offset", device_offset},
                                 {"total", devices_total},
                                 {"search", device_search},
                                 {"filter", device_filter},
                                 {"kind", device_kind},
                                 {"platform", device_platform},
                                 {"version", device_version},
                                 {"sort", device_sort},
                                 {"order", device_order}};
  nlohmann::json sessions_page = {{"limit", session_limit},
                                  {"offset", session_offset},
                                  {"total", sessions_total},
                                  {"search", session_search}};

  return JsonResponse(200, {{"stats", stats},
                            {"devices", devices},
                            {"devices_page", devices_page},
                            {"device_counts", device_counts},
                            {"device_kind_counts", device_kind_counts},
                            {"device_client_filters",
                             {{"platforms", client_filter_options.platforms},
                              {"versions", client_filter_options.versions}}},
                            {"sessions", sessions},
                            {"sessions_page", sessions_page}});
}

AdminHttpResponse AdminController::HandleAdminAsset(
    const AdminHttpRequest& request) {
  if (request.method != "GET") {
    return ErrorResponse(405, "method_not_allowed");
  }

  std::string file_name = AdminAssetNameFromPath(ResourcePath(request.resource));
  std::string body;
  if (file_name.empty() || !ReadAdminWebFile(file_name, &body)) {
    return ErrorResponse(404, "not_found");
  }

  AdminHttpResponse response;
  response.status = 200;
  response.content_type = AdminAssetContentType(file_name);
  response.headers.push_back({"Cache-Control", "public, max-age=3600"});
  response.body = std::move(body);
  return response;
}

AdminHttpResponse AdminController::HandleDisconnect(
    const AdminHttpRequest& request) {
  if (request.method != "POST") {
    return ErrorResponse(405, "method_not_allowed");
  }

  std::string transmission_id =
      ExtractDisconnectTransmissionId(request.resource);
  if (transmission_id.empty()) {
    return ErrorResponse(404, "not_found");
  }

  if (recovery_ && db_) {
    for (const auto& session : db_->ListRemoteControlSessions(10000, 0, transmission_id))
      if (session.transmission_id == transmission_id)
        for (const auto& guest : session.guest_ids)
          if (recovery_->IsRecovering(transmission_id, guest))
            return ErrorResponse(409, "session_recovering");
  }

  bool existed = false;
  if (transmission_) {
    auto snapshots = transmission_->GetTransmissionSnapshots();
    for (const auto& snapshot : snapshots) {
      if (snapshot.transmission_id != transmission_id) {
        continue;
      }
      existed = true;
      nlohmann::json message = {{"type", "admin_disconnect_transmission"},
                                {"transmission_id", transmission_id}};
      if (send_to_user_) {
        send_to_user_(snapshot.host_id, message);
        for (const auto& guest_id : snapshot.guest_ids) {
          send_to_user_(guest_id, message);
        }
      }
      break;
    }
    transmission_->DisconnectTransmission(transmission_id);
  }

  bool persisted = false;
  if (db_) {
    for (const auto& session : db_->ListRemoteControlSessions(
             static_cast<size_t>((std::numeric_limits<int>::max)()), 0,
             transmission_id)) {
      if (session.transmission_id == transmission_id) {
        persisted = true;
        break;
      }
    }
    if (persisted) {
      db_->EndRemoteControlTransmission(transmission_id);
    }
  }

  if (!existed && !persisted) {
    return JsonResponse(200, {{"ok", true}, {"already_closed", true}});
  }
  return JsonResponse(200, {{"ok", true}});
}

AdminHttpResponse AdminController::HandleAdmin2FA(
    const AdminHttpRequest& request) {
  if (!accounts_) return ErrorResponse(503, "accounts_unavailable");
  const std::string path = ResourcePath(request.resource);
  if (path == "/api/admin/2fa/status" && request.method == "GET") {
    return JsonResponse(200, {{"ok", true}, {"enabled", accounts_->IsAdminTotpEnabled()}});
  }
  if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
  const auto token = AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
  if (!auth_->ValidateCsrf(token, request.csrf_token)) {
    return ErrorResponse(403, "invalid_csrf");
  }
  if (path == "/api/admin/2fa/setup") {
    std::string err;
    auto info = accounts_->GenerateAdminTotpSetup(&err);
    if (!info) return ErrorResponse(500, err.empty() ? "setup_failed" : err);
    return JsonResponse(200, {{"ok", true},
                              {"secret", info->secret},
                              {"otpauth_uri", info->otpauth_uri},
                              {"issuer", info->issuer},
                              {"account_name", info->account_name}});
  }
  auto body = nlohmann::json::parse(request.body, nullptr, false);
  if (body.is_discarded() || !body.is_object()) return ErrorResponse(400, "invalid_json");
  if (path == "/api/admin/2fa/enable") {
    std::string err;
    if (!accounts_->EnableAdminTotp(body.value("secret", ""), body.value("code", ""), &err)) {
      return ErrorResponse(400, err.empty() ? "invalid_2fa_code" : err);
    }
    accounts_->RecordAuditLog("admin", "admin_2fa_enable", "admin", "Activó autenticación en dos pasos (2FA) para el Administrador");
    return JsonResponse(200, {{"ok", true}, {"enabled", true}});
  }
  if (path == "/api/admin/2fa/disable") {
    std::string err;
    if (!accounts_->DisableAdminTotp(body.value("code", ""), &err)) {
      return ErrorResponse(400, err.empty() ? "invalid_2fa_code" : err);
    }
    accounts_->RecordAuditLog("admin", "admin_2fa_disable", "admin", "Desactivó 2FA del Administrador");
    return JsonResponse(200, {{"ok", true}, {"enabled", false}});
  }
  return ErrorResponse(404, "not_found");
}

bool AdminController::IsAuthorized(const AdminHttpRequest& request) {
  if (!auth_) {
    return false;
  }
  std::string token = AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
  return auth_->ValidateSession(token);
}

nlohmann::json AdminController::BuildResources(
    const AdminConnectionCapacity& capacity) const {
  auto resources = sample_resources_();
  AddCapacityFields(resources, capacity);
  if (capacity.open_fds >= 0) resources["fd_open"] = capacity.open_fds;
  if (capacity.fd_limit >= 0) resources["fd_limit"] = capacity.fd_limit;
  resources["server_version"] = CROSSDESK_SERVER_VERSION;
  resources["process_uptime_seconds"] = std::chrono::duration_cast<std::chrono::seconds>(
      std::chrono::steady_clock::now() - started_at_).count();
  std::error_code ec;
  if (backups_) {
    const auto main_p = std::filesystem::path(backups_->MainDbPath());
    if (std::filesystem::is_regular_file(main_p, ec)) {
      resources["db_main_bytes"] = static_cast<uint64_t>(std::filesystem::file_size(main_p, ec));
    }
  }
  if (accounts_ && !accounts_->AccountsDbPath().empty()) {
    const auto acc_p = std::filesystem::path(accounts_->AccountsDbPath());
    if (std::filesystem::is_regular_file(acc_p, ec)) {
      resources["db_accounts_bytes"] = static_cast<uint64_t>(std::filesystem::file_size(acc_p, ec));
    }
  }
  return resources;
}

nlohmann::json AdminController::BuildAdminStats(const AdminHttpRequest& request) const {
  auto stats = BuildStats();
  if (sample_resources_) stats["resources"] = BuildResources(request.capacity);
  stats["daily_active_controllers"] = db_ ? db_->GetDailyControllerStats()
                                        : nlohmann::json(nullptr);
  return stats;
}

nlohmann::json AdminController::BuildStats() const {
  const auto now = std::chrono::steady_clock::now();
  if (!stats_cache_.is_null() && now - stats_cached_at_ < stats_ttl_)
    return stats_cache_;
  OnlineDurationStats duration_stats;
  if (db_) {
    duration_stats = db_->GetOnlineDurationStats();
  }
  // Keep the existing native-device total for clients of /api/stats. The
  // dashboard separates PCs and mobile clients using the reported platform,
  // which can arrive after login and is persisted across disconnects.
  const size_t online_device_count = presence_
      ? presence_->GetOnlineDeviceCount()
      : db_ ? static_cast<size_t>(db_->CountOnlineDevices()) : 0;
  const size_t online_mobile_client_count = db_
      ? static_cast<size_t>(db_->CountDevicePresence("", "online", "mobile"))
      : 0;
  const size_t online_web_client_count = presence_
      ? presence_->GetOnlineWebClientCount()
      : db_ ? static_cast<size_t>(db_->CountDevicePresence("", "online", "web")) : 0;
  const size_t online_cli_client_count = presence_
      ? presence_->GetOnlineCliClientCount()
      : db_ ? static_cast<size_t>(db_->CountDevicePresence("", "online", "cli")) : 0;
  size_t active_connection_count =
      transmission_ ? transmission_->GetActiveConnectionCount() : 0;
  if (db_) {
    active_connection_count = (std::max)(
        active_connection_count,
        static_cast<size_t>(db_->CountActiveRemoteControlConnections()));
  }

  stats_cached_at_ = now;
  stats_cache_ = {{"server_version", CROSSDESK_SERVER_VERSION},
          {"session_resume_version", 1},
          {"online_device_count", online_device_count},
          {"online_pc_client_count", online_device_count >= online_mobile_client_count
               ? online_device_count - online_mobile_client_count : 0},
          {"online_mobile_client_count", online_mobile_client_count},
          {"online_web_client_count", online_web_client_count},
          {"online_cli_client_count", online_cli_client_count},
          {"active_connection_count", active_connection_count},
          {"online_duration_seconds",
           duration_stats.current_online_seconds}};
  if (recovery_) {
    const auto status = recovery_->Status();
    const auto pending = status.value("recovering", 0);
    stats_cache_["recovering_connection_count"] = pending;
    stats_cache_["active_connection_count"] = active_connection_count >= size_t(pending)
        ? active_connection_count - pending : 0;
  }
  return stats_cache_;
}

AdminHttpResponse AdminController::HandleAccounts(
    const AdminHttpRequest& request) {
  if (!accounts_) return ErrorResponse(503, "accounts_unavailable");
  const std::string path = ResourcePath(request.resource);

  if (path == "/api/admin/accounts" && request.method == "GET") {
    nlohmann::json list = nlohmann::json::array();
    for (const auto& u : accounts_->ListAccounts()) {
      list.push_back({{"id", u.id},
                      {"username", u.username},
                      {"display_name", u.display_name},
                      {"active", u.active},
                      {"role", u.role},
                      {"totp_enabled", u.totp_enabled},
                      {"company_name", u.company_name},
                      {"plan_name", u.plan_name},
                      {"max_devices", u.max_devices},
                      {"expires_at", u.expires_at},
                      {"monthly_price_cents", u.monthly_price_cents},
                      {"notes", u.notes},
                      {"folder_count", u.folder_count},
                      {"device_count", u.device_count},
                      {"created_at", u.created_at},
                      {"updated_at", u.updated_at}});
    }
    return JsonResponse(200, {{"ok", true}, {"accounts", list}});
  }

  if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
  const auto token =
      AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
  if (!auth_->ValidateCsrf(token, request.csrf_token)) {
    return ErrorResponse(403, "invalid_csrf");
  }
  if (request.content_type.rfind("application/json", 0) != 0) {
    return ErrorResponse(415, "json_required");
  }

  auto body = nlohmann::json::parse(request.body, nullptr, false);
  if (body.is_discarded() || !body.is_object()) {
    return ErrorResponse(400, "invalid_json");
  }

  auto get_str = [&](const char* key) -> std::string {
    auto it = body.find(key);
    return (it != body.end() && it->is_string()) ? it->get<std::string>() : "";
  };

  if (path == "/api/admin/accounts") {
    AccountCommercialMeta meta;
    meta.company_name = get_str("company_name");
    meta.plan_name = get_str("plan_name");
    if (meta.plan_name.empty()) meta.plan_name = "Pro";
    meta.role = get_str("role");
    if (meta.role.empty()) meta.role = "technician";
    meta.max_devices = body.value("max_devices", int64_t{0});
    meta.expires_at = body.value("expires_at", int64_t{0});
    meta.monthly_price_cents = body.value("monthly_price_cents", int64_t{0});
    meta.notes = get_str("notes");
    std::string err;
    auto created = accounts_->CreateAccount(
        get_str("username"), get_str("display_name"), get_str("password"), &err, meta);
    if (!created) {
      int status = err == "username_exists" ? 409 : 400;
      return ErrorResponse(status, err.empty() ? "create_failed" : err);
    }
    accounts_->RecordAuditLog("admin", "account_create", created->username,
                              "Plan: " + created->plan_name +
                                  (created->company_name.empty() ? "" : (" · Empresa: " + created->company_name)));
    return JsonResponse(201, {{"ok", true},
                              {"account",
                               {{"id", created->id},
                                {"username", created->username},
                                {"display_name", created->display_name},
                                {"active", created->active},
                                {"role", created->role},
                                {"totp_enabled", created->totp_enabled},
                                {"company_name", created->company_name},
                                {"plan_name", created->plan_name},
                                {"max_devices", created->max_devices},
                                {"expires_at", created->expires_at},
                                {"monthly_price_cents", created->monthly_price_cents},
                                {"notes", created->notes},
                                {"folder_count", 0},
                                {"device_count", 0},
                                {"created_at", created->created_at},
                                {"updated_at", created->updated_at}}}});
  }

  const std::string prefix = "/api/admin/accounts/";
  if (path.rfind(prefix, 0) == 0) {
    std::string tail = path.substr(prefix.size());
    size_t slash = tail.find('/');
    if (slash == std::string::npos) return ErrorResponse(404, "not_found");
    std::string id_str = tail.substr(0, slash);
    std::string action = tail.substr(slash + 1);
    size_t parsed_id = 0;
    if (!ParseSize(id_str, &parsed_id) || parsed_id == 0) {
      return ErrorResponse(400, "invalid_id");
    }
    const int64_t user_id = static_cast<int64_t>(parsed_id);

    if (action == "update") {
      const bool active = body.value("active", true);
      std::optional<std::string> new_pw;
      std::string pw_str = get_str("password");
      if (!pw_str.empty()) new_pw = pw_str;
      std::optional<AccountCommercialMeta> meta;
      if (body.contains("company_name") || body.contains("plan_name") ||
          body.contains("role") || body.contains("max_devices") ||
          body.contains("expires_at") || body.contains("monthly_price_cents") ||
          body.contains("notes")) {
        AccountCommercialMeta m;
        m.company_name = get_str("company_name");
        m.plan_name = get_str("plan_name");
        if (m.plan_name.empty()) m.plan_name = "Pro";
        m.role = get_str("role");
        if (m.role.empty()) m.role = "technician";
        m.max_devices = body.value("max_devices", int64_t{0});
        m.expires_at = body.value("expires_at", int64_t{0});
        m.monthly_price_cents = body.value("monthly_price_cents", int64_t{0});
        m.notes = get_str("notes");
        meta = std::move(m);
      }
      std::string err;
      if (!accounts_->UpdateAccount(user_id, get_str("display_name"), active,
                                    new_pw, &err, meta)) {
        int status = err == "not_found" ? 404 : 400;
        return ErrorResponse(status, err.empty() ? "update_failed" : err);
      }
      accounts_->RecordAuditLog("admin", "account_update", "id:" + std::to_string(user_id),
                                active ? "Cuenta actualizada (activa)" : "Cuenta suspendida");
      return JsonResponse(200, {{"ok", true}});
    }

    if (action == "reset-2fa") {
      std::string err;
      if (!accounts_->ResetTotpAdmin(user_id, &err)) {
        int status = err == "not_found" ? 404 : 400;
        return ErrorResponse(status, err.empty() ? "reset_failed" : err);
      }
      accounts_->RecordAuditLog("admin", "account_reset_2fa", "id:" + std::to_string(user_id),
                                "Restableció 2FA (TOTP) de la cuenta");
      return JsonResponse(200, {{"ok", true}});
    }

    if (action == "delete") {
      std::string err;
      if (!accounts_->DeleteAccount(user_id, &err)) {
        int status = err == "not_found" ? 404 : 400;
        return ErrorResponse(status, err.empty() ? "delete_failed" : err);
      }
      accounts_->RecordAuditLog("admin", "account_delete", "id:" + std::to_string(user_id),
                                "Cuenta eliminada");
      return JsonResponse(200, {{"ok", true}});
    }
  }

  return ErrorResponse(404, "not_found");
}

AdminHttpResponse AdminController::HandleCommercial(
    const AdminHttpRequest& request) {
  if (request.method != "GET") return ErrorResponse(405, "method_not_allowed");
  if (!accounts_) return ErrorResponse(503, "accounts_unavailable");
  const auto s = accounts_->GetCommercialSummary();
  const auto logs = accounts_->ListAuditLogs(25);
  nlohmann::json audit_arr = nlohmann::json::array();
  for (const auto& e : logs) {
    audit_arr.push_back({{"id", e.id},
                         {"actor", e.actor},
                         {"action", e.action},
                         {"target", e.target},
                         {"detail", e.detail},
                         {"created_at", e.created_at}});
  }
  return JsonResponse(200,
                      {{"ok", true},
                       {"summary",
                        {{"total_accounts", s.total_accounts},
                         {"active_accounts", s.active_accounts},
                         {"suspended_accounts", s.suspended_accounts},
                         {"expired_accounts", s.expired_accounts},
                         {"expiring_7d_accounts", s.expiring_7d_accounts},
                         {"total_companies", s.total_companies},
                         {"total_folders", s.total_folders},
                         {"total_devices", s.total_devices},
                         {"active_sr_links", s.active_sr_links},
                         {"mrr_cents", s.mrr_cents},
                         {"plan_breakdown", s.plan_breakdown}}},
                       {"recent_audit", audit_arr}});
}

AdminHttpResponse AdminController::HandleBranding(
    const AdminHttpRequest& request) {
  if (!accounts_) return ErrorResponse(503, "accounts_unavailable");
  if (request.method == "GET") {
    const auto b = accounts_->GetBrandingConfig();
    return JsonResponse(200,
                        {{"ok", true},
                         {"branding",
                          {{"brand_name", b.brand_name},
                           {"tagline", b.tagline},
                           {"primary_color", b.primary_color},
                           {"accent_color", b.accent_color},
                           {"logo_url", b.logo_url},
                           {"app_icon_url", b.app_icon_url},
                           {"mascot_url", b.mascot_url},
                           {"show_mascot", b.show_mascot},
                           {"mascot_sprite_url", b.mascot_sprite_url},
                           {"mascot_sprite_frames", b.mascot_sprite_frames},
                           {"mascot_sprite_fps", b.mascot_sprite_fps},
                           {"login_title", b.login_title},
                           {"login_subtitle", b.login_subtitle},
                           {"login_bg_url", b.login_bg_url},
                           {"login_bg_opacity", b.login_bg_opacity},
                           {"admin_login_title", b.admin_login_title},
                           {"admin_login_subtitle", b.admin_login_subtitle},
                           {"admin_login_logo_url", b.admin_login_logo_url},
                           {"admin_login_bg_url", b.admin_login_bg_url},
                           {"admin_login_bg_opacity", b.admin_login_bg_opacity},
                           {"portal_login_title", b.portal_login_title},
                           {"portal_login_subtitle", b.portal_login_subtitle},
                           {"portal_login_logo_url", b.portal_login_logo_url},
                           {"portal_login_bg_url", b.portal_login_bg_url},
                           {"portal_login_bg_opacity", b.portal_login_bg_opacity},
                           {"turnstile_enabled", b.turnstile_enabled},
                           {"turnstile_site_key", b.turnstile_site_key},
                           {"turnstile_secret_configured", !b.turnstile_secret_key.empty()},
                           {"admin_totp_enabled", b.admin_totp_enabled},
                           {"support_email", b.support_email},
                           {"support_url", b.support_url},
                           {"download_win_url", b.download_win_url},
                           {"download_mac_url", b.download_mac_url},
                           {"footer_text", b.footer_text},
                           {"custom_domain", b.custom_domain},
                           {"guest_session_limit_seconds", b.guest_session_limit_seconds},
                           {"video_profile", b.video_profile},
                           {"video_codec", b.video_codec},
                           {"video_quality", b.video_quality},
                           {"video_fps", b.video_fps},
                           {"video_degradation", b.video_degradation},
                           {"video_direct_start_mbps", b.video_direct_start_mbps},
                           {"video_relay_start_mbps", b.video_relay_start_mbps},
                           {"video_max_bitrate_mbps", b.video_max_bitrate_mbps},
                           {"video_encoding_mode", b.video_encoding_mode},
                           {"updated_at", b.updated_at}}}});
  }
  if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
  const auto token =
      AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
  if (!auth_->ValidateCsrf(token, request.csrf_token)) {
    return ErrorResponse(403, "invalid_csrf");
  }
  if (request.content_type.rfind("application/json", 0) != 0) {
    return ErrorResponse(415, "json_required");
  }
  auto body = nlohmann::json::parse(request.body, nullptr, false);
  if (body.is_discarded() || !body.is_object()) {
    return ErrorResponse(400, "invalid_json");
  }
  BrandingConfig cfg;
  cfg.brand_name = body.value("brand_name", "Torobyte Remoto");
  cfg.tagline = body.value("tagline", "");
  cfg.primary_color = body.value("primary_color", "#0284c7");
  cfg.accent_color = body.value("accent_color", "#0b224b");
  cfg.logo_url = body.value("logo_url", "/assets/torobyte-logo.png");
  cfg.app_icon_url = body.value("app_icon_url", "");
  cfg.mascot_url = body.value("mascot_url", "");
  cfg.show_mascot = body.value("show_mascot", true);
  // Preserve existing sprite if mascot_url did not change; otherwise transcode WebM/MOV/APNG to RGBA sprite sheet
  {
    const auto prev_b = accounts_->GetBrandingConfig();
    if (!cfg.mascot_url.empty() && cfg.mascot_url == prev_b.mascot_url &&
        !prev_b.mascot_sprite_url.empty() && prev_b.mascot_sprite_frames > 1) {
      cfg.mascot_sprite_url = prev_b.mascot_sprite_url;
      cfg.mascot_sprite_frames = prev_b.mascot_sprite_frames;
      cfg.mascot_sprite_fps = prev_b.mascot_sprite_fps;
    } else if (!cfg.mascot_url.empty()) {
      auto b64_decode = [](const std::string& s) -> std::string {
        static constexpr int kDec[256] = {
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
            -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
            -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1};
        std::string out;
        out.reserve((s.size() * 3) / 4);
        int val = 0, valb = -8;
        for (unsigned char c : s) {
          int d = kDec[c];
          if (d == -1) continue;
          val = (val << 6) + d;
          valb += 6;
          if (valb >= 0) {
            out.push_back(static_cast<char>((val >> valb) & 0xFF));
            valb -= 8;
          }
        }
        return out;
      };
      auto b64_encode = [](const std::string& in) -> std::string {
        static constexpr char kEnc[] =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve(((in.size() + 2) / 3) * 4);
        int val = 0, valb = -6;
        for (unsigned char c : in) {
          val = (val << 8) + c;
          valb += 8;
          while (valb >= 0) {
            out.push_back(kEnc[(val >> valb) & 0x3F]);
            valb -= 6;
          }
        }
        if (valb > -6) out.push_back(kEnc[((val << 8) >> (valb + 8)) & 0x3F]);
        while (out.size() % 4) out.push_back('=');
        return out;
      };
      const bool is_webm = cfg.mascot_url.rfind("data:video/webm", 0) == 0;
      const bool is_mov = cfg.mascot_url.rfind("data:video/quicktime", 0) == 0 ||
                          cfg.mascot_url.rfind("data:video/mp4", 0) == 0;
      const bool is_apng_mime = cfg.mascot_url.rfind("data:image/apng", 0) == 0;
      const bool is_png_mime = cfg.mascot_url.rfind("data:image/png", 0) == 0;
      const auto b64_pos = cfg.mascot_url.find(";base64,");
      if ((is_webm || is_mov || is_apng_mime || is_png_mime) && b64_pos != std::string::npos) {
        const std::string raw = b64_decode(cfg.mascot_url.substr(b64_pos + 8));
        bool needs_ffmpeg = is_webm || is_mov || is_apng_mime;
        // Detect APNG disguised as image/png by checking for the PNG 'acTL' chunk
        if (!needs_ffmpeg && is_png_mime && raw.size() > 64) {
          if (raw.find("acTL") != std::string::npos) needs_ffmpeg = true;
        }
        if (needs_ffmpeg && raw.size() > 64) {
          const std::string ext = is_webm ? ".webm" : (is_mov ? ".mov" : ".png");
          const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
          const std::filesystem::path tmpdir =
              std::filesystem::temp_directory_path() / ("tb_mascot_" + std::to_string(ts));
          std::error_code ec;
          std::filesystem::create_directories(tmpdir, ec);
          const auto in_file = tmpdir / ("in" + ext);
          {
            std::ofstream fout(in_file, std::ios::binary | std::ios::trunc);
            fout.write(raw.data(), static_cast<std::streamsize>(raw.size()));
          }
          std::string dec_flag;
          if (is_webm) {
            std::string probe_cmd = "ffprobe -v error -select_streams v:0 -show_entries stream=codec_name -of default=nw=1:nk=1 \"" +
                                    in_file.string() + "\" 2>/dev/null";
            FILE* pf = popen(probe_cmd.c_str(), "r");
            if (pf) {
              char cbuf[64]{};
              if (fgets(cbuf, sizeof(cbuf), pf)) {
                std::string cname(cbuf);
                if (cname.find("vp9") != std::string::npos) dec_flag = "-c:v libvpx-vp9 ";
                else if (cname.find("vp8") != std::string::npos) dec_flag = "-c:v libvpx ";
              }
              pclose(pf);
            }
          }
          const std::string extract_cmd =
              "ffmpeg -y -v error " + dec_flag + "-i \"" + in_file.string() +
              "\" -vf \"fps=15,scale=220:220:force_original_aspect_ratio=decrease:flags=lanczos,format=rgba\" "
              "-frames:v 90 \"" + (tmpdir / "f_%03d.png").string() + "\" 2>/dev/null";
          (void)std::system(extract_cmd.c_str());
          int n_frames = 0;
          for (int i = 1; i <= 90; ++i) {
            char fname[32];
            std::snprintf(fname, sizeof(fname), "f_%03d.png", i);
            if (std::filesystem::exists(tmpdir / fname, ec)) n_frames = i;
            else break;
          }
          if (n_frames > 1) {
            const auto sheet_file = tmpdir / "sheet.png";
            const std::string tile_cmd =
                "ffmpeg -y -v error -framerate 15 -i \"" + (tmpdir / "f_%03d.png").string() +
                "\" -filter_complex \"tile=1x" + std::to_string(n_frames) +
                "\" -frames:v 1 -pix_fmt rgba \"" + sheet_file.string() + "\" 2>/dev/null";
            (void)std::system(tile_cmd.c_str());
            std::ifstream sin(sheet_file, std::ios::binary);
            if (sin) {
              std::string sbytes((std::istreambuf_iterator<char>(sin)),
                                 std::istreambuf_iterator<char>());
              if (sbytes.size() > 64) {
                cfg.mascot_sprite_url = "data:image/png;base64," + b64_encode(sbytes);
                cfg.mascot_sprite_frames = n_frames;
                cfg.mascot_sprite_fps = 15;
              }
            }
          }
          std::filesystem::remove_all(tmpdir, ec);
        }
      }
    }
  }
  cfg.support_email = body.value("support_email", "");
  cfg.support_url = body.value("support_url", "");
  cfg.download_win_url = body.value("download_win_url", "");
  cfg.download_mac_url = body.value("download_mac_url", "");
  cfg.footer_text = body.value("footer_text", "");
  cfg.custom_domain = body.value("custom_domain", "");
  cfg.guest_session_limit_seconds =
      std::clamp(body.value("guest_session_limit_seconds", 60), 0, 86400);
  cfg.video_profile = body.value("video_profile", "ultra");
  cfg.video_codec = body.value("video_codec", "h265");
  cfg.video_quality = std::clamp(body.value("video_quality", 2), 0, 2);
  cfg.video_fps = body.value("video_fps", 30) >= 50 ? 60 : 30;
  cfg.video_degradation = std::clamp(body.value("video_degradation", 1), 0, 2);
  cfg.video_direct_start_mbps = std::clamp(body.value("video_direct_start_mbps", 8), 1, 20);
  cfg.video_relay_start_mbps = std::clamp(body.value("video_relay_start_mbps", 5), 1, 15);
  cfg.video_max_bitrate_mbps = std::clamp(body.value("video_max_bitrate_mbps", 18), 0, 30);
  cfg.video_encoding_mode = body.value("video_encoding_mode", 1) != 0 ? 1 : 0;
  cfg.login_title = body.value("login_title", "");
  cfg.login_subtitle = body.value("login_subtitle", "");
  cfg.login_bg_url = body.value("login_bg_url", "");
  cfg.login_bg_opacity = std::clamp(body.value("login_bg_opacity", 35), 0, 100);
  cfg.admin_login_title = body.value("admin_login_title", "");
  cfg.admin_login_subtitle = body.value("admin_login_subtitle", "");
  cfg.admin_login_logo_url = body.value("admin_login_logo_url", "");
  cfg.admin_login_bg_url = body.value("admin_login_bg_url", "");
  cfg.admin_login_bg_opacity = std::clamp(body.value("admin_login_bg_opacity", 45), 0, 100);
  cfg.portal_login_title = body.value("portal_login_title", "");
  cfg.portal_login_subtitle = body.value("portal_login_subtitle", "");
  cfg.portal_login_logo_url = body.value("portal_login_logo_url", "");
  cfg.portal_login_bg_url = body.value("portal_login_bg_url", "");
  cfg.portal_login_bg_opacity = std::clamp(body.value("portal_login_bg_opacity", 45), 0, 100);
  cfg.turnstile_enabled = body.value("turnstile_enabled", false);
  cfg.turnstile_site_key = body.value("turnstile_site_key", "");
  {
    const std::string incoming_sec = body.value("turnstile_secret_key", "");
    if (!incoming_sec.empty()) {
      cfg.turnstile_secret_key = incoming_sec;
    } else {
      cfg.turnstile_secret_key = accounts_->GetBrandingConfig().turnstile_secret_key;
    }
  }
  std::string err;
  if (!accounts_->SaveBrandingConfig(cfg, &err)) {
    return ErrorResponse(400, err.empty() ? "save_failed" : err);
  }
  accounts_->RecordAuditLog(
      "admin", "branding_update", cfg.brand_name,
      "Actualizó marca blanca y políticas (límite sin técnico: " +
          (cfg.guest_session_limit_seconds == 0
               ? std::string("Ilimitado")
               : std::to_string(cfg.guest_session_limit_seconds) + "s") +
          ")");
  return JsonResponse(200, {{"ok", true}});
}

AdminHttpResponse AdminController::HandleAudit(
    const AdminHttpRequest& request) {
  if (request.method != "GET") return ErrorResponse(405, "method_not_allowed");
  if (!accounts_) return ErrorResponse(503, "accounts_unavailable");
  auto params = ParseQueryParams(ResourceQuery(request.resource));
  const size_t limit = QuerySizeParam(params, "limit", 100, 500);
  nlohmann::json arr = nlohmann::json::array();
  for (const auto& e : accounts_->ListAuditLogs(static_cast<int>(limit))) {
    arr.push_back({{"id", e.id},
                   {"actor", e.actor},
                   {"action", e.action},
                   {"target", e.target},
                   {"detail", e.detail},
                   {"created_at", e.created_at}});
  }
  return JsonResponse(200, {{"ok", true}, {"logs", arr}});
}

AdminHttpResponse AdminController::HandleAdminChangePassword(
    const AdminHttpRequest& request) {
  if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
  const auto token =
      AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
  if (!auth_->ValidateCsrf(token, request.csrf_token)) {
    return ErrorResponse(403, "invalid_csrf");
  }
  if (request.content_type.rfind("application/json", 0) != 0) {
    return ErrorResponse(415, "json_required");
  }
  auto body = nlohmann::json::parse(request.body, nullptr, false);
  if (body.is_discarded() || !body.is_object()) {
    return ErrorResponse(400, "invalid_json");
  }
  std::string current_pw = body.value("current_password", "");
  std::string new_pw = body.value("new_password", "");
  std::string err;
  if (!auth_->ChangePassword(token, current_pw, new_pw, &err)) {
    int status = err == "invalid_current_password" ? 403
               : err == "too_many_attempts"        ? 429
                                                   : 400;
    return ErrorResponse(status, err.empty() ? "change_password_failed" : err);
  }
  return JsonResponse(200, {{"ok", true}});
}

AdminHttpResponse AdminController::HandleBackups(
    const AdminHttpRequest& request) {
  if (!accounts_ || !backups_) return ErrorResponse(503, "backups_unavailable");
  const std::string path = ResourcePath(request.resource);

  if (path == "/api/admin/backups/config" && request.method == "GET") {
    const auto cfg = accounts_->GetBackupConfig();
    return JsonResponse(200,
                        {{"ok", true},
                         {"config",
                          {{"enabled", cfg.enabled},
                           {"protocol", cfg.protocol},
                           {"host", cfg.host},
                           {"port", cfg.port},
                           {"username", cfg.username},
                           {"has_password", cfg.has_password},
                           {"remote_dir", cfg.remote_dir},
                           {"schedule_hour", cfg.schedule_hour},
                           {"send_to_telegram", cfg.send_to_telegram},
                           {"send_to_email", cfg.send_to_email},
                           {"last_run_at", cfg.last_run_at},
                           {"last_status", cfg.last_status},
                           {"last_message", cfg.last_message},
                           {"last_filename", cfg.last_filename}}}});
  }

  if (path == "/api/admin/backups/download" && request.method == "GET") {
    std::string filename;
    std::string bytes;
    std::string err;
    if (!backups_->CreateArchiveBytes(&filename, &bytes, &err)) {
      return ErrorResponse(500, err.empty() ? "backup_failed" : err);
    }
    AdminHttpResponse resp;
    resp.status = 200;
    resp.content_type = "application/gzip";
    resp.headers.push_back({"Cache-Control", "no-store"});
    resp.headers.push_back(
        {"Content-Disposition", "attachment; filename=\"" + filename + "\""});
    resp.headers.push_back({"X-Content-Type-Options", "nosniff"});
    resp.body = std::move(bytes);
    return resp;
  }

  if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
  const auto token =
      AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
  if (!auth_->ValidateCsrf(token, request.csrf_token)) {
    return ErrorResponse(403, "invalid_csrf");
  }
  if (request.content_type.rfind("application/json", 0) != 0) {
    return ErrorResponse(415, "json_required");
  }

  if (path == "/api/admin/backups/config") {
    auto body = nlohmann::json::parse(request.body, nullptr, false);
    if (body.is_discarded() || !body.is_object()) {
      return ErrorResponse(400, "invalid_json");
    }
    BackupConfig cfg;
    cfg.enabled = body.value("enabled", false);
    cfg.protocol = body.value("protocol", "ftps");
    cfg.host = body.value("host", "");
    cfg.port = body.value("port", 21);
    cfg.username = body.value("username", "");
    cfg.password = body.value("password", "");
    cfg.remote_dir = body.value("remote_dir", "/torobyte-backups");
    cfg.schedule_hour = body.value("schedule_hour", 3);
    cfg.send_to_telegram = body.value("send_to_telegram", false);
    cfg.send_to_email = body.value("send_to_email", false);
    const bool keep_pw = body.value("keep_password", cfg.password.empty());
    std::string err;
    if (!accounts_->SaveBackupConfig(cfg, keep_pw, &err)) {
      return ErrorResponse(400, err.empty() ? "save_failed" : err);
    }
    return JsonResponse(200, {{"ok", true}});
  }

  if (path == "/api/admin/backups/run-ftp") {
    std::string filename;
    std::string err;
    if (!backups_->RunFtpBackupNow(&filename, &err)) {
      return JsonResponse(502, {{"ok", false},
                                {"error", "ftp_upload_failed"},
                                {"detail", err}});
    }
    return JsonResponse(200, {{"ok", true}, {"filename", filename}});
  }

  if (path == "/api/admin/backups/run-notify") {
    std::string filename, summary, err;
    if (!backups_->RunNotifyBackupNow(&filename, &summary, &err)) {
      return JsonResponse(502, {{"ok", false},
                                {"error", "notify_backup_failed"},
                                {"detail", err}});
    }
    return JsonResponse(200, {{"ok", true}, {"filename", filename}, {"summary", summary}});
  }

  return ErrorResponse(404, "not_found");
}

AdminHttpResponse AdminController::HandleSessionReports(
    const AdminHttpRequest& request) {
  if (!accounts_) return ErrorResponse(503, "accounts_unavailable");
  const std::string path = ResourcePath(request.resource);

  if ((path == "/api/admin/session-reports" ||
       path == "/api/admin/session-reports/export.csv") &&
      request.method == "GET") {
    auto params = ParseQueryParams(ResourceQuery(request.resource));
    SessionReportFilter f;
    auto parse_i64 = [&](const char* k) -> int64_t {
      auto it = params.find(k);
      if (it == params.end() || it->second.empty()) return 0;
      try {
        return std::stoll(it->second);
      } catch (...) {
        return 0;
      }
    };
    f.from_ts = parse_i64("from");
    f.to_ts = parse_i64("to");
    if (auto it = params.find("company"); it != params.end()) f.company_name = it->second;
    if (auto it = params.find("username"); it != params.end()) f.username = it->second;
    if (auto it = params.find("device_id"); it != params.end()) f.device_id = it->second;
    f.limit = static_cast<int>(QuerySizeParam(params, "limit", 300, 2000));
    const auto rows = accounts_->ListSessionReports(f);
    if (path == "/api/admin/session-reports/export.csv") {
      AdminHttpResponse resp;
      resp.status = 200;
      resp.content_type = "text/csv; charset=utf-8";
      resp.headers.push_back({"Cache-Control", "no-store"});
      resp.headers.push_back(
          {"Content-Disposition",
           "attachment; filename=\"torobyte-auditoria-sesiones.csv\""});
      resp.body = AccountStore::BuildSessionReportsCsv(rows);
      return resp;
    }
    nlohmann::json arr = nlohmann::json::array();
    int64_t total_secs = 0;
    int64_t csat_sum = 0;
    int csat_count = 0;
    for (const auto& r : rows) {
      total_secs += r.duration_seconds;
      if (r.csat_rating >= 1 && r.csat_rating <= 5) {
        csat_sum += r.csat_rating;
        ++csat_count;
      }
      arr.push_back({{"id", r.id},
                     {"session_uid", r.session_uid},
                     {"user_id", r.user_id},
                     {"username", r.username},
                     {"display_name", r.display_name},
                     {"company_name", r.company_name},
                     {"folder_name", r.folder_name},
                     {"device_id", r.device_id},
                     {"device_name", r.device_name},
                     {"source", r.source},
                     {"view_only", r.view_only},
                     {"started_at", r.started_at},
                     {"ended_at", r.ended_at},
                     {"duration_seconds", r.duration_seconds},
                     {"notes", r.notes},
                     {"status", r.status},
                     {"csat_rating", r.csat_rating},
                     {"csat_comment", r.csat_comment},
                     {"csat_at", r.csat_at}});
    }
    return JsonResponse(200, {{"ok", true},
                              {"sessions", arr},
                              {"total_count", static_cast<int64_t>(rows.size())},
                              {"total_duration_seconds", total_secs},
                              {"csat_count", csat_count},
                              {"csat_avg", csat_count > 0 ? (double(csat_sum) / double(csat_count)) : 0.0}});
  }

  // POST /api/admin/session-reports/<id>/notes
  const std::string prefix = "/api/admin/session-reports/";
  if (path.rfind(prefix, 0) == 0 && request.method == "POST") {
    const auto token = AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
    if (!auth_->ValidateCsrf(token, request.csrf_token)) {
      return ErrorResponse(403, "invalid_csrf");
    }
    std::string tail = path.substr(prefix.size());
    size_t slash = tail.find('/');
    if (slash == std::string::npos || tail.substr(slash + 1) != "notes") {
      return ErrorResponse(404, "not_found");
    }
    size_t parsed_id = 0;
    if (!ParseSize(tail.substr(0, slash), &parsed_id) || parsed_id == 0) {
      return ErrorResponse(400, "invalid_id");
    }
    auto body = nlohmann::json::parse(request.body, nullptr, false);
    if (body.is_discarded() || !body.is_object()) return ErrorResponse(400, "invalid_json");
    std::string err;
    if (!accounts_->UpdateSessionReportNotes(
            static_cast<int64_t>(parsed_id), 0, true,
            body.value("notes", std::string{}), &err)) {
      return ErrorResponse(err == "not_found" ? 404 : 400, err);
    }
    return JsonResponse(200, {{"ok", true}});
  }
  return ErrorResponse(404, "not_found");
}

AdminHttpResponse AdminController::HandleAlerts(
    const AdminHttpRequest& request) {
  if (!accounts_) return ErrorResponse(503, "accounts_unavailable");
  const std::string path = ResourcePath(request.resource);

  if (path == "/api/admin/alerts/config" && request.method == "GET") {
    const auto c = accounts_->GetAlertConfig();
    return JsonResponse(200,
                        {{"ok", true},
                         {"config",
                          {{"enabled", c.enabled},
                           {"check_interval_seconds", c.check_interval_seconds},
                           {"webhook_url", c.webhook_url},
                           {"has_telegram_token", c.has_telegram_token},
                           {"telegram_chat_id", c.telegram_chat_id},
                           {"smtp_host", c.smtp_host},
                           {"smtp_port", c.smtp_port},
                           {"smtp_user", c.smtp_user},
                           {"has_smtp_pass", c.has_smtp_pass},
                           {"smtp_from", c.smtp_from},
                           {"smtp_to", c.smtp_to},
                           {"notify_recovery", c.notify_recovery},
                           {"updated_at", c.updated_at}}}});
  }

  if (path == "/api/admin/alerts/events" && request.method == "GET") {
    auto params = ParseQueryParams(ResourceQuery(request.resource));
    const size_t limit = QuerySizeParam(params, "limit", 100, 500);
    const auto events = accounts_->ListAlertEvents(static_cast<int>(limit));
    const auto watches = accounts_->ListCriticalDevices();
    nlohmann::json ev_arr = nlohmann::json::array();
    for (const auto& e : events) {
      ev_arr.push_back({{"id", e.id},
                        {"device_id", e.device_id},
                        {"device_name", e.device_name},
                        {"company_name", e.company_name},
                        {"folder_name", e.folder_name},
                        {"event_type", e.event_type},
                        {"message", e.message},
                        {"channel_status", e.channel_status},
                        {"created_at", e.created_at}});
    }
    nlohmann::json w_arr = nlohmann::json::array();
    for (const auto& w : watches) {
      w_arr.push_back({{"device_row_id", w.device_row_id},
                       {"device_id", w.device_id},
                       {"device_name", w.device_name},
                       {"folder_name", w.folder_name},
                       {"owner_username", w.owner_username},
                       {"company_name", w.company_name},
                       {"alert_offline_minutes", w.alert_offline_minutes},
                       {"last_alert_state", w.last_alert_state},
                       {"online", presence_ ? presence_->IsOnline(w.device_id) : false}});
    }
    return JsonResponse(200, {{"ok", true},
                              {"events", ev_arr},
                              {"critical_devices", w_arr}});
  }

  if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
  const auto token = AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
  if (!auth_->ValidateCsrf(token, request.csrf_token)) {
    return ErrorResponse(403, "invalid_csrf");
  }
  if (request.content_type.rfind("application/json", 0) != 0) {
    return ErrorResponse(415, "json_required");
  }

  if (path == "/api/admin/alerts/config") {
    auto body = nlohmann::json::parse(request.body, nullptr, false);
    if (body.is_discarded() || !body.is_object()) {
      return ErrorResponse(400, "invalid_json");
    }
    AlertConfig cfg;
    cfg.enabled = body.value("enabled", false);
    cfg.check_interval_seconds = body.value("check_interval_seconds", 60);
    cfg.webhook_url = body.value("webhook_url", std::string{});
    cfg.telegram_bot_token = body.value("telegram_bot_token", std::string{});
    cfg.telegram_chat_id = body.value("telegram_chat_id", std::string{});
    cfg.smtp_host = body.value("smtp_host", std::string{});
    cfg.smtp_port = body.value("smtp_port", 465);
    cfg.smtp_user = body.value("smtp_user", std::string{});
    cfg.smtp_pass = body.value("smtp_pass", std::string{});
    cfg.smtp_from = body.value("smtp_from", std::string{});
    cfg.smtp_to = body.value("smtp_to", std::string{});
    cfg.notify_recovery = body.value("notify_recovery", true);
    const bool keep_tg = body.value("keep_telegram_token", cfg.telegram_bot_token.empty());
    const bool keep_smtp = body.value("keep_smtp_pass", cfg.smtp_pass.empty());
    std::string err;
    if (!accounts_->SaveAlertConfig(cfg, keep_tg, keep_smtp, &err)) {
      return ErrorResponse(400, err.empty() ? "save_failed" : err);
    }
    accounts_->RecordAuditLog("admin", "alerts_config_update", "monitoring",
                              cfg.enabled ? "Activó alertas de equipos críticos"
                                          : "Desactivó alertas de equipos críticos");
    return JsonResponse(200, {{"ok", true}});
  }

  if (path == "/api/admin/alerts/test") {
    if (!alerts_) return ErrorResponse(503, "alerts_unavailable");
    std::string summary;
    const bool ok = alerts_->SendTestAlert(&summary);
    return JsonResponse(200, {{"ok", ok}, {"summary", summary}});
  }

  if (path == "/api/admin/alerts/expiry-reminders") {
    if (!alerts_) return ErrorResponse(503, "alerts_unavailable");
    std::string summary;
    const int count = alerts_->SendExpiryRemindersNow(&summary);
    return JsonResponse(200, {{"ok", true}, {"sent", count}, {"summary", summary}});
  }

  return ErrorResponse(404, "not_found");
}

AdminHttpResponse AdminController::HandlePayments(
    const AdminHttpRequest& request) {
  if (!accounts_) return ErrorResponse(503, "accounts_unavailable");
  const std::string path = ResourcePath(request.resource);

  if (path == "/api/admin/payments/config" && request.method == "GET") {
    const auto c = accounts_->GetPaymentConfig();
    return JsonResponse(200, {{"ok", true},
                              {"config",
                               {{"provider", c.provider},
                                {"enabled", c.enabled},
                                {"public_key", c.public_key},
                                {"has_access_token", c.has_access_token},
                                {"has_webhook_secret", c.has_webhook_secret},
                                {"currency", c.currency},
                                {"plan_prices_json", c.plan_prices_json},
                                {"auto_activate", c.auto_activate},
                                {"updated_at", c.updated_at}}}});
  }

  if (path == "/api/admin/payments/orders" && request.method == "GET") {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& o : accounts_->ListPaymentOrders(0, 100)) {
      arr.push_back({{"id", o.id},
                     {"user_id", o.user_id},
                     {"username", o.username},
                     {"plan_name", o.plan_name},
                     {"amount_cents", o.amount_cents},
                     {"currency", o.currency},
                     {"provider", o.provider},
                     {"external_ref", o.external_ref},
                     {"status", o.status},
                     {"checkout_url", o.checkout_url},
                     {"created_at", o.created_at},
                     {"paid_at", o.paid_at}});
    }
    return JsonResponse(200, {{"ok", true}, {"orders", arr}});
  }

  if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
  const auto token = AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
  if (!auth_->ValidateCsrf(token, request.csrf_token)) {
    return ErrorResponse(403, "invalid_csrf");
  }
  if (request.content_type.rfind("application/json", 0) != 0) {
    return ErrorResponse(415, "json_required");
  }
  auto body = nlohmann::json::parse(request.body, nullptr, false);
  if (body.is_discarded() || !body.is_object()) return ErrorResponse(400, "invalid_json");

  if (path == "/api/admin/payments/config") {
    PaymentGatewayConfig cfg;
    cfg.provider = body.value("provider", std::string{"none"});
    cfg.enabled = body.value("enabled", false);
    cfg.public_key = body.value("public_key", std::string{});
    cfg.access_token = body.value("access_token", std::string{});
    cfg.webhook_secret = body.value("webhook_secret", std::string{});
    cfg.currency = body.value("currency", std::string{"CLP"});
    cfg.plan_prices_json = body.value("plan_prices_json", std::string{});
    cfg.auto_activate = body.value("auto_activate", true);
    const bool keep_at = body.value("keep_access_token", cfg.access_token.empty());
    const bool keep_ws = body.value("keep_webhook_secret", cfg.webhook_secret.empty());
    std::string err;
    if (!accounts_->SavePaymentConfig(cfg, keep_at, keep_ws, &err)) {
      return ErrorResponse(400, err.empty() ? "save_failed" : err);
    }
    accounts_->RecordAuditLog("admin", "payment_config_update", cfg.provider,
                              cfg.enabled ? ("Activó pasarela " + cfg.provider)
                                          : "Desactivó pasarela de pagos");
    return JsonResponse(200, {{"ok", true}});
  }

  if (path == "/api/admin/payments/mark-paid") {
    const std::string ref = body.value("external_ref", std::string{});
    std::string summary, err;
    if (!accounts_->CompletePaymentOrder(ref, &summary, &err)) {
      return ErrorResponse(400, err.empty() ? "mark_paid_failed" : err);
    }
    return JsonResponse(200, {{"ok", true}, {"summary", summary}});
  }

  return ErrorResponse(404, "not_found");
}

std::mutex AdminController::migration_mutex_;
std::string AdminController::migration_token_;
std::chrono::steady_clock::time_point AdminController::migration_token_expires_at_{};

bool AdminController::ValidateMigrationToken(const std::string& candidate,
                                             bool consume) {
  if (candidate.empty()) return false;
  std::lock_guard<std::mutex> lock(migration_mutex_);
  if (migration_token_.empty()) return false;
  if (std::chrono::steady_clock::now() > migration_token_expires_at_) {
    migration_token_.clear();
    return false;
  }
  if (candidate.size() != migration_token_.size()) return false;
  if (CRYPTO_memcmp(candidate.data(), migration_token_.data(),
                    migration_token_.size()) != 0) {
    return false;
  }
  if (consume) {
    migration_token_.clear();
  }
  return true;
}

AdminHttpResponse AdminController::HandleMigration(
    const AdminHttpRequest& request, bool token_only_route) {
  if (!backups_) return ErrorResponse(503, "backup_manager_unavailable");
  const std::string path = ResourcePath(request.resource);

  // Server-to-server token-authenticated endpoints (destination side)
  if (token_only_route) {
    if (path == "/api/admin/migrate/ping") {
      if (request.method != "GET") return ErrorResponse(405, "method_not_allowed");
      if (!ValidateMigrationToken(request.migration_token, false)) {
        return ErrorResponse(401, "invalid_or_expired_migration_token");
      }
      nlohmann::json res = sample_resources_ ? BuildResources(request.capacity)
                                             : nlohmann::json::object();
      return JsonResponse(200, {{"ok", true},
                                {"server_version", CROSSDESK_SERVER_VERSION},
                                {"hostname", res.value("hostname", std::string{})},
                                {"resources", res}});
    }
    if (path == "/api/admin/migrate/receive") {
      if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
      if (!ValidateMigrationToken(request.migration_token, false)) {
        return ErrorResponse(401, "invalid_or_expired_migration_token");
      }
      if (request.body.empty()) return ErrorResponse(400, "empty_archive");
      const bool include_admin_pw = request.include_admin_password != "0";
      MigrationApplyResult apply_res;
      if (!backups_->ApplyMigrationArchiveBytes(
              request.body, request.migration_sha256, include_admin_pw, &apply_res)) {
        return ErrorResponse(400, apply_res.error.empty() ? "apply_failed" : apply_res.error);
      }
      // Consume one-time token on successful apply.
      ValidateMigrationToken(request.migration_token, true);
      if (accounts_) {
        accounts_->RecordAuditLog("migration", "server_migration_received", "server",
                                  "Migración en caliente recibida y aplicada (" +
                                      std::to_string(apply_res.restored_files.size()) +
                                      " archivos)");
      }
      LOG_INFO("Hot server migration applied ({} files). Scheduling clean reload in 2s...",
               apply_res.restored_files.size());
      // Trigger clean process exit after response is flushed so Docker restarts
      // cleanly with all freshly migrated SQLite databases & vault keys loaded.
      std::thread([] {
        std::this_thread::sleep_for(std::chrono::seconds(2));
        std::fflush(nullptr);
        std::_Exit(0);
      }).detach();
      return JsonResponse(200, {{"ok", true},
                                {"restored_files", apply_res.restored_files},
                                {"backup_dir", apply_res.backup_dir},
                                {"restarting", true}});
    }
    return ErrorResponse(404, "not_found");
  }

  // Admin browser endpoints (authenticated by admin session)
  if (path == "/api/admin/migrate/status" && request.method == "GET") {
    bool active = false;
    int64_t expires_in = 0;
    std::string preview;
    {
      std::lock_guard<std::mutex> lock(migration_mutex_);
      const auto now = std::chrono::steady_clock::now();
      if (!migration_token_.empty() && now < migration_token_expires_at_) {
        active = true;
        expires_in = std::chrono::duration_cast<std::chrono::seconds>(
                         migration_token_expires_at_ - now)
                         .count();
        if (migration_token_.size() >= 12) {
          preview = migration_token_.substr(0, 8) + "…" +
                    migration_token_.substr(migration_token_.size() - 4);
        }
      } else {
        migration_token_.clear();
      }
    }
    nlohmann::json res = sample_resources_ ? BuildResources(request.capacity)
                                           : nlohmann::json::object();
    std::string public_addr;
    if (const char* ext_ip = std::getenv("EXTERNAL_IP"); ext_ip && *ext_ip) {
      public_addr = std::string(ext_ip);
    } else if (const char* host = std::getenv("COTURN_PUBLIC_HOST"); host && *host) {
      public_addr = std::string(host);
    }
    return JsonResponse(200, {{"ok", true},
                              {"token_active", active},
                              {"expires_in_seconds", expires_in},
                              {"token_preview", preview},
                              {"server_version", CROSSDESK_SERVER_VERSION},
                              {"hostname", res.value("hostname", std::string{})},
                              {"public_address", public_addr},
                              {"db_main_bytes", res.value("db_main_bytes", uint64_t(0))},
                              {"db_accounts_bytes", res.value("db_accounts_bytes", uint64_t(0))}});
  }

  if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
  const auto token = AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
  if (!auth_->ValidateCsrf(token, request.csrf_token)) {
    return ErrorResponse(403, "invalid_csrf");
  }

  // Manual backup archive upload & restore (binary .tar.gz, authenticated by admin session + CSRF)
  if (path == "/api/admin/migrate/import") {
    if (request.body.empty()) return ErrorResponse(400, "empty_archive");
    const bool include_admin_pw = request.include_admin_password != "0";
    MigrationApplyResult apply_res;
    if (!backups_->ApplyMigrationArchiveBytes(
            request.body, "", include_admin_pw, &apply_res)) {
      return ErrorResponse(400, apply_res.error.empty() ? "apply_failed" : apply_res.error);
    }
    if (accounts_) {
      accounts_->RecordAuditLog("admin", "server_backup_imported", "server",
                                "Respaldo manual importado y restaurado (" +
                                    std::to_string(apply_res.restored_files.size()) +
                                    " archivos)");
    }
    LOG_INFO("Manual backup archive imported ({} files). Scheduling clean reload in 2s...",
             apply_res.restored_files.size());
    std::thread([] {
      std::this_thread::sleep_for(std::chrono::seconds(2));
      std::fflush(nullptr);
      std::_Exit(0);
    }).detach();
    return JsonResponse(200, {{"ok", true},
                              {"restored_files", apply_res.restored_files},
                              {"backup_dir", apply_res.backup_dir},
                              {"restarting", true}});
  }

  if (request.content_type.rfind("application/json", 0) != 0) {
    return ErrorResponse(415, "json_required");
  }
  auto body = nlohmann::json::parse(request.body, nullptr, false);
  if (body.is_discarded() || !body.is_object()) {
    return ErrorResponse(400, "invalid_json");
  }

  if (path == "/api/admin/migrate/import-chunk") {
    const std::string upload_id = body.value("upload_id", std::string{});
    const int idx = body.value("idx", -1);
    const int total = body.value("total", 0);
    const std::string data_b64 = body.value("data", std::string{});
    const bool include_admin_pw = body.value("include_admin_password", true);
    if (upload_id.empty() || upload_id.size() > 64 || idx < 0 || total <= 0 || total > 1024 || idx >= total) {
      return ErrorResponse(400, "invalid_chunk_params");
    }
    static std::mutex s_imp_mu;
    static std::string s_imp_id;
    static std::vector<std::string> s_imp_chunks;
    static int s_imp_total = 0;
    static int s_imp_received = 0;
    std::string full_b64;
    {
      std::lock_guard<std::mutex> lk(s_imp_mu);
      if (idx == 0 || s_imp_id != upload_id || s_imp_total != total) {
        s_imp_id = upload_id;
        s_imp_total = total;
        s_imp_received = 0;
        s_imp_chunks.assign(static_cast<size_t>(total), std::string{});
      }
      if (s_imp_chunks[static_cast<size_t>(idx)].empty() && !data_b64.empty()) {
        s_imp_chunks[static_cast<size_t>(idx)] = data_b64;
        ++s_imp_received;
      }
      if (s_imp_received < s_imp_total) {
        return JsonResponse(200, {{"ok", true}, {"received", s_imp_received}, {"total", s_imp_total}, {"complete", false}});
      }
      size_t total_len = 0;
      for (const auto& c : s_imp_chunks) total_len += c.size();
      full_b64.reserve(total_len);
      for (const auto& c : s_imp_chunks) full_b64 += c;
      s_imp_chunks.clear();
      s_imp_total = 0;
      s_imp_received = 0;
    }
    static const int kDec[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1};
    std::string raw;
    raw.reserve((full_b64.size() * 3) / 4);
    int val = 0, valb = -8;
    for (unsigned char c : full_b64) {
      if (c >= 128 || kDec[c] == -1) continue;
      val = (val << 6) + kDec[c];
      valb += 6;
      if (valb >= 0) {
        raw.push_back(static_cast<char>((val >> valb) & 0xFF));
        valb -= 8;
      }
    }
    if (raw.empty()) return ErrorResponse(400, "empty_archive");
    MigrationApplyResult apply_res;
    if (!backups_->ApplyMigrationArchiveBytes(raw, "", include_admin_pw, &apply_res)) {
      return ErrorResponse(400, apply_res.error.empty() ? "apply_failed" : apply_res.error);
    }
    if (accounts_) {
      accounts_->RecordAuditLog("admin", "server_backup_imported", "server",
                                "Respaldo manual importado y restaurado (" +
                                    std::to_string(apply_res.restored_files.size()) +
                                    " archivos)");
    }
    LOG_INFO("Manual chunked backup imported ({} files). Scheduling clean reload in 2s...",
             apply_res.restored_files.size());
    std::thread([] {
      std::this_thread::sleep_for(std::chrono::seconds(2));
      std::fflush(nullptr);
      std::_Exit(0);
    }).detach();
    return JsonResponse(200, {{"ok", true},
                              {"complete", true},
                              {"restored_files", apply_res.restored_files},
                              {"backup_dir", apply_res.backup_dir},
                              {"restarting", true}});
  }

  if (path == "/api/admin/migrate/token") {
    if (body.value("revoke", false)) {
      std::lock_guard<std::mutex> lock(migration_mutex_);
      migration_token_.clear();
      return JsonResponse(200, {{"ok", true}, {"token_active", false}});
    }
    unsigned char rnd[32]{};
    if (RAND_bytes(rnd, sizeof(rnd)) != 1) {
      return ErrorResponse(500, "rng_failed");
    }
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (unsigned char b : rnd) oss << std::setw(2) << static_cast<unsigned int>(b);
    const std::string generated = oss.str();
    constexpr int kTtlSeconds = 1800;  // 30 minutes
    {
      std::lock_guard<std::mutex> lock(migration_mutex_);
      migration_token_ = generated;
      migration_token_expires_at_ =
          std::chrono::steady_clock::now() + std::chrono::seconds(kTtlSeconds);
    }
    if (accounts_) {
      accounts_->RecordAuditLog("admin", "migration_token_generated", "server",
                                "Generó token temporal de migración (30 min)");
    }
    return JsonResponse(200, {{"ok", true},
                              {"token", generated},
                              {"expires_in_seconds", kTtlSeconds}});
  }

  if (path == "/api/admin/migrate/test") {
    const std::string target_url = body.value("target_url", std::string{});
    const std::string mig_token = body.value("migration_token", std::string{});
    std::string remote_raw, err;
    if (!backups_->TestMigrationTarget(target_url, mig_token, &remote_raw, &err)) {
      return ErrorResponse(400, err.empty() ? "target_unreachable" : err);
    }
    auto remote_json = nlohmann::json::parse(remote_raw, nullptr, false);
    return JsonResponse(200, {{"ok", true},
                              {"normalized_url", BackupManager::NormalizeMigrationTargetUrl(target_url)},
                              {"target", remote_json.is_object() ? remote_json : nlohmann::json::object()}});
  }

  if (path == "/api/admin/migrate/push") {
    const std::string target_url = body.value("target_url", std::string{});
    const std::string mig_token = body.value("migration_token", std::string{});
    const bool include_admin_pw = body.value("include_admin_password", true);
    MigrationPushResult push_res;
    if (!backups_->PushMigrationToServer(target_url, mig_token, include_admin_pw, &push_res)) {
      if (accounts_) {
        accounts_->RecordAuditLog("admin", "server_migration_push_failed", target_url,
                                  push_res.error);
      }
      return ErrorResponse(400, push_res.error.empty() ? "migration_failed" : push_res.error);
    }
    if (accounts_) {
      accounts_->RecordAuditLog("admin", "server_migration_pushed",
                                BackupManager::NormalizeMigrationTargetUrl(target_url),
                                "Migración en caliente enviada (" +
                                    std::to_string(push_res.archive_bytes) +
                                    " bytes, SHA-256: " + push_res.sha256.substr(0, 12) + "...)");
    }
    auto remote_json = nlohmann::json::parse(push_res.remote_response, nullptr, false);
    return JsonResponse(200, {{"ok", true},
                              {"normalized_url", BackupManager::NormalizeMigrationTargetUrl(target_url)},
                              {"archive_bytes", push_res.archive_bytes},
                              {"sha256", push_res.sha256},
                              {"remote", remote_json.is_object() ? remote_json : nlohmann::json::object()}});
  }

  return ErrorResponse(404, "not_found");
}

AdminHttpResponse AdminController::JsonResponse(
    int status, const nlohmann::json& body) const {
  AdminHttpResponse response;
  response.status = status;
  response.content_type = JsonContentType();
  response.headers.push_back({"Cache-Control", "no-store"});
  response.headers.push_back({"X-Content-Type-Options", "nosniff"});
  response.body = body.dump();
  return response;
}

AdminHttpResponse AdminController::HtmlResponse(
    int status, const std::string& body) const {
  AdminHttpResponse response;
  response.status = status;
  response.content_type = "text/html; charset=utf-8";
  response.headers.push_back({"Cache-Control", "no-store"});
  response.headers.push_back({"Content-Security-Policy",
      "default-src 'self'; "
      "script-src 'self' https://challenges.cloudflare.com; "
      "frame-src 'self' https://challenges.cloudflare.com; "
      "connect-src 'self' https://challenges.cloudflare.com; "
      "style-src 'self' 'unsafe-inline'; "
      "img-src 'self' data: blob: https:; "
      "media-src 'self' data: blob: https:; "
      "frame-ancestors 'none'; base-uri 'none'; form-action 'self'"});
  response.headers.push_back({"Referrer-Policy", "no-referrer"});
  response.body = body;
  return response;
}

AdminHttpResponse AdminController::ErrorResponse(
    int status, const std::string& error) const {
  return JsonResponse(status, {{"ok", false}, {"error", error}});
}

AdminHttpResponse AdminController::HandleHostOps(
    const AdminHttpRequest& request) {
  namespace fs = std::filesystem;
  const char* dir = std::getenv("CROSSDESK_UPDATE_DIR");
  const fs::path root((dir && *dir) ? dir : "/run/crossdesk-update");
  const fs::path hb_path = root / "ops-heartbeat";
  const fs::path status_path = root / "ops-status.json";
  const fs::path req_path = root / "requests" / "ops-request.json";

  std::error_code ec;
  bool agent_online = false;
  const auto beat = fs::last_write_time(hb_path, ec);
  if (!ec && (fs::file_time_type::clock::now() - beat) <= std::chrono::seconds(25)) {
    agent_online = true;
  }

  nlohmann::json status_json = nlohmann::json::object();
  if (fs::is_regular_file(status_path, ec)) {
    std::ifstream in(status_path, std::ios::binary);
    if (in) {
      std::string raw((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
      auto parsed = nlohmann::json::parse(raw, nullptr, false);
      if (parsed.is_object()) status_json = std::move(parsed);
    }
  }

  const bool pending = fs::is_regular_file(req_path, ec);
  std::string default_domain;
  if (const char* h = std::getenv("COTURN_PUBLIC_HOST"); h && *h) {
    default_domain = h;
  }
  int default_port = 9099;
  if (const char* p = std::getenv("CROSSDESK_SERVER_PORT"); p && *p) {
    try {
      int parsed = std::stoi(p);
      if (parsed >= 1 && parsed <= 65535) default_port = parsed;
    } catch (...) {}
  }

  if (request.method == "GET") {
    return JsonResponse(200, {
        {"ok", true},
        {"agent_online", agent_online},
        {"pending", pending},
        {"default_domain", default_domain},
        {"default_port", default_port},
        {"server_version", CROSSDESK_SERVER_VERSION},
        {"status", status_json}
    });
  }

  if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
  const auto token = AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
  if (!auth_->ValidateCsrf(token, request.csrf_token)) {
    return ErrorResponse(403, "invalid_csrf");
  }
  if (request.content_type.rfind("application/json", 0) != 0) {
    return ErrorResponse(415, "json_required");
  }
  auto body = nlohmann::json::parse(request.body, nullptr, false);
  if (body.is_discarded() || !body.is_object()) {
    return ErrorResponse(400, "invalid_json");
  }
  if (!agent_online) {
    return ErrorResponse(503, "host_ops_agent_offline");
  }
  if (pending || status_json.value("phase", "") == "running") {
    return ErrorResponse(409, "host_ops_busy");
  }

  const std::string action = body.value("action", std::string{});
  nlohmann::json job;
  if (action == "update_server") {
    job = {{"action", "update_server"}};
  } else if (action == "renew_ssl") {
    std::string domain = body.value("domain", default_domain);
    std::string email = body.value("email", std::string{});
    // Strict domain allowlist: lowercase letters, digits, dots, hyphens
    while (!domain.empty() && std::isspace(static_cast<unsigned char>(domain.front()))) domain.erase(domain.begin());
    while (!domain.empty() && std::isspace(static_cast<unsigned char>(domain.back()))) domain.pop_back();
    for (char& c : domain) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    bool valid_domain = domain.size() >= 4 && domain.size() <= 253 &&
                        domain.find('.') != std::string::npos &&
                        domain.front() != '.' && domain.back() != '.' &&
                        domain.find("..") == std::string::npos;
    for (char c : domain) {
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) {
        valid_domain = false;
        break;
      }
    }
    if (!valid_domain) return ErrorResponse(400, "invalid_domain");
    if (email.empty()) email = "admin@" + domain;
    for (char c : email) {
      if (static_cast<unsigned char>(c) <= 0x20 || c == '"' || c == '\'' || c == ';' || c == '&' || c == '|' || c == '$' || c == '`') {
        return ErrorResponse(400, "invalid_email");
      }
    }
    job = {{"action", "renew_ssl"}, {"domain", domain}, {"email", email}};
  } else if (action == "update_network") {
    std::string domain = body.value("domain", default_domain);
    while (!domain.empty() && std::isspace(static_cast<unsigned char>(domain.front()))) domain.erase(domain.begin());
    while (!domain.empty() && std::isspace(static_cast<unsigned char>(domain.back()))) domain.pop_back();
    for (char& c : domain) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    bool valid_domain = domain.size() >= 4 && domain.size() <= 253 &&
                        domain.find('.') != std::string::npos &&
                        domain.front() != '.' && domain.back() != '.' &&
                        domain.find("..") == std::string::npos;
    for (char c : domain) {
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) {
        valid_domain = false;
        break;
      }
    }
    if (!valid_domain) return ErrorResponse(400, "invalid_domain");
    int port = body.value("port", default_port);
    if (port < 1024 || port > 65535 || port == 3478) {
      return ErrorResponse(400, "invalid_port");
    }
    const bool renew_ssl = body.value("renew_ssl", false);
    std::string email = body.value("email", std::string{});
    if (email.empty()) email = "admin@" + domain;
    for (char c : email) {
      if (static_cast<unsigned char>(c) <= 0x20 || c == '"' || c == '\'' || c == ';' || c == '&' || c == '|' || c == '$' || c == '`') {
        return ErrorResponse(400, "invalid_email");
      }
    }
    job = {{"action", "update_network"},
           {"domain", domain},
           {"port", port},
           {"renew_ssl", renew_ssl},
           {"email", email}};
  } else {
    return ErrorResponse(400, "invalid_action");
  }

  job["requested_at"] = std::chrono::duration_cast<std::chrono::seconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
  const fs::path tmp_path = root / "requests" / "ops-request.tmp";
  {
    std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
    if (!out) return ErrorResponse(500, "cannot_write_ops_request");
    out << job.dump();
    out.flush();
    if (!out.good()) return ErrorResponse(500, "cannot_write_ops_request");
  }
  fs::rename(tmp_path, req_path, ec);
  if (ec) {
    fs::remove(tmp_path, ec);
    return ErrorResponse(500, "cannot_queue_ops_request");
  }
  if (accounts_) {
    accounts_->RecordAuditLog("admin", "host_ops_" + action,
                              job.value("domain", std::string{"server"}),
                              action == "renew_ssl"
                                  ? ("Solicitó emisión/renovación Let's Encrypt para " + job.value("domain", ""))
                                  : (action == "update_network"
                                         ? ("Cambió dominio/puerto a " + job.value("domain", "") + ":" +
                                            std::to_string(job.value("port", 9099)) + " y actualizó firewall UFW")
                                         : "Solicitó actualización en línea del servidor y portal web"));
  }
  return JsonResponse(202, {{"ok", true}, {"queued", true}, {"action", action}});
}

AdminHttpResponse AdminController::HandleGlobalDevices(
    const AdminHttpRequest& request) {
  if (!accounts_) return ErrorResponse(503, "accounts_unavailable");
  if (request.method != "GET") return ErrorResponse(405, "method_not_allowed");
  const auto devices = accounts_->ListAllDevicesForAdmin();
  const auto tel_map = accounts_->GetAllTelemetryMap();
  nlohmann::json arr = nlohmann::json::array();
  int64_t online_count = 0;
  int64_t fav_count = 0;
  for (const auto& d : devices) {
    const bool online = presence_ ? presence_->IsOnline(d.device_id) : false;
    if (online) ++online_count;
    if (d.is_favorite) ++fav_count;
    nlohmann::json tel = nlohmann::json::object();
    auto it = tel_map.find(d.device_id);
    if (it != tel_map.end()) {
      const auto& t = it->second;
      double ram_pct = t.ram_total_mb > 0
                           ? (static_cast<double>(t.ram_used_mb) * 100.0 /
                              static_cast<double>(t.ram_total_mb))
                           : 0.0;
      double disk_pct = t.disk_total_gb > 0.0
                            ? (t.disk_used_gb * 100.0 / t.disk_total_gb)
                            : 0.0;
      tel = {{"os_name", t.os_name},
             {"os_version", t.os_version},
             {"hostname", t.hostname},
             {"logged_user", t.logged_user},
             {"app_version", t.app_version},
             {"ip_local", t.ip_local},
             {"mac_address", t.mac_address},
             {"cpu_percent", t.cpu_percent},
             {"ram_percent", ram_pct},
             {"disk_percent", disk_pct},
             {"updated_at", t.updated_at}};
    }
    arr.push_back({{"id", d.id},
                   {"folder_id", d.folder_id},
                   {"folder_name", d.folder_name},
                   {"owner_username", d.owner_username},
                   {"owner_display_name", d.owner_display_name},
                   {"company_name", d.company_name.empty() ? d.folder_name : d.company_name},
                   {"name", d.name},
                   {"device_id", d.device_id},
                   {"notes", d.notes},
                   {"has_password", d.has_password},
                   {"is_favorite", d.is_favorite},
                   {"is_critical", d.is_critical},
                   {"online", online},
                   {"updated_at", d.updated_at},
                   {"telemetry", tel}});
  }
  return JsonResponse(200, {{"ok", true},
                            {"total", static_cast<int64_t>(devices.size())},
                            {"online", online_count},
                            {"favorites", fav_count},
                            {"devices", arr}});
}

AdminHttpResponse AdminController::HandleGlobalSupportQueue(
    const AdminHttpRequest& request) {
  if (!accounts_) return ErrorResponse(503, "accounts_unavailable");
  const std::string path = ResourcePath(request.resource);
  if (request.method == "GET") {
    const auto items = accounts_->ListAllSupportQueueForAdmin(150);
    const auto users = accounts_->ListAccounts();
    std::map<int64_t, std::pair<std::string, std::string>> umap;
    for (const auto& u : users) {
      umap[u.id] = {u.display_name.empty() ? u.username : u.display_name, u.company_name};
    }
    nlohmann::json arr = nlohmann::json::array();
    int64_t waiting = 0, active = 0, done = 0;
    for (const auto& it : items) {
      if (it.status == "waiting") ++waiting;
      else if (it.status == "attending" || it.status == "active") ++active;
      else if (it.status == "done") ++done;
      std::string tech_name = it.slug;
      std::string company_name = it.slug;
      if (auto ui = umap.find(it.owner_user_id); ui != umap.end()) {
        tech_name = ui->second.first;
        if (!ui->second.second.empty()) company_name = ui->second.second;
      }
      arr.push_back({{"id", it.id},
                     {"owner_user_id", it.owner_user_id},
                     {"slug", it.slug},
                     {"technician_name", tech_name},
                     {"company_name", company_name},
                     {"client_name", it.client_name},
                     {"issue_text", it.client_problem},
                     {"device_id", it.device_id},
                     {"status", it.status},
                     {"created_at", it.created_at},
                     {"updated_at", it.attended_at}});
    }
    return JsonResponse(200, {{"ok", true},
                              {"total", static_cast<int64_t>(items.size())},
                              {"waiting", waiting},
                              {"active", active},
                              {"done", done},
                              {"items", arr}});
  }
  if (request.method == "POST") {
    const auto token =
        AdminAuth::ExtractCookie(request.cookie, kSessionCookieName);
    if (!auth_->ValidateCsrf(token, request.csrf_token)) {
      return ErrorResponse(403, "invalid_csrf");
    }
    auto body = nlohmann::json::parse(request.body, nullptr, false);
    if (!body.is_object()) return ErrorResponse(400, "invalid_json");
    const int64_t id = body.value("id", int64_t{0});
    const std::string status = body.value("status", std::string{});
    std::string err;
    if (id <= 0 || !accounts_->UpdateSupportQueueStatusAdmin(id, status, &err)) {
      return ErrorResponse(400, err.empty() ? "update_failed" : err);
    }
    return JsonResponse(200, {{"ok", true}});
  }
  return ErrorResponse(405, "method_not_allowed");
}
