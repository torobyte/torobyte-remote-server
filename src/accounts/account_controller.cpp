#include "account_controller.h"

#include <openssl/rand.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <nlohmann/json.hpp>
#include <random>
#include <sstream>
#include <vector>

namespace {

nlohmann::json SoporteRapidoProfileToJson(const SoporteRapidoProfile& p,
                                          const BrandingConfig* branding = nullptr) {
  std::string logo = p.logo_url;
  if (logo.empty() && branding) logo = branding->logo_url;
  return {
      {"slug", p.slug},
      {"token", p.token},
      {"enabled", p.enabled},
      {"module_name", p.module_name},
      {"window_title", p.window_title},
      {"title", p.title},
      {"welcome_message", p.welcome_message},
      {"accent_color", p.accent_color},
      {"bg_color", p.bg_color},
      {"text_color", p.text_color},
      {"logo_url", logo},
      {"target_folder_id", p.target_folder_id},
      {"target_folder_name", p.target_folder_name},
      {"auto_add_to_folder", p.auto_add_to_folder},
      {"allow_description", p.allow_description},
      {"allow_chat", p.allow_chat},
      {"show_csat", p.show_csat},
      {"disclaimer_enabled", p.disclaimer_enabled},
      {"disclaimer_text", p.disclaimer_text},
      {"website_url", p.website_url},
      {"technician_name", p.owner_display_name.empty() ? p.owner_username : p.owner_display_name},
      {"updated_at", p.updated_at},
  };
}

std::string RunCmdCapture(const std::string& cmd) {
  std::string out;
  FILE* pipe = popen(cmd.c_str(), "r");
  if (!pipe) return out;
  char buf[4096];
  while (size_t n = std::fread(buf, 1, sizeof(buf), pipe)) {
    out.append(buf, n);
  }
  pclose(pipe);
  return out;
}

std::string EnsureCachedPortableBinary(const std::string& os_key, bool force_refresh) {
  static std::mutex cache_mu;
  std::lock_guard<std::mutex> lock(cache_mu);
  namespace fs = std::filesystem;
  const fs::path cache_dir("/crossdesk-server/db/soporte-rapido");
  std::error_code ec;
  fs::create_directories(cache_dir, ec);

  std::string cache_filename;
  std::string asset_prefix;
  std::string asset_suffix;
  if (os_key == "mac-arm64") {
    cache_filename = "torobyte-soporte-rapido-macos-arm64.zip";
    asset_prefix = "torobyte-soporte-rapido-macos-arm64-";
    asset_suffix = ".zip";
  } else if (os_key == "mac-x64") {
    cache_filename = "torobyte-soporte-rapido-macos-x64.zip";
    asset_prefix = "torobyte-soporte-rapido-macos-x64-";
    asset_suffix = ".zip";
  } else {
    cache_filename = "torobyte-soporte-rapido-win-x64.zip";
    asset_prefix = "torobyte-soporte-rapido-win-x64-";
    asset_suffix = ".zip";
  }
  const fs::path cached = cache_dir / cache_filename;
  const std::time_t now = std::time(nullptr);
  if (!force_refresh && fs::exists(cached, ec) && fs::file_size(cached, ec) > 100000) {
    // Re-check GitHub Releases at most once every 2 hours
    auto ftime = fs::last_write_time(cached, ec);
    if (!ec) {
      auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
          ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
      const std::time_t mtime = std::chrono::system_clock::to_time_t(sctp);
      if (now - mtime < 7200) {
        return cached.string();
      }
    }
  }

  // Fetch latest GitHub releases list and pick newest release containing the portable asset
  const std::string gh_json = RunCmdCapture(
      "curl -fsSL --max-time 15 -H 'User-Agent: Torobyte-Server' "
      "'https://api.github.com/repos/torobyte/torobyte-remote/releases?per_page=10' 2>/dev/null");
  std::string dl_url;
  if (!gh_json.empty()) {
    auto rels = nlohmann::json::parse(gh_json, nullptr, false);
    if (rels.is_array()) {
      for (const auto& rel : rels) {
        if (!rel.is_object() || !rel.contains("assets") || !rel["assets"].is_array()) continue;
        for (const auto& asset : rel["assets"]) {
          const std::string name = asset.value("name", std::string{});
          const std::string url = asset.value("browser_download_url", std::string{});
          if (name.rfind(asset_prefix, 0) == 0 &&
              name.size() > asset_suffix.size() &&
              name.compare(name.size() - asset_suffix.size(), asset_suffix.size(), asset_suffix) == 0 &&
              url.rfind("https://", 0) == 0) {
            dl_url = url;
            break;
          }
        }
        if (!dl_url.empty()) break;
      }
    }
  }
  if (!dl_url.empty()) {
    const fs::path tmp_path = cache_dir / (cache_filename + ".tmp");
    const std::string cmd = "curl -fsSL --max-time 180 -o '" + tmp_path.string() +
                            "' '" + dl_url + "' 2>/dev/null";
    if (std::system(cmd.c_str()) == 0 && fs::exists(tmp_path, ec) &&
        fs::file_size(tmp_path, ec) > 100000) {
      fs::rename(tmp_path, cached, ec);
      if (!ec) return cached.string();
    }
    fs::remove(tmp_path, ec);
  }
  // Fallback to existing cached file even if stale
  if (fs::exists(cached, ec) && fs::file_size(cached, ec) > 100000) {
    return cached.string();
  }
  // Legacy path fallback for Windows
  if (os_key == "win") {
    for (const auto& legacy : {"/data/soporte-rapido/TorobyteSoporteRapido.exe",
                               "/crossdesk-server/db/soporte-rapido/TorobyteSoporteRapido.exe"}) {
      if (fs::exists(legacy, ec) && fs::file_size(legacy, ec) > 100000) {
        return legacy;
      }
    }
  }
  return "";
}

std::string StampMacZipWithConfig(const std::string& base_zip_path,
                                  const std::string& cfg_json_str) {
  namespace fs = std::filesystem;
  std::error_code ec;
  std::random_device rd;
  const fs::path work =
      fs::temp_directory_path(ec) / ("tbqs_" + std::to_string(std::time(nullptr)) + "_" + std::to_string(rd()));
  fs::create_directories(work, ec);
  const fs::path dst_zip = work / "out.zip";
  fs::copy_file(base_zip_path, dst_zip, fs::copy_options::overwrite_existing, ec);
  if (ec) {
    fs::remove_all(work, ec);
    return "";
  }
  // Place soporte_rapido.json NEXT TO Torobyte Soporte Rapido.app (not inside Contents/Resources)
  // so the .app bundle's macOS code signature remains 100% untouched and valid!
  {
    std::ofstream out(work / "soporte_rapido.json", std::ios::binary);
    out.write(cfg_json_str.data(), static_cast<std::streamsize>(cfg_json_str.size()));
  }
  const std::string cmd =
      "cd '" + work.string() +
      "' && zip -q out.zip soporte_rapido.json 2>/dev/null";
  std::string result;
  if (std::system(cmd.c_str()) == 0) {
    std::ifstream in(dst_zip, std::ios::binary);
    if (in) {
      result.assign((std::istreambuf_iterator<char>(in)),
                    std::istreambuf_iterator<char>());
    }
  }
  fs::remove_all(work, ec);
  return result;
}

std::string ResourcePath(const std::string& resource) {
  size_t q = resource.find('?');
  return q == std::string::npos ? resource : resource.substr(0, q);
}

std::string UrlDecodeParam(const std::string& raw) {
  std::string out;
  out.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    if (raw[i] == '+') {
      out.push_back(' ');
    } else if (raw[i] == '%' && i + 2 < raw.size()) {
      auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
      };
      int hi = hex(raw[i + 1]);
      int lo = hex(raw[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
      } else {
        out.push_back(raw[i]);
      }
    } else {
      out.push_back(raw[i]);
    }
  }
  return out;
}

std::map<std::string, std::string> ParseQuery(const std::string& resource) {
  std::map<std::string, std::string> out;
  size_t q = resource.find('?');
  if (q == std::string::npos) return out;
  std::string qs = resource.substr(q + 1);
  size_t pos = 0;
  while (pos < qs.size()) {
    size_t amp = qs.find('&', pos);
    std::string pair = amp == std::string::npos ? qs.substr(pos) : qs.substr(pos, amp - pos);
    size_t eq = pair.find('=');
    if (eq != std::string::npos) {
      out[UrlDecodeParam(pair.substr(0, eq))] = UrlDecodeParam(pair.substr(eq + 1));
    }
    if (amp == std::string::npos) break;
    pos = amp + 1;
  }
  return out;
}

nlohmann::json UserToJson(const AccountUser& u) {
  return {{"id", u.id},
          {"username", u.username},
          {"display_name", u.display_name},
          {"role", u.role},
          {"totp_enabled", u.totp_enabled},
          {"company_name", u.company_name},
          {"plan_name", u.plan_name},
          {"max_devices", u.max_devices},
          {"expires_at", u.expires_at}};
}

nlohmann::json TelemetryToJson(const DeviceTelemetryRecord& t) {
  return {{"device_id", t.device_id},
          {"hostname", t.hostname},
          {"os_name", t.os_name},
          {"os_version", t.os_version},
          {"app_version", t.app_version},
          {"cpu_percent", t.cpu_percent},
          {"ram_used_mb", t.ram_used_mb},
          {"ram_total_mb", t.ram_total_mb},
          {"disk_used_gb", t.disk_used_gb},
          {"disk_total_gb", t.disk_total_gb},
          {"uptime_seconds", t.uptime_seconds},
          {"logged_user", t.logged_user},
          {"ip_local", t.ip_local},
          {"mac_address", t.mac_address},
          {"subnet_broadcast", t.subnet_broadcast},
          {"updated_at", t.updated_at}};
}

nlohmann::json SessionReportToJson(const SessionReportRecord& r) {
  return {{"id", r.id},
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
          {"csat_at", r.csat_at}};
}

std::vector<std::string> SplitPath(const std::string& path) {
  std::vector<std::string> parts;
  size_t i = 0;
  while (i < path.size()) {
    while (i < path.size() && path[i] == '/') ++i;
    size_t start = i;
    while (i < path.size() && path[i] != '/') ++i;
    if (i > start) parts.push_back(path.substr(start, i - start));
  }
  return parts;
}

bool ParseInt64(const std::string& text, int64_t* out) {
  if (text.empty()) return false;
  for (unsigned char ch : text) {
    if (!std::isdigit(ch)) return false;
  }
  try {
    *out = std::stoll(text);
    return *out > 0;
  } catch (...) {
    return false;
  }
}

bool ParseJsonBody(const std::string& body, nlohmann::json* out) {
  auto parsed = nlohmann::json::parse(body, nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object()) return false;
  *out = std::move(parsed);
  return true;
}

std::string GetStr(const nlohmann::json& j, const char* key) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_string()) return "";
  return it->get<std::string>();
}

int64_t GetInt64(const nlohmann::json& j, const char* key, int64_t fallback = 0) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_number_integer()) return fallback;
  return it->get<int64_t>();
}

bool GetBool(const nlohmann::json& j, const char* key, bool fallback = false) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_boolean()) return fallback;
  return it->get<bool>();
}

int ErrorStatus(const std::string& err) {
  if (err == "forbidden") return 403;
  if (err == "not_found" || err == "user_not_found") return 404;
  if (err == "username_exists" || err == "duplicate_device_id") return 409;
  if (err == "db_error" || err == "hash_failed" || err == "token_failed")
    return 500;
  return 400;
}

}  // namespace

AccountController::AccountController(AccountStore* store,
                                     PresenceManager* presence)
    : store_(store), presence_(presence) {}

bool AccountController::IsAccountRoute(const std::string& resource) {
  const std::string path = ResourcePath(resource);
  return path == "/api/account" || path.rfind("/api/account/", 0) == 0;
}

std::string AccountController::ExtractBearerToken(const std::string& header) {
  const std::string prefix = "Bearer ";
  if (header.size() <= prefix.size()) return "";
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(header[i])) !=
        std::tolower(static_cast<unsigned char>(prefix[i]))) {
      return "";
    }
  }
  std::string token = header.substr(prefix.size());
  while (!token.empty() &&
         std::isspace(static_cast<unsigned char>(token.back()))) {
    token.pop_back();
  }
  return token;
}

AdminHttpResponse AccountController::JsonResponse(int status,
                                                  const nlohmann::json& body) {
  return {status,
          "application/json; charset=utf-8",
          {{"Cache-Control", "no-store"}, {"X-Content-Type-Options", "nosniff"}},
          body.dump()};
}

AdminHttpResponse AccountController::ErrorResponse(int status,
                                                   const std::string& error) {
  return JsonResponse(status, {{"error", error}});
}

bool AccountController::IsRateLimited(const std::string& source_ip) {
  std::lock_guard<std::mutex> lock(rate_limit_mutex_);
  auto it = login_failures_.find(source_ip);
  if (it == login_failures_.end()) return false;
  const auto now = std::chrono::steady_clock::now();
  if (now - it->second.window_start > std::chrono::minutes(5)) {
    login_failures_.erase(it);
    return false;
  }
  return it->second.count >= 15;
}

void AccountController::RecordLoginFailure(const std::string& source_ip) {
  std::lock_guard<std::mutex> lock(rate_limit_mutex_);
  const auto now = std::chrono::steady_clock::now();
  if (login_failures_.size() > 2048) login_failures_.clear();
  auto& entry = login_failures_[source_ip];
  if (entry.count == 0 ||
      now - entry.window_start > std::chrono::minutes(5)) {
    entry.count = 1;
    entry.window_start = now;
  } else {
    ++entry.count;
  }
}

void AccountController::ClearLoginFailures(const std::string& source_ip) {
  std::lock_guard<std::mutex> lock(rate_limit_mutex_);
  login_failures_.erase(source_ip);
}

AdminHttpResponse AccountController::Handle(const AdminHttpRequest& request) {
  if (!store_) return ErrorResponse(503, "accounts_unavailable");

  const std::string path = ResourcePath(request.resource);
  const auto parts = SplitPath(path);
  // Expect /api/account/...
  if (parts.size() < 3 || parts[0] != "api" || parts[1] != "account") {
    return ErrorResponse(404, "not_found");
  }

  // GET /api/account/version.json (public live version manifest from GitHub Releases)
  if (parts.size() == 3 && parts[2] == "version.json") {
    if (request.method != "GET") return ErrorResponse(405, "method_not_allowed");
    return HandleVersionJson();
  }

  // /api/account/call/... (WebRTC HD Audio/Video Call Room Signaling + Coturn ICE)
  if (parts.size() >= 4 && parts[2] == "call") {
    return HandleCallRoute(request, parts);
  }

  // POST /api/account/login (unauthenticated)
  if (parts.size() == 3 && parts[2] == "login") {
    if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
    if (IsRateLimited(request.source_address)) {
      return ErrorResponse(429, "too_many_attempts");
    }
    nlohmann::json body;
    if (!ParseJsonBody(request.body, &body)) {
      return ErrorResponse(400, "invalid_json");
    }
    struct TechPreauth {
      std::string username;
      std::string password;
      std::chrono::steady_clock::time_point expires_at;
    };
    static std::mutex preauth_mu;
    static std::unordered_map<std::string, TechPreauth> preauth_map;
    auto prune_preauth = [&]() {
      const auto now = std::chrono::steady_clock::now();
      for (auto it = preauth_map.begin(); it != preauth_map.end();) {
        if (now > it->second.expires_at) it = preauth_map.erase(it);
        else ++it;
      }
    };
    const std::string preauth_tok = GetStr(body, "preauth_token");
    std::string username = GetStr(body, "username");
    std::string password = GetStr(body, "password");
    const std::string totp_code = GetStr(body, "totp_code");
    const bool is_step2 = !preauth_tok.empty();
    if (is_step2) {
      std::lock_guard<std::mutex> lk(preauth_mu);
      prune_preauth();
      auto it = preauth_map.find(preauth_tok);
      if (it == preauth_map.end()) {
        return ErrorResponse(401, "preauth_expired");
      }
      username = it->second.username;
      password = it->second.password;
    } else if (GetStr(body, "source") == "web") {
      const auto b = store_->GetBrandingConfig();
      if (b.turnstile_enabled && !b.turnstile_site_key.empty() && !b.turnstile_secret_key.empty()) {
        const std::string ts_tok = GetStr(body, "turnstile_token");
        if (!AccountStore::VerifyTurnstileToken(b.turnstile_secret_key, ts_tok, request.source_address)) {
          return ErrorResponse(403, "turnstile_failed");
        }
      }
    }
    std::string err;
    auto result = store_->Login(username, password, &err, totp_code);
    if (!result) {
      if (err == "2fa_required") {
        std::string new_tok = preauth_tok;
        if (new_tok.empty()) {
          unsigned char rnd[24]{};
          RAND_bytes(rnd, sizeof(rnd));
          static constexpr char kHex[] = "0123456789abcdef";
          new_tok.reserve(48);
          for (unsigned char c : rnd) {
            new_tok.push_back(kHex[c >> 4]);
            new_tok.push_back(kHex[c & 0xF]);
          }
          std::lock_guard<std::mutex> lk(preauth_mu);
          prune_preauth();
          preauth_map[new_tok] = {username, password,
                                  std::chrono::steady_clock::now() + std::chrono::minutes(5)};
        }
        return JsonResponse(401, {{"ok", false},
                                  {"requires_2fa", true},
                                  {"preauth_token", new_tok},
                                  {"error", "2fa_required"}});
      }
      if (err == "invalid_2fa_code") {
        RecordLoginFailure(request.source_address);
        return JsonResponse(401, {{"ok", false},
                                  {"requires_2fa", true},
                                  {"preauth_token", preauth_tok},
                                  {"error", "invalid_2fa_code"}});
      }
      RecordLoginFailure(request.source_address);
      const int code = (err == "account_disabled" || err == "plan_expired") ? 403 : 401;
      return ErrorResponse(code, err.empty() ? "invalid_credentials" : err);
    }
    if (is_step2) {
      std::lock_guard<std::mutex> lk(preauth_mu);
      preauth_map.erase(preauth_tok);
    }
    ClearLoginFailures(request.source_address);
    store_->RecordAuditLog(result->user.username, "tech_login",
                           result->user.username, "Inicio de sesión de técnico");
    return JsonResponse(200,
                        {{"token", result->token},
                         {"user", UserToJson(result->user)}});
  }

  // GET /api/account/branding (public white-label configuration)
  if (parts.size() == 3 && parts[2] == "branding" && request.method == "GET") {
    const auto b = store_->GetBrandingConfig();
    return JsonResponse(200,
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
                         {"turnstile_enabled", b.turnstile_enabled && !b.turnstile_site_key.empty() && !b.turnstile_secret_key.empty()},
                         {"turnstile_site_key", b.turnstile_enabled ? b.turnstile_site_key : std::string{}},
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
                         {"updated_at", b.updated_at}});
  }

  // GET /api/account/branding/app-icon.png (raw PNG for desktop apps & GitHub Actions CI)
  if (parts.size() == 4 && parts[2] == "branding" && parts[3] == "app-icon.png" &&
      request.method == "GET") {
    const auto b = store_->GetBrandingConfig();
    const auto pos = b.app_icon_url.find(";base64,");
    if (b.app_icon_url.empty() || pos == std::string::npos) {
      return ErrorResponse(404, "no_custom_app_icon");
    }
    static constexpr int kDec[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1};
    const std::string b64 = b.app_icon_url.substr(pos + 8);
    std::string raw;
    raw.reserve((b64.size() * 3) / 4);
    int val = 0, valb = -8;
    for (unsigned char c : b64) {
      int d = kDec[c];
      if (d == -1) continue;
      val = (val << 6) + d;
      valb += 6;
      if (valb >= 0) {
        raw.push_back(static_cast<char>((val >> valb) & 0xFF));
        valb -= 8;
      }
    }
    if (raw.size() < 8) return ErrorResponse(404, "invalid_app_icon");
    AdminHttpResponse res;
    res.status = 200;
    res.content_type = "image/png";
    res.body = std::move(raw);
    return res;
  }

  // POST /api/account/sr/public/<slug>/queue (public Soporte Rápido waiting queue)
  if (parts.size() == 6 && parts[2] == "sr" && parts[3] == "public" &&
      parts[5] == "queue" && request.method == "POST") {
    nlohmann::json body;
    if (!ParseJsonBody(request.body, &body)) {
      return ErrorResponse(400, "invalid_json");
    }
    std::string err;
    auto item = store_->EnqueueSupportRequest(
        parts[4], GetStr(body, "client_name"), GetStr(body, "client_problem"),
        GetStr(body, "device_id"), &err);
    if (!item) return ErrorResponse(ErrorStatus(err), err.empty() ? "queue_failed" : err);
    return JsonResponse(201, {{"ok", true},
                              {"ticket",
                               {{"id", item->id},
                                {"client_name", item->client_name},
                                {"status", item->status},
                                {"created_at", item->created_at}}}});
  }

  // POST /api/account/csat/<session_uid> (public post-session satisfaction survey)
  if (parts.size() == 4 && parts[2] == "csat" && request.method == "POST") {
    nlohmann::json body;
    if (!ParseJsonBody(request.body, &body)) {
      return ErrorResponse(400, "invalid_json");
    }
    const int rating = static_cast<int>(GetInt64(body, "rating", 0));
    std::string err;
    if (!store_->SubmitSessionCsat(parts[3], rating, GetStr(body, "comment"), &err)) {
      return ErrorResponse(ErrorStatus(err), err.empty() ? "csat_failed" : err);
    }
    return JsonResponse(200, {{"ok", true}});
  }

  // POST /api/account/payments/webhook/<provider> (public payment gateway callback)
  if (parts.size() == 5 && parts[2] == "payments" && parts[3] == "webhook" &&
      request.method == "POST") {
    const auto pcfg = store_->GetPaymentConfig();
    if (!pcfg.enabled || !pcfg.auto_activate) {
      return ErrorResponse(403, "payments_disabled");
    }
    nlohmann::json body;
    if (!ParseJsonBody(request.body, &body)) {
      return ErrorResponse(400, "invalid_json");
    }
    if (!pcfg.webhook_secret.empty()) {
      const std::string supplied = GetStr(body, "secret");
      if (supplied != pcfg.webhook_secret &&
          request.authorization != ("Bearer " + pcfg.webhook_secret)) {
        return ErrorResponse(401, "invalid_webhook_secret");
      }
    }
    std::string ext_ref = GetStr(body, "external_ref");
    if (ext_ref.empty()) ext_ref = GetStr(body, "external_reference");
    if (ext_ref.empty()) ext_ref = GetStr(body, "commerceOrder");
    std::string summary, err;
    if (!store_->CompletePaymentOrder(ext_ref, &summary, &err)) {
      return ErrorResponse(ErrorStatus(err), err.empty() ? "webhook_failed" : err);
    }
    return JsonResponse(200, {{"ok", true}, {"summary", summary}});
  }

  // Soporte Rápido public routes:
  //   GET  /api/account/sr/public/<slug>
  //   POST /api/account/sr/checkin
  //   GET  /api/account/sr/download/<slug>?os=win|mac-arm64|mac-x64
  if (parts.size() >= 4 && parts[2] == "sr") {
    if (parts[3] == "public-by-code" && parts.size() == 5 && request.method == "GET") {
      auto prof = store_->FindSoporteRapidoByToken(parts[4]);
      if (!prof) return ErrorResponse(404, "not_found");
      const auto b = store_->GetBrandingConfig();
      return JsonResponse(200,
                          {{"profile", SoporteRapidoProfileToJson(*prof, &b)},
                           {"branding",
                            {{"brand_name", b.brand_name},
                             {"tagline", b.tagline},
                             {"primary_color", b.primary_color},
                             {"accent_color", b.accent_color},
                             {"logo_url", b.logo_url},
                             {"download_win_url", b.download_win_url},
                             {"download_mac_url", b.download_mac_url},
                             {"footer_text", b.footer_text}}}});
    }
    if (parts[3] == "public" && parts.size() == 5 && request.method == "GET") {
      auto prof = store_->FindSoporteRapidoBySlug(parts[4]);
      if (!prof) return ErrorResponse(404, "not_found");
      const auto b = store_->GetBrandingConfig();
      return JsonResponse(200,
                          {{"profile", SoporteRapidoProfileToJson(*prof, &b)},
                           {"branding",
                            {{"brand_name", b.brand_name},
                             {"tagline", b.tagline},
                             {"primary_color", b.primary_color},
                             {"accent_color", b.accent_color},
                             {"logo_url", b.logo_url},
                             {"download_win_url", b.download_win_url},
                             {"download_mac_url", b.download_mac_url},
                             {"footer_text", b.footer_text}}}});
    }
    if (parts[3] == "checkin" && parts.size() == 4 && request.method == "POST") {
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) {
        return ErrorResponse(400, "invalid_json");
      }
      std::string owner_name;
      std::string folder_name;
      std::string err;
      // QuickSupport devices must NEVER auto-authenticate without user consent:
      // omit password so connecting always sends an interactive access_request ("Permitir / Rechazar").
      const bool ok = store_->CheckinSoporteRapidoDevice(
          GetStr(body, "token"), GetStr(body, "device_id"),
          GetStr(body, "device_name"), "",
          GetStr(body, "platform"), GetStr(body, "description"),
          &owner_name, &folder_name, &err);
      if (!ok) {
        return ErrorResponse(err == "invalid_token" ? 403 : 400,
                             err.empty() ? "checkin_failed" : err);
      }
      store_->RecordAuditLog("soporte_rapido", "sr_checkin",
                             GetStr(body, "device_id"),
                             "Vinculado a QuickSupport de " + owner_name +
                                 (folder_name.empty() ? "" : " (" + folder_name + ")"));
      return JsonResponse(200, {{"ok", true},
                                {"technician_name", owner_name},
                                {"folder_name", folder_name}});
    }
    if (parts[3] == "download" && parts.size() == 5 && request.method == "GET") {
      auto prof = store_->FindSoporteRapidoBySlug(parts[4]);
      if (!prof) return ErrorResponse(404, "not_found");
      const auto q = ParseQuery(request.resource);
      const auto os_it = q.find("os");
      const std::string os_param = os_it != q.end() ? os_it->second : "";
      const auto ref_it = q.find("refresh");
      const bool force_refresh = (ref_it != q.end() && ref_it->second == "1");
      std::string os_key = "win";
      if (os_param == "mac-x64" || os_param == "macos-x64") {
        os_key = "mac-x64";
      } else if (os_param == "mac" || os_param == "mac-arm64" || os_param == "macos-arm64") {
        os_key = "mac-arm64";
      }
      const auto b = store_->GetBrandingConfig();
      const nlohmann::json cfg_json = {
          {"token", prof->token},
          {"slug", prof->slug},
          {"module_name", prof->module_name},
          {"window_title", prof->window_title},
          {"title", prof->title},
          {"welcome", prof->welcome_message},
          {"accent", prof->accent_color},
          {"bg_color", prof->bg_color},
          {"text_color", prof->text_color},
          {"website_url", prof->website_url},
          {"allow_description", prof->allow_description},
          {"allow_chat", prof->allow_chat},
          {"show_csat", prof->show_csat},
          {"disclaimer_enabled", prof->disclaimer_enabled},
          {"disclaimer_text", prof->disclaimer_text},
          {"technician", prof->owner_display_name.empty() ? prof->owner_username : prof->owner_display_name},
          {"brand", b.brand_name},
      };
      const std::string base_path = EnsureCachedPortableBinary(os_key, force_refresh);
      if (!base_path.empty()) {
        const std::string payload = cfg_json.dump();
        std::string stamped_zip = StampMacZipWithConfig(base_path, payload);
        if (!stamped_zip.empty()) {
          std::string code6 = prof->token;
          for (char& ch : code6) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
          if (code6.size() > 6) code6 = code6.substr(0, 6);
          AdminHttpResponse resp;
          resp.status = 200;
          resp.content_type = "application/zip";
          resp.headers.push_back({"Cache-Control", "no-store"});
          resp.headers.push_back(
              {"Content-Disposition",
               "attachment; filename=\"TorobyteQS-" + code6 + "-" + os_key + ".zip\""});
          resp.body = std::move(stamped_zip);
          return resp;
        }
      }
      // Fallback: return JSON config metadata so /sr/<slug> can inform the user or fallback.
      return JsonResponse(200, {{"ready", false}, {"os", os_key}, {"config", cfg_json}});
    }
    return ErrorResponse(404, "not_found");
  }

  // POST /api/account/chat/send and POST /api/account/chat/poll (device-to-device pre-connection chat, 15-day retention)
  if (parts.size() == 4 && parts[2] == "chat") {
    if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
    nlohmann::json body;
    if (!ParseJsonBody(request.body, &body)) {
      return ErrorResponse(400, "invalid_json");
    }
    if (parts[3] == "send") {
      std::string err;
      auto rec = store_->SendChatMessage(
          GetStr(body, "sender_id"), GetStr(body, "recipient_id"),
          GetStr(body, "sender_name"), GetStr(body, "text"), &err);
      if (!rec) {
        return ErrorResponse(400, err.empty() ? "send_failed" : err);
      }
      return JsonResponse(200,
                          {{"message",
                            {{"id", rec->id},
                             {"sender_id", rec->sender_id},
                             {"recipient_id", rec->recipient_id},
                             {"sender_name", rec->sender_name},
                             {"text", rec->text},
                             {"created_at", rec->created_at}}},
                           {"retention_days", 15}});
    }
    if (parts[3] == "poll") {
      const std::string my_id = GetStr(body, "my_id");
      const std::string peer_id = GetStr(body, "peer_id");
      const int64_t since_id =
          (body.contains("since_id") && body["since_id"].is_number_integer())
              ? body["since_id"].get<int64_t>()
              : 0;
      const auto msgs = store_->FetchChatMessages(my_id, peer_id, since_id, 200);
      nlohmann::json arr = nlohmann::json::array();
      for (const auto& m : msgs) {
        arr.push_back({{"id", m.id},
                       {"sender_id", m.sender_id},
                       {"recipient_id", m.recipient_id},
                       {"sender_name", m.sender_name},
                       {"text", m.text},
                       {"created_at", m.created_at}});
      }
      return JsonResponse(200, {{"messages", arr}, {"retention_days", 15}});
    }
    return ErrorResponse(404, "not_found");
  }

  // GET /api/account/telemetry/wait?device_id=<9digits>&timeout=20 (instant long-poll for real-time File Explorer & Shell)
  if (parts.size() == 4 && parts[2] == "telemetry" && parts[3] == "wait" &&
      request.method == "GET") {
    const auto q = ParseQuery(request.resource);
    const std::string dev9 = AccountStore::NormalizeDeviceId(
        q.count("device_id") ? q.at("device_id") : std::string{});
    if (dev9.size() != 9) return ErrorResponse(400, "invalid_device_id");
    int timeout_sec = 20;
    try {
      if (q.count("timeout") && !q.at("timeout").empty()) {
        timeout_sec = std::clamp(std::stoi(q.at("timeout")), 1, 25);
      }
    } catch (...) {}

    auto claim_json = [&]() -> nlohmann::json {
      const auto cmds = store_->ClaimPendingCommandsForDevice(dev9);
      nlohmann::json arr = nlohmann::json::array();
      for (const auto& c : cmds) {
        arr.push_back({{"id", c.id},
                       {"command_type", c.command_type},
                       {"command_arg", c.command_arg},
                       {"requested_by", c.requested_by}});
      }
      return arr;
    };

    nlohmann::json arr = claim_json();
    if (arr.empty() && !shutting_down_.load()) {
      std::unique_lock<std::mutex> lock(cmd_wait_mutex_);
      const uint64_t start_seq = cmd_wait_seq_[dev9];
      cmd_wait_cv_.wait_for(lock, std::chrono::seconds(timeout_sec), [&] {
        return shutting_down_.load() || cmd_wait_seq_[dev9] != start_seq;
      });
      lock.unlock();
      if (!shutting_down_.load()) arr = claim_json();
    }
    return JsonResponse(200, {{"ok", true}, {"commands", arr}});
  }

  // POST /api/account/telemetry & POST /api/account/telemetry/result (agent heartbeat + headless command execution)
  if (parts.size() >= 3 && parts[2] == "telemetry") {
    if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
    nlohmann::json body;
    if (!ParseJsonBody(request.body, &body)) {
      return ErrorResponse(400, "invalid_json");
    }
    if (parts.size() == 3) {
      DeviceTelemetryRecord rec;
      rec.device_id = GetStr(body, "device_id");
      rec.hostname = GetStr(body, "hostname");
      rec.os_name = GetStr(body, "os_name");
      rec.os_version = GetStr(body, "os_version");
      rec.app_version = GetStr(body, "app_version");
      rec.cpu_percent = body.value("cpu_percent", 0.0);
      rec.ram_used_mb = GetInt64(body, "ram_used_mb");
      rec.ram_total_mb = GetInt64(body, "ram_total_mb");
      rec.disk_used_gb = body.value("disk_used_gb", 0.0);
      rec.disk_total_gb = body.value("disk_total_gb", 0.0);
      rec.uptime_seconds = GetInt64(body, "uptime_seconds");
      rec.logged_user = GetStr(body, "logged_user");
      rec.ip_local = GetStr(body, "ip_local");
      rec.mac_address = GetStr(body, "mac_address");
      rec.subnet_broadcast = GetStr(body, "subnet_broadcast");
      std::string err;
      if (!store_->UpsertDeviceTelemetry(rec, &err)) {
        return ErrorResponse(400, err.empty() ? "telemetry_failed" : err);
      }
      const auto cmds = store_->ClaimPendingCommandsForDevice(rec.device_id);
      nlohmann::json cmd_arr = nlohmann::json::array();
      for (const auto& c : cmds) {
        cmd_arr.push_back({{"id", c.id},
                           {"command_type", c.command_type},
                           {"command_arg", c.command_arg},
                           {"requested_by", c.requested_by}});
      }
      return JsonResponse(200, {{"ok", true}, {"commands", cmd_arr}});
    }
    if (parts.size() == 4 && parts[3] == "result") {
      const int64_t cmd_id = GetInt64(body, "command_id");
      const std::string dev_id = GetStr(body, "device_id");
      const std::string st = GetStr(body, "status");
      const std::string out = GetStr(body, "output");
      const int exit_code = static_cast<int>(GetInt64(body, "exit_code"));
      std::string err;
      if (!store_->CompleteRemoteCommand(cmd_id, dev_id, st, out, exit_code, &err)) {
        return ErrorResponse(404, err.empty() ? "not_found" : err);
      }
      return JsonResponse(200, {{"ok", true}});
    }
    return ErrorResponse(404, "not_found");
  }

  // All remaining routes require Bearer authentication
  const std::string token = ExtractBearerToken(request.authorization);
  const auto user = store_->Authenticate(token);
  if (!user) return ErrorResponse(401, "unauthorized");

  // POST /api/account/logout
  if (parts.size() == 3 && parts[2] == "logout") {
    if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
    store_->Logout(token);
    return JsonResponse(200, {{"ok", true}});
  }

  // GET /api/account/me
  if (parts.size() == 3 && parts[2] == "me") {
    if (request.method != "GET") return ErrorResponse(405, "method_not_allowed");
    return JsonResponse(200, {{"user", UserToJson(*user)}});
  }

  // 2FA (TOTP) self-service routes:
  //   POST /api/account/2fa/setup
  //   POST /api/account/2fa/verify
  //   POST /api/account/2fa/disable
  if (parts.size() == 4 && parts[2] == "2fa") {
    if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
    if (parts[3] == "setup") {
      std::string err;
      auto setup = store_->GenerateTotpSetup(user->id, &err);
      if (!setup) return ErrorResponse(500, err.empty() ? "setup_failed" : err);
      return JsonResponse(200, {{"ok", true},
                                {"secret", setup->secret},
                                {"otpauth_uri", setup->otpauth_uri},
                                {"issuer", setup->issuer},
                                {"account_name", setup->account_name}});
    }
    nlohmann::json body;
    if (!ParseJsonBody(request.body, &body)) return ErrorResponse(400, "invalid_json");
    if (parts[3] == "verify") {
      std::string err;
      if (!store_->EnableTotp(user->id, GetStr(body, "secret"),
                              GetStr(body, "code"), &err)) {
        return ErrorResponse(400, err.empty() ? "invalid_2fa_code" : err);
      }
      store_->RecordAuditLog(user->username, "2fa_enabled", user->username,
                             "Activó autenticación en dos pasos (TOTP)");
      return JsonResponse(200, {{"ok", true}, {"totp_enabled", true}});
    }
    if (parts[3] == "disable") {
      std::string err;
      if (!store_->DisableTotp(user->id, GetStr(body, "password"),
                               GetStr(body, "code"), &err)) {
        return ErrorResponse(403, err.empty() ? "invalid_credentials" : err);
      }
      store_->RecordAuditLog(user->username, "2fa_disabled", user->username,
                             "Desactivó autenticación en dos pasos (TOTP)");
      return JsonResponse(200, {{"ok", true}, {"totp_enabled", false}});
    }
    return ErrorResponse(404, "not_found");
  }

  // Session Reports & Billing Audit routes:
  //   POST /api/account/sessions/start
  //   POST /api/account/sessions/end
  //   GET  /api/account/sessions
  //   GET  /api/account/sessions/export.csv
  //   POST /api/account/sessions/<id>/notes
  if (parts.size() >= 3 && parts[2] == "sessions") {
    if (parts.size() == 4 && parts[3] == "start" && request.method == "POST") {
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) return ErrorResponse(400, "invalid_json");
      std::string err;
      const bool force_view_only = (user->role == "viewer") || GetBool(body, "view_only", false);
      auto rec = store_->StartSessionReport(
          *user, GetStr(body, "device_id"), GetStr(body, "device_name"),
          GetStr(body, "folder_name"), GetStr(body, "source"), force_view_only,
          GetStr(body, "session_uid"), &err);
      if (!rec) return ErrorResponse(400, err.empty() ? "start_failed" : err);
      return JsonResponse(200, {{"ok", true}, {"session", SessionReportToJson(*rec)}});
    }
    if (parts.size() == 4 && parts[3] == "end" && request.method == "POST") {
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) return ErrorResponse(400, "invalid_json");
      std::string err;
      if (!store_->EndSessionReport(GetStr(body, "session_uid"), user->id,
                                    GetInt64(body, "duration_seconds"),
                                    GetStr(body, "notes"), &err)) {
        return ErrorResponse(ErrorStatus(err), err.empty() ? "end_failed" : err);
      }
      return JsonResponse(200, {{"ok", true}});
    }
    if ((parts.size() == 3 || (parts.size() == 4 && parts[3] == "export.csv")) &&
        request.method == "GET") {
      const auto q = ParseQuery(request.resource);
      SessionReportFilter f;
      auto get_q_i64 = [&](const char* k) -> int64_t {
        auto it = q.find(k);
        if (it == q.end()) return 0;
        int64_t v = 0;
        return ParseInt64(it->second, &v) ? v : 0;
      };
      f.from_ts = get_q_i64("from");
      f.to_ts = get_q_i64("to");
      if (auto it = q.find("company"); it != q.end()) f.company_name = it->second;
      if (auto it = q.find("device_id"); it != q.end()) f.device_id = it->second;
      if (auto it = q.find("limit"); it != q.end()) {
        int64_t lim = 300;
        if (ParseInt64(it->second, &lim)) f.limit = static_cast<int>(lim);
      }
      // RBAC scoping: super_admin sees all, company_admin sees company, others see own sessions.
      if (user->role == "super_admin") {
        if (auto it = q.find("username"); it != q.end()) f.username = it->second;
      } else if (user->role == "company_admin" && !user->company_name.empty()) {
        f.restrict_company_name = user->company_name;
      } else {
        f.restrict_user_id = user->id;
      }
      const auto rows = store_->ListSessionReports(f);
      if (parts.size() == 4 && parts[3] == "export.csv") {
        AdminHttpResponse resp;
        resp.status = 200;
        resp.content_type = "text/csv; charset=utf-8";
        resp.headers.push_back({"Cache-Control", "no-store"});
        resp.headers.push_back({"Content-Disposition",
                                "attachment; filename=\"torobyte-reporte-sesiones.csv\""});
        resp.body = AccountStore::BuildSessionReportsCsv(rows);
        return resp;
      }
      nlohmann::json arr = nlohmann::json::array();
      int64_t total_secs = 0;
      for (const auto& r : rows) {
        total_secs += r.duration_seconds;
        arr.push_back(SessionReportToJson(r));
      }
      return JsonResponse(200, {{"ok", true},
                                {"sessions", arr},
                                {"total_count", static_cast<int64_t>(rows.size())},
                                {"total_duration_seconds", total_secs}});
    }
    if (parts.size() == 5 && parts[4] == "notes" &&
        (request.method == "POST" || request.method == "PUT")) {
      int64_t report_id = 0;
      if (!ParseInt64(parts[3], &report_id)) return ErrorResponse(400, "invalid_id");
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) return ErrorResponse(400, "invalid_json");
      std::string err;
      const bool admin_override = (user->role == "super_admin");
      if (!store_->UpdateSessionReportNotes(report_id, user->id, admin_override,
                                            GetStr(body, "notes"), &err)) {
        return ErrorResponse(ErrorStatus(err), err.empty() ? "update_failed" : err);
      }
      return JsonResponse(200, {{"ok", true}});
    }
    return ErrorResponse(404, "not_found");
  }

  // GET /api/account/alerts (recent critical device alerts for technician)
  if (parts.size() == 3 && parts[2] == "alerts" && request.method == "GET") {
    const auto events = (user->role == "super_admin")
                            ? store_->ListAlertEvents(50)
                            : store_->ListAlertEventsForUser(user->id, 50);
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& e : events) {
      arr.push_back({{"id", e.id},
                     {"device_id", e.device_id},
                     {"device_name", e.device_name},
                     {"company_name", e.company_name},
                     {"folder_name", e.folder_name},
                     {"event_type", e.event_type},
                     {"message", e.message},
                     {"channel_status", e.channel_status},
                     {"created_at", e.created_at}});
    }
    return JsonResponse(200, {{"ok", true}, {"events", arr}});
  }

  // GET / POST /api/account/soporte-rapido (technician's personalized QuickSupport designer)
  if (parts.size() == 3 && parts[2] == "soporte-rapido") {
    if (request.method == "GET") {
      auto prof = store_->GetOrCreateSoporteRapidoProfile(user->id);
      if (!prof) return ErrorResponse(500, "db_error");
      return JsonResponse(200, {{"profile", SoporteRapidoProfileToJson(*prof)}});
    }
    if (request.method == "POST") {
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) {
        return ErrorResponse(400, "invalid_json");
      }
      AccountStore::SoporteRapidoUpdateInput in;
      in.slug = GetStr(body, "slug");
      in.custom_code = GetStr(body, "custom_code");
      in.enabled = body.value("enabled", true);
      in.module_name = GetStr(body, "module_name");
      in.window_title = GetStr(body, "window_title");
      in.title = GetStr(body, "title");
      in.welcome_message = GetStr(body, "welcome_message");
      in.accent_color = GetStr(body, "accent_color");
      in.bg_color = GetStr(body, "bg_color");
      in.text_color = GetStr(body, "text_color");
      in.logo_url = GetStr(body, "logo_url");
      in.target_folder_id = body.value("target_folder_id", int64_t{0});
      in.auto_add_to_folder = body.value("auto_add_to_folder", true);
      in.allow_description = body.value("allow_description", false);
      in.allow_chat = body.value("allow_chat", true);
      in.show_csat = body.value("show_csat", false);
      in.disclaimer_enabled = body.value("disclaimer_enabled", false);
      in.disclaimer_text = GetStr(body, "disclaimer_text");
      in.website_url = GetStr(body, "website_url");
      std::string err;
      auto updated = store_->UpdateSoporteRapidoProfile(user->id, in, &err);
      if (!updated) {
        return ErrorResponse(err == "slug_taken" ? 409 : 400,
                             err.empty() ? "update_failed" : err);
      }
      store_->RecordAuditLog(user->username, "sr_profile_update",
                             updated->slug, "Actualizó módulo QuickSupport personalizado");
      return JsonResponse(200,
                          {{"ok", true},
                           {"profile", SoporteRapidoProfileToJson(*updated)}});
    }
    return ErrorResponse(405, "method_not_allowed");
  }

  // POST /api/account/profile (technician updates own display_name & company_name)
  if (parts.size() == 3 && parts[2] == "profile") {
    if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
    nlohmann::json body;
    if (!ParseJsonBody(request.body, &body)) {
      return ErrorResponse(400, "invalid_json");
    }
    std::string err;
    const std::string disp = GetStr(body, "display_name");
    const std::string comp = GetStr(body, "company_name");
    if (!store_->UpdateOwnProfile(user->id, disp, comp, &err)) {
      return ErrorResponse(400, err.empty() ? "update_failed" : err);
    }
    store_->RecordAuditLog(user->username, "profile_update", user->username,
                           "Actualizó su perfil técnico");
    return JsonResponse(200, {{"ok", true},
                              {"display_name", disp},
                              {"company_name", comp}});
  }

  // POST /api/account/change-password
  if (parts.size() == 3 && parts[2] == "change-password") {
    if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
    nlohmann::json body;
    if (!ParseJsonBody(request.body, &body)) {
      return ErrorResponse(400, "invalid_json");
    }
    std::string err;
    if (!store_->ChangeOwnPassword(user->id, token,
                                   GetStr(body, "current_password"),
                                   GetStr(body, "new_password"), &err)) {
      int status = err == "invalid_current_password" ? 403 : 400;
      return ErrorResponse(status, err.empty() ? "change_password_failed" : err);
    }
    return JsonResponse(200, {{"ok", true}});
  }

  // GET /api/account/users
  if (parts.size() == 3 && parts[2] == "users") {
    if (request.method != "GET") return ErrorResponse(405, "method_not_allowed");
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& tech : store_->ListActiveTechnicians(user->id)) {
      arr.push_back({{"id", tech.id},
                     {"username", tech.username},
                     {"display_name", tech.display_name}});
    }
    return JsonResponse(200, {{"users", arr}});
  }

  // GET /api/account/addressbook
  if (parts.size() == 3 && parts[2] == "addressbook") {
    if (request.method != "GET") return ErrorResponse(405, "method_not_allowed");
    const auto folders = store_->GetAddressBook(user->id);
    const auto tel_map = store_->GetAllTelemetryMap();
    const int64_t now_ts = std::chrono::duration_cast<std::chrono::seconds>(
                               std::chrono::system_clock::now().time_since_epoch())
                               .count();
    nlohmann::json folders_json = nlohmann::json::array();
    for (const auto& folder : folders) {
      nlohmann::json shares_json = nlohmann::json::array();
      for (const auto& sh : folder.shares) {
        shares_json.push_back({{"user_id", sh.user_id},
                               {"username", sh.username},
                               {"display_name", sh.display_name},
                               {"permission", sh.permission}});
      }
      nlohmann::json devices_json = nlohmann::json::array();
      for (const auto& dev : folder.devices) {
        bool online = presence_ ? presence_->IsOnline(dev.device_id) : false;
        auto it_tel = tel_map.find(dev.device_id);
        if (!online && it_tel != tel_map.end() &&
            now_ts - it_tel->second.updated_at <= 90) {
          online = true;
        }
        nlohmann::json dj = {{"id", dev.id},
                             {"folder_id", dev.folder_id},
                             {"name", dev.name},
                             {"device_id", dev.device_id},
                             {"password", dev.password},
                             {"has_password", !dev.password.empty()},
                             {"win_username", dev.win_username},
                             {"win_password", dev.win_password},
                             {"has_win_password", !dev.win_password.empty()},
                             {"win_auto_unlock", dev.win_auto_unlock},
                             {"notes", dev.notes},
                             {"is_favorite", dev.is_favorite},
                             {"is_critical", dev.is_critical},
                             {"alert_offline_minutes", dev.alert_offline_minutes},
                             {"last_alert_state", dev.last_alert_state},
                             {"last_alert_at", dev.last_alert_at},
                             {"online", online}};
        if (it_tel != tel_map.end()) {
          dj["telemetry"] = TelemetryToJson(it_tel->second);
        }
        devices_json.push_back(std::move(dj));
      }
      folders_json.push_back(
          {{"id", folder.id},
           {"parent_id", folder.parent_id},
           {"name", folder.name},
           {"color", folder.color},
           {"owned", folder.owned},
           {"permission", folder.permission},
           {"owner_username", folder.owner_username},
           {"owner_display_name", folder.owner_display_name},
           {"shares", shares_json},
           {"devices", devices_json}});
    }
    const auto prefs = store_->GetUserPreferences(user->id);
    return JsonResponse(200, {{"user", UserToJson(*user)},
                              {"folders", folders_json},
                              {"show_wol", prefs.value("show_wol", true)}});
  }

  // GET / POST /api/account/preferences (per-technician cloud sync: privacy bg, call bg, show_wol)
  if (parts.size() == 3 && parts[2] == "preferences") {
    if (request.method == "GET") {
      return JsonResponse(200, {{"ok", true}, {"preferences", store_->GetUserPreferences(user->id)}});
    }
    if (request.method == "POST" || request.method == "PUT") {
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) {
        return ErrorResponse(400, "invalid_json");
      }
      std::string err;
      if (!store_->SaveUserPreferences(user->id, body, &err)) {
        return ErrorResponse(ErrorStatus(err), err);
      }
      return JsonResponse(200, {{"ok", true}, {"preferences", store_->GetUserPreferences(user->id)}});
    }
    return ErrorResponse(405, "method_not_allowed");
  }

  // /api/account/folders...
  if (parts[2] == "folders") {
    // POST /api/account/folders
    if (parts.size() == 3) {
      if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) {
        return ErrorResponse(400, "invalid_json");
      }
      int64_t parent_id = 0;
      if (body.contains("parent_id") && body["parent_id"].is_number_integer()) {
        parent_id = body["parent_id"].get<int64_t>();
      }
      std::string err;
      auto id = store_->CreateFolder(user->id, GetStr(body, "name"), &err, parent_id);
      if (!id) return ErrorResponse(ErrorStatus(err), err);
      const std::string color = GetStr(body, "color");
      if (!color.empty()) {
        std::string cerr;
        store_->SetFolderColor(user->id, *id, color, &cerr);
      }
      return JsonResponse(201, {{"id", *id}, {"parent_id", parent_id}, {"color", color}, {"ok", true}});
    }

    int64_t folder_id = 0;
    if (!ParseInt64(parts[3], &folder_id)) return ErrorResponse(400, "invalid_id");

    // PUT /api/account/folders/<id> or DELETE /api/account/folders/<id>
    if (parts.size() == 4) {
      if (request.method == "PUT") {
        nlohmann::json body;
        if (!ParseJsonBody(request.body, &body)) {
          return ErrorResponse(400, "invalid_json");
        }
        int64_t parent_id = -1;
        if (body.contains("parent_id") && body["parent_id"].is_number_integer()) {
          parent_id = body["parent_id"].get<int64_t>();
        }
        std::string err;
        const std::string new_name = GetStr(body, "name");
        if (!new_name.empty()) {
          if (!store_->RenameFolder(user->id, folder_id, new_name, &err, parent_id)) {
            return ErrorResponse(ErrorStatus(err), err);
          }
        }
        if (body.contains("color") && body["color"].is_string()) {
          if (!store_->SetFolderColor(user->id, folder_id, body["color"].get<std::string>(), &err)) {
            return ErrorResponse(ErrorStatus(err), err);
          }
        }
        return JsonResponse(200, {{"ok", true}});
      }
      if (request.method == "DELETE") {
        std::string err;
        if (!store_->DeleteFolder(user->id, folder_id, &err)) {
          return ErrorResponse(ErrorStatus(err), err);
        }
        return JsonResponse(200, {{"ok", true}});
      }
      return ErrorResponse(405, "method_not_allowed");
    }

    // POST /api/account/folders/<id>/rename
    if (parts.size() == 5 && parts[4] == "rename") {
      if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) {
        return ErrorResponse(400, "invalid_json");
      }
      int64_t parent_id = -1;
      if (body.contains("parent_id") && body["parent_id"].is_number_integer()) {
        parent_id = body["parent_id"].get<int64_t>();
      }
      std::string err;
      if (!store_->RenameFolder(user->id, folder_id, GetStr(body, "name"), &err,
                                parent_id)) {
        return ErrorResponse(ErrorStatus(err), err);
      }
      return JsonResponse(200, {{"ok", true}});
    }

    // POST /api/account/folders/<id>/delete
    if (parts.size() == 5 && parts[4] == "delete") {
      if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
      std::string err;
      if (!store_->DeleteFolder(user->id, folder_id, &err)) {
        return ErrorResponse(ErrorStatus(err), err);
      }
      return JsonResponse(200, {{"ok", true}});
    }

    // POST /api/account/folders/<id>/shares
    if (parts.size() == 5 && parts[4] == "shares") {
      if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) {
        return ErrorResponse(400, "invalid_json");
      }
      std::string err;
      if (!store_->ShareFolder(user->id, folder_id, GetStr(body, "username"),
                               GetStr(body, "permission"), &err)) {
        return ErrorResponse(ErrorStatus(err), err);
      }
      return JsonResponse(200, {{"ok", true}});
    }

    // DELETE /api/account/folders/<id>/shares/<uid> or POST .../delete
    if ((parts.size() == 6 && parts[4] == "shares" && request.method == "DELETE") ||
        (parts.size() == 7 && parts[4] == "shares" && parts[6] == "delete" &&
         request.method == "POST")) {
      int64_t target_uid = 0;
      if (!ParseInt64(parts[5], &target_uid)) {
        return ErrorResponse(400, "invalid_id");
      }
      std::string err;
      if (!store_->UnshareFolder(user->id, folder_id, target_uid, &err)) {
        return ErrorResponse(ErrorStatus(err), err);
      }
      return JsonResponse(200, {{"ok", true}});
    }

    // POST /api/account/folders/<id>/batch-command (run script on all online devices in folder)
    if (parts.size() == 5 && parts[4] == "batch-command" && request.method == "POST") {
      if (user->role == "viewer") return ErrorResponse(403, "viewer_readonly");
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) {
        return ErrorResponse(400, "invalid_json");
      }
      std::string err;
      const auto devs = store_->ListFolderDevicesForUser(user->id, folder_id, false, &err);
      if (!err.empty()) return ErrorResponse(ErrorStatus(err), err);
      const std::string cmd_type = GetStr(body, "command_type");
      const std::string cmd_arg = GetStr(body, "command_arg");
      const auto tel_map = store_->GetAllTelemetryMap();
      const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
      nlohmann::json queued = nlohmann::json::array();
      int skipped_offline = 0;
      for (const auto& d : devs) {
        bool online = presence_ ? presence_->IsOnline(d.device_id) : false;
        if (!online) {
          auto it = tel_map.find(d.device_id);
          if (it != tel_map.end() && now - it->second.updated_at <= 120) online = true;
        }
        if (!online) {
          ++skipped_offline;
          continue;
        }
        std::string cerr;
        auto rec = store_->CreateRemoteCommand(d.device_id, user->username, cmd_type, cmd_arg, &cerr);
        if (rec) {
          NotifyDeviceCommand(d.device_id);
          queued.push_back({{"device_id", d.device_id}, {"device_name", d.name}, {"command_id", rec->id}});
        }
      }
      store_->RecordAuditLog(user->username, "batch_command",
                             "folder:" + std::to_string(folder_id),
                             cmd_type + " en " + std::to_string(queued.size()) + " equipo(s)");
      return JsonResponse(200, {{"ok", true},
                                {"queued_count", static_cast<int>(queued.size())},
                                {"skipped_offline", skipped_offline},
                                {"devices", queued}});
    }

    return ErrorResponse(404, "not_found");
  }

  // /api/account/scripts (Cloud-synced Diagnostics Center Command Catalog)
  if (parts[2] == "scripts") {
    auto script_to_json = [](const SavedScriptRecord& s) {
      return nlohmann::json{{"id", s.id},
                            {"name", s.name},
                            {"description", s.description},
                            {"category", s.category},
                            {"os_target", s.os_target},
                            {"command_type", s.command_type},
                            {"command_text", s.command_text},
                            {"is_builtin", s.is_builtin},
                            {"enabled", s.enabled},
                            {"icon_kind", s.icon_kind},
                            {"color_hex", s.color_hex},
                            {"warn_confirm", s.warn_confirm},
                            {"sort_order", s.sort_order},
                            {"preset_key", s.preset_key},
                            {"created_at", s.created_at}};
    };
    if (parts.size() == 3 && request.method == "GET") {
      nlohmann::json arr = nlohmann::json::array();
      for (const auto& s : store_->ListScripts(user->id)) {
        arr.push_back(script_to_json(s));
      }
      return JsonResponse(200, {{"ok", true}, {"scripts", arr}});
    }
    if (parts.size() == 3 && request.method == "POST") {
      if (user->role == "viewer") return ErrorResponse(403, "viewer_readonly");
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) return ErrorResponse(400, "invalid_json");
      std::string err;
      auto rec = store_->CreateScript(
          user->id, GetStr(body, "name"), GetStr(body, "description"),
          GetStr(body, "os_target"), GetStr(body, "command_type"),
          GetStr(body, "command_text"), &err,
          body.contains("category") && body["category"].is_string() ? body["category"].get<std::string>() : "Personalizado",
          body.value("enabled", true),
          body.value("icon_kind", 0),
          body.contains("color_hex") && body["color_hex"].is_string() ? body["color_hex"].get<std::string>() : "#0ea5e9",
          body.value("warn_confirm", false),
          body.value("sort_order", 100));
      if (!rec) return ErrorResponse(400, err.empty() ? "create_failed" : err);
      return JsonResponse(201, {{"ok", true}, {"id", rec->id}, {"script", script_to_json(*rec)}});
    }
    if (parts.size() == 4 && parts[3] == "reset" && request.method == "POST") {
      if (user->role == "viewer") return ErrorResponse(403, "viewer_readonly");
      nlohmann::json body = nlohmann::json::object();
      if (!request.body.empty()) ParseJsonBody(request.body, &body);
      std::string err;
      const bool overwrite = body.value("overwrite", false);
      store_->ResetDefaultScripts(user->id, overwrite, &err);
      nlohmann::json arr = nlohmann::json::array();
      for (const auto& s : store_->ListScripts(user->id)) {
        arr.push_back(script_to_json(s));
      }
      return JsonResponse(200, {{"ok", true}, {"scripts", arr}});
    }
    if ((parts.size() == 4 && request.method == "PUT") ||
        (parts.size() == 5 && parts[4] == "update" && request.method == "POST")) {
      if (user->role == "viewer") return ErrorResponse(403, "viewer_readonly");
      int64_t sid = 0;
      if (!ParseInt64(parts[3], &sid)) return ErrorResponse(400, "invalid_id");
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) return ErrorResponse(400, "invalid_json");
      std::string err;
      auto rec = store_->UpdateScript(
          user->id, sid, GetStr(body, "name"), GetStr(body, "description"),
          body.contains("category") && body["category"].is_string() ? body["category"].get<std::string>() : "Personalizado",
          GetStr(body, "os_target"), GetStr(body, "command_type"),
          GetStr(body, "command_text"), body.value("enabled", true),
          body.value("icon_kind", 0),
          body.contains("color_hex") && body["color_hex"].is_string() ? body["color_hex"].get<std::string>() : "#0ea5e9",
          body.value("warn_confirm", false), body.value("sort_order", 100), &err);
      if (!rec) return ErrorResponse(ErrorStatus(err), err.empty() ? "update_failed" : err);
      return JsonResponse(200, {{"ok", true}, {"script", script_to_json(*rec)}});
    }
    if (parts.size() == 5 && parts[4] == "toggle" && request.method == "POST") {
      if (user->role == "viewer") return ErrorResponse(403, "viewer_readonly");
      int64_t sid = 0;
      if (!ParseInt64(parts[3], &sid)) return ErrorResponse(400, "invalid_id");
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) return ErrorResponse(400, "invalid_json");
      std::string err;
      if (!store_->SetScriptEnabled(user->id, sid, body.value("enabled", true), &err)) {
        return ErrorResponse(ErrorStatus(err), err);
      }
      return JsonResponse(200, {{"ok", true}});
    }
    if ((parts.size() == 4 && request.method == "DELETE") ||
        (parts.size() == 5 && parts[4] == "delete" && request.method == "POST")) {
      if (user->role == "viewer") return ErrorResponse(403, "viewer_readonly");
      int64_t sid = 0;
      if (!ParseInt64(parts[3], &sid)) return ErrorResponse(400, "invalid_id");
      std::string err;
      if (!store_->DeleteScript(user->id, sid, &err)) {
        return ErrorResponse(ErrorStatus(err), err);
      }
      return JsonResponse(200, {{"ok", true}});
    }
    return ErrorResponse(404, "not_found");
  }

  // /api/account/diag-categories (Sync custom & hidden Diagnostics Center categories)
  if (parts[2] == "diag-categories") {
    if (parts.size() == 3 && request.method == "GET") {
      auto parsed = nlohmann::json::parse(store_->GetDiagCategoriesJson(user->id), nullptr, false);
      if (!parsed.is_array()) parsed = nlohmann::json::array();
      return JsonResponse(200, {{"ok", true}, {"categories", parsed}});
    }
    if (parts.size() == 3 && (request.method == "POST" || request.method == "PUT")) {
      if (user->role == "viewer") return ErrorResponse(403, "viewer_readonly");
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body) || !body.contains("categories") ||
          !body["categories"].is_array()) {
        return ErrorResponse(400, "invalid_json");
      }
      std::string err;
      if (!store_->SaveDiagCategoriesJson(user->id, body["categories"].dump(), &err)) {
        return ErrorResponse(400, err.empty() ? "save_failed" : err);
      }
      return JsonResponse(200, {{"ok", true}});
    }
    return ErrorResponse(404, "not_found");
  }

  // /api/account/sr-queue (Soporte Rápido waiting queue for logged-in technician)
  if (parts[2] == "sr-queue") {
    if (parts.size() == 3 && request.method == "GET") {
      nlohmann::json arr = nlohmann::json::array();
      int waiting = 0;
      for (const auto& q : store_->ListSupportQueue(user->id, 60)) {
        if (q.status == "waiting") ++waiting;
        arr.push_back({{"id", q.id},
                       {"slug", q.slug},
                       {"client_name", q.client_name},
                       {"client_problem", q.client_problem},
                       {"device_id", q.device_id},
                       {"status", q.status},
                       {"created_at", q.created_at},
                       {"attended_at", q.attended_at}});
      }
      return JsonResponse(200, {{"ok", true}, {"waiting_count", waiting}, {"items", arr}});
    }
    if (parts.size() == 5 && parts[4] == "status" && request.method == "POST") {
      int64_t qid = 0;
      if (!ParseInt64(parts[3], &qid)) return ErrorResponse(400, "invalid_id");
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) return ErrorResponse(400, "invalid_json");
      std::string err;
      if (!store_->UpdateSupportQueueStatus(user->id, qid, GetStr(body, "status"), &err)) {
        return ErrorResponse(ErrorStatus(err), err);
      }
      return JsonResponse(200, {{"ok", true}});
    }
    return ErrorResponse(404, "not_found");
  }

  // /api/account/payments (self-service plan upgrade & orders)
  if (parts[2] == "payments") {
    if (parts.size() == 4 && parts[3] == "plans" && request.method == "GET") {
      const auto pcfg = store_->GetPaymentConfig();
      auto prices = nlohmann::json::parse(pcfg.plan_prices_json, nullptr, false);
      if (prices.is_discarded() || !prices.is_object()) prices = nlohmann::json::object();
      nlohmann::json orders = nlohmann::json::array();
      for (const auto& o : store_->ListPaymentOrders(user->id, 20)) {
        orders.push_back({{"id", o.id},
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
      return JsonResponse(200, {{"ok", true},
                                {"enabled", pcfg.enabled},
                                {"provider", pcfg.provider},
                                {"currency", pcfg.currency},
                                {"prices", prices},
                                {"orders", orders}});
    }
    if (parts.size() == 4 && parts[3] == "checkout" && request.method == "POST") {
      const auto pcfg = store_->GetPaymentConfig();
      if (!pcfg.enabled || pcfg.provider == "none") {
        return ErrorResponse(400, "payments_disabled");
      }
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) return ErrorResponse(400, "invalid_json");
      const std::string plan = GetStr(body, "plan_name");
      auto prices = nlohmann::json::parse(pcfg.plan_prices_json, nullptr, false);
      if (prices.is_discarded() || !prices.contains(plan)) {
        return ErrorResponse(400, "invalid_plan");
      }
      const int64_t amount = prices[plan].get<int64_t>();
      const int64_t ts = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count();
      const std::string ref = "TB-" + std::to_string(user->id) + "-" + std::to_string(ts);
      std::string checkout_url;
      const auto brand = store_->GetBrandingConfig();
      const std::string base = brand.support_url.empty() ? "https://remoto.torobyte.com" : brand.support_url;
      if (pcfg.provider == "mercadopago") {
        checkout_url = "https://www.mercadopago.cl/checkout/v1/redirect?pref_id=" + ref;
      } else if (pcfg.provider == "flow") {
        checkout_url = "https://www.flow.cl/app/web/pay.php?token=" + ref;
      } else if (pcfg.provider == "paypal") {
        checkout_url = "https://www.paypal.com/checkoutnow?token=" + ref;
      } else {
        checkout_url = base + "/portal/";
      }
      std::string err;
      auto ord = store_->CreatePaymentOrder(
          user->id, user->username, plan, amount * 100, pcfg.currency,
          pcfg.provider, ref, checkout_url, &err);
      if (!ord) return ErrorResponse(500, err.empty() ? "order_failed" : err);
      return JsonResponse(201, {{"ok", true},
                                {"order",
                                 {{"id", ord->id},
                                  {"external_ref", ord->external_ref},
                                  {"plan_name", ord->plan_name},
                                  {"amount", amount},
                                  {"currency", ord->currency},
                                  {"provider", ord->provider},
                                  {"checkout_url", ord->checkout_url},
                                  {"status", ord->status}}}});
    }
    return ErrorResponse(404, "not_found");
  }

  // /api/account/devices...
  if (parts[2] == "devices") {
    // POST /api/account/devices
    if (parts.size() == 3) {
      if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) {
        return ErrorResponse(400, "invalid_json");
      }
      std::string err;
      auto id = store_->CreateDevice(
          user->id, GetInt64(body, "folder_id"), GetStr(body, "name"),
          GetStr(body, "device_id"), GetStr(body, "password"),
          GetStr(body, "notes"), &err,
          GetStr(body, "win_username"), GetStr(body, "win_password"),
          GetBool(body, "win_auto_unlock", false));
      if (!id) return ErrorResponse(ErrorStatus(err), err);
      return JsonResponse(201, {{"id", *id}, {"ok", true}});
    }

    int64_t dev_row_id = 0;
    if (!ParseInt64(parts[3], &dev_row_id)) {
      return ErrorResponse(400, "invalid_id");
    }

    // PUT /api/account/devices/<id> or POST /api/account/devices/<id>/update
    if ((parts.size() == 4 && request.method == "PUT") ||
        (parts.size() == 5 && parts[4] == "update" && request.method == "POST")) {
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) {
        return ErrorResponse(400, "invalid_json");
      }
      std::string err;
      const bool has_win_fields = body.contains("win_username") ||
                                  body.contains("win_password") ||
                                  body.contains("win_auto_unlock");
      if (!store_->UpdateDevice(
              user->id, dev_row_id, GetInt64(body, "folder_id"),
              GetStr(body, "name"), GetStr(body, "device_id"),
              GetStr(body, "password"), GetBool(body, "keep_password", false),
              GetStr(body, "notes"), &err,
              GetStr(body, "win_username"), GetStr(body, "win_password"),
              GetBool(body, "keep_win_password", false),
              GetBool(body, "win_auto_unlock", false),
              has_win_fields)) {
        return ErrorResponse(ErrorStatus(err), err);
      }
      return JsonResponse(200, {{"ok", true}});
    }

    // POST /api/account/devices/<id>/favorite
    if (parts.size() == 5 && parts[4] == "favorite" && request.method == "POST") {
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) {
        return ErrorResponse(400, "invalid_json");
      }
      std::string err;
      if (!store_->SetDeviceFavorite(user->id, dev_row_id,
                                     GetBool(body, "is_favorite", false), &err)) {
        return ErrorResponse(ErrorStatus(err), err);
      }
      return JsonResponse(200, {{"ok", true}});
    }

    // POST /api/account/devices/<id>/critical
    if (parts.size() == 5 && parts[4] == "critical" && request.method == "POST") {
      if (user->role == "viewer") return ErrorResponse(403, "viewer_readonly");
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) {
        return ErrorResponse(400, "invalid_json");
      }
      std::string err;
      const bool is_crit = GetBool(body, "is_critical", false);
      const int mins = static_cast<int>(GetInt64(body, "alert_offline_minutes", 5));
      if (!store_->SetDeviceCritical(user->id, dev_row_id, is_crit, mins, &err)) {
        return ErrorResponse(ErrorStatus(err), err);
      }
      return JsonResponse(200, {{"ok", true}});
    }

    // GET /api/account/devices/<device_id>/diagnostics (or /commands) — telemetry + command history
    if (parts.size() == 5 && (parts[4] == "diagnostics" || parts[4] == "commands") &&
        request.method == "GET") {
      const std::string dev9 = AccountStore::NormalizeDeviceId(parts[3]);
      if (dev9.size() != 9) return ErrorResponse(400, "invalid_device_id");
      if (user->role != "super_admin" && !store_->UserHasAccessToDevice(user->id, dev9, false)) {
        return ErrorResponse(403, "forbidden");
      }
      const auto tel = store_->GetDeviceTelemetry(dev9);
      const auto cmds = store_->ListDeviceCommands(dev9, 25);
      nlohmann::json cmd_arr = nlohmann::json::array();
      for (const auto& c : cmds) {
        cmd_arr.push_back({{"id", c.id},
                           {"requested_by", c.requested_by},
                           {"command_type", c.command_type},
                           {"command_arg", c.command_arg},
                           {"status", c.status},
                           {"output", c.output},
                           {"exit_code", c.exit_code},
                           {"created_at", c.created_at},
                           {"updated_at", c.updated_at}});
      }
      return JsonResponse(200,
                          {{"ok", true},
                           {"online", presence_ ? presence_->IsOnline(dev9) : false},
                           {"telemetry", tel ? TelemetryToJson(*tel) : nlohmann::json(nullptr)},
                           {"commands", cmd_arr}});
    }

    // POST /api/account/devices/<device_id>/command (or /commands) — headless remote action
    if (parts.size() == 5 && (parts[4] == "command" || parts[4] == "commands") &&
        request.method == "POST") {
      if (user->role == "viewer") return ErrorResponse(403, "viewer_readonly");
      const std::string dev9 = AccountStore::NormalizeDeviceId(parts[3]);
      if (dev9.size() != 9) return ErrorResponse(400, "invalid_device_id");
      if (user->role != "super_admin" && !store_->UserHasAccessToDevice(user->id, dev9, false)) {
        return ErrorResponse(403, "forbidden");
      }
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) {
        return ErrorResponse(400, "invalid_json");
      }
      std::string err;
      auto rec = store_->CreateRemoteCommand(
          dev9, user->username, GetStr(body, "command_type"),
          GetStr(body, "command_arg"), &err);
      if (!rec) return ErrorResponse(400, err.empty() ? "command_failed" : err);
      NotifyDeviceCommand(dev9);
      store_->RecordAuditLog(user->username, "remote_command", dev9,
                             rec->command_type + (rec->command_arg.empty() ? "" : (": " + rec->command_arg)));
      return JsonResponse(200, {{"ok", true},
                                {"command",
                                 {{"id", rec->id},
                                  {"command_type", rec->command_type},
                                  {"command_arg", rec->command_arg},
                                  {"status", rec->status},
                                  {"created_at", rec->created_at}}}});
    }

    // POST /api/account/devices/<device_id>/wol (Wake-on-LAN via any online peer in same folder)
    if (parts.size() == 5 && parts[4] == "wol" && request.method == "POST") {
      if (user->role == "viewer") return ErrorResponse(403, "viewer_readonly");
      const std::string dev9 = AccountStore::NormalizeDeviceId(parts[3]);
      if (dev9.size() != 9) return ErrorResponse(400, "invalid_device_id");
      if (user->role != "super_admin" && !store_->UserHasAccessToDevice(user->id, dev9, false)) {
        return ErrorResponse(403, "forbidden");
      }
      const auto target_tel = store_->GetDeviceTelemetry(dev9);
      if (!target_tel || target_tel->mac_address.empty()) {
        return ErrorResponse(400, "mac_address_not_recorded");
      }
      const auto peers = store_->FindPeerDevicesInSameFolders(user->id, dev9);
      const auto tel_map = store_->GetAllTelemetryMap();
      const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
      const AccountSavedDevice* chosen = nullptr;
      for (const auto& peer : peers) {
        bool online = presence_ ? presence_->IsOnline(peer.device_id) : false;
        if (!online) {
          auto it = tel_map.find(peer.device_id);
          if (it != tel_map.end() && now - it->second.updated_at <= 120) online = true;
        }
        if (online) {
          chosen = &peer;
          // Prefer peer on exact same subnet_broadcast if available
          auto it = tel_map.find(peer.device_id);
          if (it != tel_map.end() && !target_tel->subnet_broadcast.empty() &&
              it->second.subnet_broadcast == target_tel->subnet_broadcast) {
            break;
          }
        }
      }
      if (!chosen) {
        return ErrorResponse(400, "no_online_lan_bridge");
      }
      const std::string bcast = target_tel->subnet_broadcast.empty()
                                    ? "255.255.255.255"
                                    : target_tel->subnet_broadcast;
      std::string err;
      auto cmd = store_->CreateRemoteCommand(
          chosen->device_id, user->username, "wake_on_lan",
          target_tel->mac_address + "|" + bcast, &err);
      if (!cmd) return ErrorResponse(500, err.empty() ? "wol_queue_failed" : err);
      NotifyDeviceCommand(chosen->device_id);
      store_->RecordAuditLog(user->username, "wake_on_lan", dev9,
                             "Paquete mágico enviado a " + target_tel->mac_address +
                                 " vía puente " + chosen->name + " (" + chosen->device_id + ")");
      return JsonResponse(200, {{"ok", true},
                                {"mac_address", target_tel->mac_address},
                                {"subnet_broadcast", bcast},
                                {"bridge_device_id", chosen->device_id},
                                {"bridge_device_name", chosen->name},
                                {"command_id", cmd->id}});
    }

    // DELETE /api/account/devices/<id> or POST /api/account/devices/<id>/delete
    if ((parts.size() == 4 && request.method == "DELETE") ||
        (parts.size() == 5 && parts[4] == "delete" && request.method == "POST")) {
      std::string err;
      if (!store_->DeleteDevice(user->id, dev_row_id, &err)) {
        return ErrorResponse(ErrorStatus(err), err);
      }
      return JsonResponse(200, {{"ok", true}});
    }


    return ErrorResponse(404, "not_found");
  }

  return ErrorResponse(404, "not_found");
}

namespace {

std::string RunCurlText(const std::string& cmd) {
  std::string out;
  FILE* fp = popen(cmd.c_str(), "r");
  if (!fp) return out;
  char buf[2048];
  while (std::fgets(buf, sizeof(buf), fp)) {
    out.append(buf);
    if (out.size() > 2 * 1024 * 1024) break;
  }
  pclose(fp);
  return out;
}

std::string StripLeadingV(std::string s) {
  while (!s.empty() && (s.front() == 'v' || s.front() == 'V')) s.erase(0, 1);
  // Strip optional prefix like "android-" or "desktop-"
  auto dash = s.find("-v");
  if (dash != std::string::npos) s = s.substr(dash + 2);
  // Keep semver prefix before build date if present only if needed — keep clean X.Y.Z
  std::string clean;
  for (char c : s) {
    if ((c >= '0' && c <= '9') || c == '.') {
      clean.push_back(c);
    } else {
      break;
    }
  }
  while (!clean.empty() && clean.back() == '.') clean.pop_back();
  return clean;
}

std::string RandomRoomPeerId() {
  static constexpr char kHex[] = "0123456789abcdef";
  std::random_device rd;
  std::mt19937_64 gen(rd());
  std::uniform_int_distribution<int> dist(0, 15);
  std::string out = "p_";
  for (int i = 0; i < 12; ++i) out.push_back(kHex[dist(gen)]);
  return out;
}

std::string SanitizeRoomId(const std::string& raw) {
  std::string out;
  for (unsigned char c : raw) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_') {
      out.push_back(static_cast<char>(c));
    }
    if (out.size() >= 64) break;
  }
  return out;
}

}  // namespace

void AccountController::NotifyShutdown() {
  shutting_down_.store(true);
  {
    std::lock_guard<std::mutex> lk(cmd_wait_mutex_);
  }
  cmd_wait_cv_.notify_all();
  {
    std::lock_guard<std::mutex> lk(call_mutex_);
  }
  call_cv_.notify_all();
}

void AccountController::NotifyDeviceCommand(const std::string& dev9) {
  const std::string clean = AccountStore::NormalizeDeviceId(dev9);
  if (clean.size() != 9) return;
  {
    std::lock_guard<std::mutex> lock(cmd_wait_mutex_);
    ++cmd_wait_seq_[clean];
  }
  cmd_wait_cv_.notify_all();
}

AdminHttpResponse AccountController::HandleVersionJson() {
  const auto now = std::chrono::steady_clock::now();
  {
    std::lock_guard<std::mutex> lock(version_mutex_);
    if (!cached_version_json_.is_null() &&
        now - version_cached_at_ < std::chrono::minutes(5)) {
      return JsonResponse(200, cached_version_json_);
    }
  }

  std::string desktop_ver = "2.3.5";
  std::string android_ver = "2.3.4";
  std::string ios_ver = "2.3.4";
  std::string android_url = "https://remoto.torobyte.com";
  std::string win_url = "https://remoto.torobyte.com";
  std::string mac_url = "https://remoto.torobyte.com";
  std::string release_date;
  std::string release_notes;
  nlohmann::json desktop_assets = nlohmann::json::object();

  auto parse_semver = [](const std::string& ver) -> std::tuple<int, int, int> {
    int a = 0, b = 0, c = 0;
    std::sscanf(ver.c_str(), "%d.%d.%d", &a, &b, &c);
    return {a, b, c};
  };

  const std::string raw = RunCurlText(
      "curl -fsSL --max-time 8 "
      "-H 'Accept: application/vnd.github+json' "
      "-H 'User-Agent: TorobyteRemoteServer' "
      "'https://api.github.com/repos/torobyte/torobyte-remote/releases?per_page=15' 2>/dev/null");
  auto parsed = nlohmann::json::parse(raw, nullptr, false);
  if (parsed.is_array()) {
    std::vector<nlohmann::json> releases;
    for (const auto& rel : parsed) {
      if (rel.is_object() && !rel.value("draft", false) && !rel.value("prerelease", false)) {
        releases.push_back(rel);
      }
    }
    std::sort(releases.begin(), releases.end(), [&](const nlohmann::json& lhs, const nlohmann::json& rhs) {
      const auto va = parse_semver(StripLeadingV(lhs.value("tag_name", std::string{})));
      const auto vb = parse_semver(StripLeadingV(rhs.value("tag_name", std::string{})));
      if (va != vb) return va > vb;
      return lhs.value("published_at", std::string{}) > rhs.value("published_at", std::string{});
    });

    auto classify_desktop_key = [](const std::string& name) -> std::string {
      auto starts = [&](const char* p) { return name.rfind(p, 0) == 0; };
      auto ends = [&](const char* s) {
        const size_t n = std::strlen(s);
        return name.size() >= n && name.compare(name.size() - n, n, s) == 0;
      };
      if (starts("torobyte-remote-win-x64-v") && ends(".exe")) return "windows-x64";
      if (starts("torobyte-remote-win-x86-v") && ends(".exe")) return "windows-x86";
      if (starts("torobyte-remote-host-win-x64-v") && ends(".exe")) return "windows-x64-host";
      if (starts("torobyte-remote-host-win-x86-v") && ends(".exe")) return "windows-x86-host";
      if (starts("torobyte-remote-win-x64-portable-v") && ends(".zip")) return "windows-x64-portable";
      if (starts("torobyte-remote-win-x86-portable-v") && ends(".zip")) return "windows-x86-portable";
      if (starts("torobyte-remote-macos-arm64-v") && ends(".pkg")) return "macos-arm64";
      if (starts("torobyte-remote-macos-x64-v") && ends(".pkg")) return "macos-x64";
      if (starts("torobyte-remote-host-macos-arm64-v") && ends(".pkg")) return "macos-arm64-host";
      if (starts("torobyte-remote-host-macos-x64-v") && ends(".pkg")) return "macos-x64-host";
      return {};
    };

    bool found_desktop = false;
    bool found_android = false;
    bool found_ios = false;
    for (const auto& rel : releases) {
      const std::string tag = rel.value("tag_name", std::string{});
      const std::string ver = StripLeadingV(tag);
      if (ver.empty()) continue;
      const std::string pub = rel.value("published_at", std::string{});
      const std::string body = rel.value("body", std::string{});
      const auto assets = rel.contains("assets") && rel["assets"].is_array()
                              ? rel["assets"]
                              : nlohmann::json::array();
      for (const auto& a : assets) {
        if (!a.is_object()) continue;
        const std::string name = a.value("name", std::string{});
        const std::string dl = a.value("browser_download_url", std::string{});
        const uint64_t sz = a.value("size", uint64_t{0});
        std::string sha256;
        if (a.contains("digest") && a["digest"].is_string()) {
          const std::string dig = a["digest"].get<std::string>();
          if (dig.rfind("sha256:", 0) == 0 && dig.size() == 71) sha256 = dig.substr(7);
        }
        if (dl.empty()) continue;
        if (!found_android && name.size() > 4 &&
            name.substr(name.size() - 4) == ".apk") {
          android_ver = ver;
          android_url = dl;
          found_android = true;
        }
        const std::string dkey = classify_desktop_key(name);
        if (!dkey.empty() && !desktop_assets.contains(dkey)) {
          desktop_assets[dkey] = {{"filename", name}, {"url", dl}, {"size", sz}, {"sha256", sha256}, {"version", ver}};
          if (!found_desktop) {
            desktop_ver = ver;
            release_date = pub;
            release_notes = body.substr(0, 1200);
            found_desktop = true;
          }
          if (dkey == "windows-x64") win_url = dl;
          if (dkey == "macos-arm64" || (dkey == "macos-x64" && mac_url == "https://remoto.torobyte.com")) {
            mac_url = dl;
          }
        }
        if (!found_ios && name.size() > 4 &&
            name.substr(name.size() - 4) == ".ipa") {
          ios_ver = ver;
          found_ios = true;
        }
      }
    }
    if (!found_desktop && !releases.empty()) {
      const std::string v0 = StripLeadingV(releases[0].value("tag_name", std::string{}));
      if (!v0.empty()) desktop_ver = v0;
    }
  }

  nlohmann::json manifest = {
      {"version", desktop_ver},
      {"latest_version", desktop_ver},
      {"releaseDate", release_date},
      {"releaseNotes", release_notes},
      {"desktop_assets", desktop_assets},
      {"downloads",
       {{"android", {{"version", android_ver}, {"url", android_url}}},
        {"ios", {{"version", ios_ver}, {"url", "https://remoto.torobyte.com"}}},
        {"windows", {{"version", desktop_ver}, {"url", win_url}}},
        {"macos", {{"version", desktop_ver}, {"url", mac_url}}}}}};

  {
    std::lock_guard<std::mutex> lock(version_mutex_);
    cached_version_json_ = manifest;
    version_cached_at_ = now;
  }
  return JsonResponse(200, manifest);
}

AdminHttpResponse AccountController::HandleCallRoute(
    const AdminHttpRequest& request, const std::vector<std::string>& parts) {
  // GET /api/account/call/ice
  if (parts.size() == 4 && parts[3] == "ice") {
    if (request.method != "GET") return ErrorResponse(405, "method_not_allowed");
    nlohmann::json servers = nlohmann::json::array();
    if (ice_issuer_) {
      auto issued = ice_issuer_->Issue("torobyte_call");
      if (issued.is_array()) {
        for (const auto& s : issued) servers.push_back(s);
      }
    }
    servers.push_back({{"urls", nlohmann::json::array({"stun:stun.l.google.com:19302",
                                                       "stun:stun1.l.google.com:19302"})}});
    return JsonResponse(200, {{"ok", true}, {"iceServers", servers}});
  }

  // /api/account/call/room/<room_id>/(join|signal|poll)
  if (parts.size() != 6 || parts[3] != "room") {
    return ErrorResponse(404, "not_found");
  }
  const std::string room_id = SanitizeRoomId(parts[4]);
  if (room_id.size() < 4) return ErrorResponse(400, "invalid_room");
  const std::string action = parts[5];

  if (action == "join") {
    if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
    nlohmann::json body;
    ParseJsonBody(request.body, &body);
    const std::string display_name =
        body.is_object() ? GetStr(body, "name").substr(0, 64) : "";
    const std::string peer_id = RandomRoomPeerId();
    const auto now = std::chrono::steady_clock::now();

    std::string role = "caller";
    int64_t current_seq = 0;
    std::vector<std::string> existing_peers;
    nlohmann::json peer_names_json = nlohmann::json::object();
    {
      std::lock_guard<std::mutex> lock(call_mutex_);
      // Prune stale rooms > 2h old
      for (auto it = call_rooms_.begin(); it != call_rooms_.end();) {
        if (now - it->second.last_activity > std::chrono::hours(2)) {
          it = call_rooms_.erase(it);
        } else {
          ++it;
        }
      }
      auto& room = call_rooms_[room_id];
      room.last_activity = now;
      if (room.peers.size() >= 6) {
        // Keep the latest peers so reconnecting never locks a room
        room.peers.erase(room.peers.begin());
      }
      existing_peers = room.peers;
      role = existing_peers.empty() ? "caller" : "callee";
      room.peers.push_back(peer_id);
      room.peer_names[peer_id] = display_name.empty() ? "Participante" : display_name;
      current_seq = room.next_seq;
      CallSignalEvent ev;
      ev.seq = room.next_seq++;
      ev.from_peer = peer_id;
      ev.kind = "peer_joined";
      ev.payload = {{"peer_id", peer_id}, {"name", room.peer_names[peer_id]}};
      room.events.push_back(std::move(ev));
      while (room.events.size() > 200) room.events.pop_front();
      for (const auto& kv : room.peer_names) peer_names_json[kv.first] = kv.second;
    }
    call_cv_.notify_all();
    return JsonResponse(200, {{"ok", true},
                              {"room_id", room_id},
                              {"peer_id", peer_id},
                              {"role", role},
                              {"peers_count", existing_peers.size() + 1},
                              {"existing_peers", existing_peers},
                              {"peer_names", peer_names_json},
                              {"seq", current_seq}});
  }

  if (action == "signal") {
    if (request.method != "POST") return ErrorResponse(405, "method_not_allowed");
    nlohmann::json body;
    if (!ParseJsonBody(request.body, &body)) {
      return ErrorResponse(400, "invalid_json");
    }
    const std::string peer_id = GetStr(body, "peer_id");
    const std::string kind = GetStr(body, "kind");
    if (peer_id.empty() || kind.empty()) {
      return ErrorResponse(400, "missing_fields");
    }
    int64_t seq_assigned = 0;
    {
      std::lock_guard<std::mutex> lock(call_mutex_);
      auto& room = call_rooms_[room_id];
      room.last_activity = std::chrono::steady_clock::now();
      if (kind == "batch" && body.contains("payload") && body["payload"].is_object() &&
          body["payload"].contains("items") && body["payload"]["items"].is_array()) {
        for (const auto& it : body["payload"]["items"]) {
          if (!it.is_object()) continue;
          const std::string ik = it.value("kind", "");
          if (ik.empty()) continue;
          CallSignalEvent ev;
          ev.seq = room.next_seq++;
          ev.from_peer = peer_id;
          ev.kind = ik;
          ev.payload = it.contains("payload") ? it["payload"] : nlohmann::json::object();
          seq_assigned = ev.seq;
          room.events.push_back(std::move(ev));
          while (room.events.size() > 320) room.events.pop_front();
        }
      } else {
        CallSignalEvent ev;
        ev.seq = room.next_seq++;
        ev.from_peer = peer_id;
        ev.kind = kind;
        ev.payload = body.contains("payload") ? body["payload"] : nlohmann::json::object();
        seq_assigned = ev.seq;
        room.events.push_back(std::move(ev));
        while (room.events.size() > 320) room.events.pop_front();
        if (kind == "hangup") {
          auto& ps = room.peers;
          ps.erase(std::remove(ps.begin(), ps.end(), peer_id), ps.end());
        }
      }
    }
    call_cv_.notify_all();
    return JsonResponse(200, {{"ok", true}, {"seq", seq_assigned}});
  }

  if (action == "poll" || action == "events") {
    if (request.method != "GET") return ErrorResponse(405, "method_not_allowed");
    const auto q = ParseQuery(request.resource);
    const std::string peer_id = q.count("peer") ? q.at("peer")
                                                : (q.count("peer_id") ? q.at("peer_id") : "");
    int64_t since = 0;
    if (q.count("since")) ParseInt64(q.at("since"), &since);

    nlohmann::json events_arr = nlohmann::json::array();
    int64_t latest_seq = since;
    auto collect_locked = [&]() -> bool {
      auto it = call_rooms_.find(room_id);
      if (it == call_rooms_.end()) return false;
      bool found = false;
      for (const auto& ev : it->second.events) {
        if (ev.seq > since) {
          latest_seq = std::max(latest_seq, ev.seq);
          if (ev.from_peer != peer_id) {
            events_arr.push_back({{"seq", ev.seq},
                                  {"from_peer", ev.from_peer},
                                  {"kind", ev.kind},
                                  {"payload", ev.payload}});
            found = true;
          }
        }
      }
      return found;
    };

    std::unique_lock<std::mutex> lock(call_mutex_);
    if (!collect_locked() && !shutting_down_.load()) {
      call_cv_.wait_for(lock, std::chrono::seconds(8), [&]() {
        return shutting_down_.load() || collect_locked();
      });
    }
    if (auto it = call_rooms_.find(room_id); it != call_rooms_.end()) {
      it->second.last_activity = std::chrono::steady_clock::now();
    }
    return JsonResponse(200, {{"ok", true},
                              {"seq", latest_seq},
                              {"events", events_arr}});
  }

  return ErrorResponse(404, "not_found");
}
