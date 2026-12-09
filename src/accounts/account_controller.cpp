#include "account_controller.h"

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <vector>

namespace {

std::string ResourcePath(const std::string& resource) {
  size_t q = resource.find('?');
  return q == std::string::npos ? resource : resource.substr(0, q);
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
    std::string err;
    auto result =
        store_->Login(GetStr(body, "username"), GetStr(body, "password"), &err);
    if (!result) {
      RecordLoginFailure(request.source_address);
      const int code = (err == "account_disabled" || err == "plan_expired") ? 403 : 401;
      return ErrorResponse(code, err.empty() ? "invalid_credentials" : err);
    }
    ClearLoginFailures(request.source_address);
    store_->RecordAuditLog(result->user.username, "tech_login",
                           result->user.username, "Inicio de sesión de técnico");
    return JsonResponse(200,
                        {{"token", result->token},
                         {"user",
                          {{"id", result->user.id},
                           {"username", result->user.username},
                           {"display_name", result->user.display_name},
                           {"company_name", result->user.company_name},
                           {"plan_name", result->user.plan_name},
                           {"max_devices", result->user.max_devices},
                           {"expires_at", result->user.expires_at}}}});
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
                         {"support_email", b.support_email},
                         {"support_url", b.support_url},
                         {"download_win_url", b.download_win_url},
                         {"download_mac_url", b.download_mac_url},
                         {"footer_text", b.footer_text},
                         {"guest_session_limit_seconds", b.guest_session_limit_seconds}});
  }

  // Soporte Rápido public routes:
  //   GET  /api/account/sr/public/<slug>
  //   POST /api/account/sr/checkin
  //   GET  /api/account/sr/download/<slug> (injects PE overlay config if base portable binary exists)
  if (parts.size() >= 4 && parts[2] == "sr") {
    if (parts[3] == "public" && parts.size() == 5 && request.method == "GET") {
      auto prof = store_->FindSoporteRapidoBySlug(parts[4]);
      if (!prof) return ErrorResponse(404, "not_found");
      const auto b = store_->GetBrandingConfig();
      return JsonResponse(200,
                          {{"profile",
                            {{"slug", prof->slug},
                             {"token", prof->token},
                             {"title", prof->title},
                             {"welcome_message", prof->welcome_message},
                             {"accent_color", prof->accent_color},
                             {"logo_url", prof->logo_url.empty() ? b.logo_url : prof->logo_url},
                             {"technician_name", prof->owner_display_name.empty() ? prof->owner_username : prof->owner_display_name}}},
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
      std::string err;
      const bool ok = store_->CheckinSoporteRapidoDevice(
          GetStr(body, "token"), GetStr(body, "device_id"),
          GetStr(body, "device_name"), GetStr(body, "password"),
          GetStr(body, "platform"), &owner_name, &err);
      if (!ok) {
        return ErrorResponse(err == "invalid_token" ? 403 : 400,
                             err.empty() ? "checkin_failed" : err);
      }
      store_->RecordAuditLog("soporte_rapido", "sr_checkin",
                             GetStr(body, "device_id"),
                             "Vinculado a Soporte Rápido de " + owner_name);
      return JsonResponse(200, {{"ok", true}, {"technician_name", owner_name}});
    }
    if (parts[3] == "download" && parts.size() == 5 && request.method == "GET") {
      auto prof = store_->FindSoporteRapidoBySlug(parts[4]);
      if (!prof) return ErrorResponse(404, "not_found");
      const bool want_mac = request.resource.find("os=mac") != std::string::npos;
      const auto b = store_->GetBrandingConfig();
      const nlohmann::json cfg_json = {
          {"token", prof->token},
          {"slug", prof->slug},
          {"title", prof->title},
          {"welcome", prof->welcome_message},
          {"accent", prof->accent_color},
          {"technician", prof->owner_display_name.empty() ? prof->owner_username : prof->owner_display_name},
          {"brand", b.brand_name},
      };
      // If a portable Windows binary is staged on the server, stamp its PE overlay in <50ms!
      if (!want_mac) {
        const std::vector<std::string> base_candidates = {
            "/data/soporte-rapido/TorobyteSoporteRapido.exe",
            "/crossdesk-server/db/soporte-rapido/TorobyteSoporteRapido.exe",
            "./soporte-rapido/TorobyteSoporteRapido.exe",
        };
        for (const auto& cand : base_candidates) {
          std::ifstream in(cand, std::ios::binary);
          if (in) {
            std::string bin((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
            if (!bin.empty()) {
              const std::string payload = cfg_json.dump();
              bin.append("\nTOROBYTE_SR_CFG_BEGIN:");
              bin.append(payload);
              bin.append(":TOROBYTE_SR_CFG_END\n");
              AdminHttpResponse resp;
              resp.status = 200;
              resp.content_type = "application/octet-stream";
              resp.headers.push_back({"Cache-Control", "no-store"});
              resp.headers.push_back(
                  {"Content-Disposition",
                   "attachment; filename=\"Torobyte-SoporteRapido-" + prof->slug + ".exe\""});
              resp.body = std::move(bin);
              return resp;
            }
          }
        }
      }
      // Fallback: return JSON config metadata so /sr/<slug> can launch/download directly.
      return JsonResponse(200, {{"ready", false}, {"config", cfg_json}});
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
    return JsonResponse(200, {{"user",
                               {{"id", user->id},
                                {"username", user->username},
                                {"display_name", user->display_name},
                                {"company_name", user->company_name},
                                {"plan_name", user->plan_name},
                                {"max_devices", user->max_devices},
                                {"expires_at", user->expires_at}}}});
  }

  // GET / POST /api/account/soporte-rapido (technician's personalized Soporte Rápido link)
  if (parts.size() == 3 && parts[2] == "soporte-rapido") {
    if (request.method == "GET") {
      auto prof = store_->GetOrCreateSoporteRapidoProfile(user->id);
      if (!prof) return ErrorResponse(500, "db_error");
      return JsonResponse(200,
                          {{"profile",
                            {{"slug", prof->slug},
                             {"token", prof->token},
                             {"enabled", prof->enabled},
                             {"title", prof->title},
                             {"welcome_message", prof->welcome_message},
                             {"accent_color", prof->accent_color},
                             {"logo_url", prof->logo_url},
                             {"updated_at", prof->updated_at}}}});
    }
    if (request.method == "POST") {
      nlohmann::json body;
      if (!ParseJsonBody(request.body, &body)) {
        return ErrorResponse(400, "invalid_json");
      }
      std::string err;
      auto updated = store_->UpdateSoporteRapidoProfile(
          user->id, GetStr(body, "slug"), body.value("enabled", true),
          GetStr(body, "title"), GetStr(body, "welcome_message"),
          GetStr(body, "accent_color"), GetStr(body, "logo_url"), &err);
      if (!updated) {
        return ErrorResponse(err == "slug_taken" ? 409 : 400,
                             err.empty() ? "update_failed" : err);
      }
      store_->RecordAuditLog(user->username, "sr_profile_update",
                             updated->slug, "Actualizó enlace de Soporte Rápido");
      return JsonResponse(200,
                          {{"ok", true},
                           {"profile",
                            {{"slug", updated->slug},
                             {"token", updated->token},
                             {"enabled", updated->enabled},
                             {"title", updated->title},
                             {"welcome_message", updated->welcome_message},
                             {"accent_color", updated->accent_color},
                             {"logo_url", updated->logo_url},
                             {"updated_at", updated->updated_at}}}});
    }
    return ErrorResponse(405, "method_not_allowed");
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
        const bool online = presence_ ? presence_->IsOnline(dev.device_id) : false;
        devices_json.push_back({{"id", dev.id},
                                {"folder_id", dev.folder_id},
                                {"name", dev.name},
                                {"device_id", dev.device_id},
                                {"password", dev.password},
                                {"has_password", !dev.password.empty()},
                                {"notes", dev.notes},
                                {"is_favorite", dev.is_favorite},
                                {"online", online}});
      }
      folders_json.push_back(
          {{"id", folder.id},
           {"name", folder.name},
           {"owned", folder.owned},
           {"permission", folder.permission},
           {"owner_username", folder.owner_username},
           {"owner_display_name", folder.owner_display_name},
           {"shares", shares_json},
           {"devices", devices_json}});
    }
    return JsonResponse(200, {{"user",
                               {{"id", user->id},
                                {"username", user->username},
                                {"display_name", user->display_name},
                                {"company_name", user->company_name},
                                {"plan_name", user->plan_name},
                                {"max_devices", user->max_devices},
                                {"expires_at", user->expires_at}}},
                              {"folders", folders_json}});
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
      std::string err;
      auto id = store_->CreateFolder(user->id, GetStr(body, "name"), &err);
      if (!id) return ErrorResponse(ErrorStatus(err), err);
      return JsonResponse(201, {{"id", *id}, {"ok", true}});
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
        std::string err;
        if (!store_->RenameFolder(user->id, folder_id, GetStr(body, "name"), &err)) {
          return ErrorResponse(ErrorStatus(err), err);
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
      std::string err;
      if (!store_->RenameFolder(user->id, folder_id, GetStr(body, "name"), &err)) {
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
          GetStr(body, "notes"), &err);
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
      if (!store_->UpdateDevice(
              user->id, dev_row_id, GetInt64(body, "folder_id"),
              GetStr(body, "name"), GetStr(body, "device_id"),
              GetStr(body, "password"), GetBool(body, "keep_password", false),
              GetStr(body, "notes"), &err)) {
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
