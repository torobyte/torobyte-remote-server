#include <cassert>
#include <filesystem>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>

#include "account_controller.h"
#include "account_store.h"
#include "backup_manager.h"
#include "presence_manager.h"

namespace {

void Expect(bool cond, const char* msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

AdminHttpRequest MakeReq(const std::string& method, const std::string& resource,
                         const std::string& body = "",
                         const std::string& token = "") {
  AdminHttpRequest r;
  r.method = method;
  r.resource = resource;
  r.body = body;
  r.content_type = "application/json";
  r.source_address = "127.0.0.1";
  if (!token.empty()) r.authorization = "Bearer " + token;
  return r;
}

}  // namespace

int main() {
  const auto temp_dir =
      std::filesystem::temp_directory_path() / "torobyte_account_test_dir";
  std::error_code ec;
  std::filesystem::remove_all(temp_dir, ec);
  std::filesystem::create_directories(temp_dir, ec);

  const std::string db_path = (temp_dir / "crossdesk-server.db").string();
  AccountStore store(db_path);
  PresenceManager presence;
  AccountController ctrl(&store, &presence);

  std::string err;
  auto u1 = store.CreateAccount("juan.perez", "Juan Perez", "ClaveSegura123", &err);
  Expect(u1.has_value(), "create u1");
  auto u2 = store.CreateAccount("ana.silva", "Ana Silva", "OtraClave456", &err);
  Expect(u2.has_value(), "create u2");

  // Wrong password -> 401
  auto bad_login = ctrl.Handle(MakeReq(
      "POST", "/api/account/login",
      R"({"username":"juan.perez","password":"wrong"})"));
  Expect(bad_login.status == 401, "bad login returns 401");

  // Valid logins
  auto login1 = ctrl.Handle(MakeReq(
      "POST", "/api/account/login",
      R"({"username":"juan.perez","password":"ClaveSegura123"})"));
  Expect(login1.status == 200, "login1 ok");
  const std::string tok1 = nlohmann::json::parse(login1.body).at("token");

  auto login2 = ctrl.Handle(MakeReq(
      "POST", "/api/account/login",
      R"({"username":"ana.silva","password":"OtraClave456"})"));
  Expect(login2.status == 200, "login2 ok");
  const std::string tok2 = nlohmann::json::parse(login2.body).at("token");

  // u1 creates folder "SERVIDORES"
  auto f_res = ctrl.Handle(MakeReq(
      "POST", "/api/account/folders", R"({"name":"SERVIDORES"})", tok1));
  Expect(f_res.status == 201, "create folder ok");
  const int64_t folder_id = nlohmann::json::parse(f_res.body).at("id");

  // u1 adds device with 12-char password
  auto d_res = ctrl.Handle(MakeReq(
      "POST", "/api/account/devices",
      nlohmann::json{{"folder_id", folder_id},
                     {"name", "Server Mac Mini 2 VDA"},
                     {"device_id", "125 481 436"},
                     {"password", "Torobyte2026"},
                     {"notes", "Rack principal"}}
          .dump(),
      tok1));
  Expect(d_res.status == 201, "create device ok");

  // u1 shares folder with u2 as view
  auto sh_res = ctrl.Handle(MakeReq(
      "POST", "/api/account/folders/" + std::to_string(folder_id) + "/shares",
      R"({"username":"ana.silva","permission":"view"})", tok1));
  Expect(sh_res.status == 200, "share view ok");

  // u2 sees shared folder with decrypted password
  auto ab2 = ctrl.Handle(MakeReq("GET", "/api/account/addressbook", "", tok2));
  Expect(ab2.status == 200, "ab2 ok");
  auto ab2_json = nlohmann::json::parse(ab2.body);
  Expect(ab2_json.at("folders").size() == 1, "u2 sees 1 shared folder");
  Expect(ab2_json["folders"][0]["name"] == "SERVIDORES", "folder name");
  Expect(ab2_json["folders"][0]["owned"] == false, "not owned by u2");
  Expect(ab2_json["folders"][0]["permission"] == "view", "view perm");
  Expect(ab2_json["folders"][0]["devices"][0]["device_id"] == "125481436",
         "normalized device id");
  Expect(ab2_json["folders"][0]["devices"][0]["password"] == "Torobyte2026",
         "decrypted 12-char password");

  // u2 cannot add device while view-only
  auto d_forbid = ctrl.Handle(MakeReq(
      "POST", "/api/account/devices",
      nlohmann::json{{"folder_id", folder_id},
                     {"name", "Test"},
                     {"device_id", "999888777"}}
          .dump(),
      tok2));
  Expect(d_forbid.status == 403, "view-only cannot add device");

  // u1 upgrades share to edit -> u2 can add device
  auto sh_edit = ctrl.Handle(MakeReq(
      "POST", "/api/account/folders/" + std::to_string(folder_id) + "/shares",
      R"({"username":"ana.silva","permission":"edit"})", tok1));
  Expect(sh_edit.status == 200, "upgrade share to edit ok");

  auto d_ok = ctrl.Handle(MakeReq(
      "POST", "/api/account/devices",
      nlohmann::json{{"folder_id", folder_id},
                     {"name", "Servidor Belmax"},
                     {"device_id", "999888777"},
                     {"password", "Belmax998877"}}
          .dump(),
      tok2));
  Expect(d_ok.status == 201, "edit permission allows adding device");

  // u1 revokes share -> u2 sees 0 folders
  auto unsh = ctrl.Handle(MakeReq(
      "POST",
      "/api/account/folders/" + std::to_string(folder_id) + "/shares/" +
          std::to_string(u2->id) + "/delete",
      "{}", tok1));
  Expect(unsh.status == 200, "unshare ok");
  auto ab2_after =
      ctrl.Handle(MakeReq("GET", "/api/account/addressbook", "", tok2));
  Expect(nlohmann::json::parse(ab2_after.body).at("folders").empty(),
         "u2 sees 0 folders after unshare");

  // Technician self-service password change
  auto chpw_bad = ctrl.Handle(MakeReq(
      "POST", "/api/account/change-password",
      R"({"current_password":"wrong","new_password":"NuevaClave999"})", tok1));
  Expect(chpw_bad.status == 403, "wrong current password rejected");

  auto chpw_ok = ctrl.Handle(MakeReq(
      "POST", "/api/account/change-password",
      R"({"current_password":"ClaveSegura123","new_password":"NuevaClave999"})",
      tok1));
  Expect(chpw_ok.status == 200, "technician change-password ok");

  auto login_old = ctrl.Handle(MakeReq(
      "POST", "/api/account/login",
      R"({"username":"juan.perez","password":"ClaveSegura123"})"));
  Expect(login_old.status == 401, "old password rejected after change");

  auto login_new = ctrl.Handle(MakeReq(
      "POST", "/api/account/login",
      R"({"username":"juan.perez","password":"NuevaClave999"})"));
  Expect(login_new.status == 200, "new password works after change");

  // Backup config persistence + real tar.gz archive generation
  BackupConfig bcfg;
  bcfg.enabled = true;
  bcfg.protocol = "ftps";
  bcfg.host = "ftp.example.com";
  bcfg.port = 21;
  bcfg.username = "backupuser";
  bcfg.password = "SuperSecretFTP!";
  bcfg.remote_dir = "/torobyte";
  bcfg.schedule_hour = 4;
  Expect(store.SaveBackupConfig(bcfg, false, &err), "save backup config");
  auto loaded_bcfg = store.GetBackupConfig();
  Expect(loaded_bcfg.enabled && loaded_bcfg.host == "ftp.example.com" &&
             loaded_bcfg.password == "SuperSecretFTP!" &&
             loaded_bcfg.schedule_hour == 4,
         "backup config decrypted round-trip");

  {
    BackupManager bmgr(db_path, &store);
    std::string fname, bytes, berr;
    Expect(bmgr.CreateArchiveBytes(&fname, &bytes, &berr),
           "CreateArchiveBytes succeeded");
    Expect(!fname.empty() && bytes.size() > 100, "archive non-empty");
  }

  std::filesystem::remove_all(temp_dir, ec);
  std::cout << "ACCOUNT_CONTROLLER_TEST_PASSED\n";
  return 0;
}
