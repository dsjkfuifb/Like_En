#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <WeaselIPC.h>
#include <WeaselIPCData.h>
#include <ResponseParser.h>
#include <WeaselUtility.h>
#include "../third_party/weasel/WeaselServer/resource.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::string ToLowerAscii(std::string s) {
  for (char& ch : s) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return s;
}

bool ContainsAsciiInsensitive(const std::string& haystack,
                              const std::string& needle) {
  return ToLowerAscii(haystack).find(ToLowerAscii(needle)) != std::string::npos;
}

bool IsAsciiPrintable(const std::string& s) {
  if (s.empty())
    return false;
  for (unsigned char c : s) {
    if (c < 0x20 || c > 0x7E)
      return false;
  }
  return true;
}

bool ReadRawResponse(weasel::Client& client, std::wstring& out_raw) {
  out_raw.clear();
  return client.GetResponseData([&out_raw](LPWSTR buf, DWORD len) -> bool {
    if (buf && len > 0) {
      out_raw.assign(buf, wcsnlen(buf, len));
    }
    return true;
  });
}

bool ParseResponse(weasel::Client& client,
                   std::string& out_commit_utf8,
                   weasel::Context* out_ctx = nullptr,
                   weasel::Status* out_status = nullptr) {
  out_commit_utf8.clear();
  std::wstring raw;
  if (!ReadRawResponse(client, raw)) {
    return false;
  }

  std::wstring commit_w;
  weasel::Context local_ctx;
  weasel::Status local_status;
  weasel::Config local_config;
  weasel::UIStyle local_style;
  weasel::ResponseParser parser(
      &commit_w,
      out_ctx ? out_ctx : &local_ctx,
      out_status ? out_status : &local_status,
      &local_config,
      &local_style);
  parser(const_cast<LPWSTR>(raw.c_str()), static_cast<UINT>(raw.size()));
  out_commit_utf8 = wtou8(commit_w);
  return true;
}

bool TypeKeys(weasel::Client& client, const char* keys) {
  for (const char* p = keys; *p; ++p) {
    if (!client.ProcessKeyEvent(
            weasel::KeyEvent(static_cast<UINT>(static_cast<unsigned char>(*p)), 0))) {
      return false;
    }
  }
  return true;
}

struct BimeLogCounters {
  bool found = false;
  uint64_t tier1 = 0;
  uint64_t tier2_async = 0;
  uint64_t tier2_sync = 0;
  int silent = -1;
};

BimeLogCounters ReadLatestBimeCounters(const fs::path& log_path) {
  BimeLogCounters res;
  std::ifstream ifs(log_path, std::ios::binary);
  if (!ifs.is_open()) {
    return res;
  }
  std::string line;
  std::string last_stat_line;
  while (std::getline(ifs, line)) {
    if (line.find("tier1=") != std::string::npos &&
        line.find("tier2_async=") != std::string::npos &&
        line.find("tier2_sync=") != std::string::npos) {
      last_stat_line = line;
    }
  }
  if (last_stat_line.empty()) {
    return res;
  }
  res.found = true;
  std::smatch m;
  if (std::regex_search(last_stat_line, m, std::regex("silent=(\\d+)"))) {
    res.silent = std::stoi(m[1].str());
  }
  if (std::regex_search(last_stat_line, m, std::regex("tier1=(\\d+)"))) {
    res.tier1 = std::stoull(m[1].str());
  }
  if (std::regex_search(last_stat_line, m, std::regex("tier2_async=(\\d+)"))) {
    res.tier2_async = std::stoull(m[1].str());
  }
  if (std::regex_search(last_stat_line, m, std::regex("tier2_sync=(\\d+)"))) {
    res.tier2_sync = std::stoull(m[1].str());
  }
  return res;
}

struct ScopedRegistryBackup {
  bool had_rime = false;
  bool had_weasel = false;
  bool had_updates = false;
  bool had_user_dir = false;
  std::wstring prev_user_dir;
  bool had_log_level = false;
  DWORD prev_log_level = 0;
  bool had_check_upd = false;
  std::wstring prev_check_upd;

  void BackupAndApply(const fs::path& smoke_user_dir) {
    HKEY hRime = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Rime", 0, KEY_READ, &hRime) ==
        ERROR_SUCCESS) {
      had_rime = true;
      RegCloseKey(hRime);
    }

    HKEY hWeasel = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Rime\\Weasel", 0, KEY_READ,
                      &hWeasel) == ERROR_SUCCESS) {
      had_weasel = true;
      wchar_t buf[MAX_PATH] = {0};
      DWORD sz = sizeof(buf);
      DWORD type = 0;
      if (RegQueryValueExW(hWeasel, L"RimeUserDir", nullptr, &type,
                           reinterpret_cast<LPBYTE>(buf), &sz) == ERROR_SUCCESS &&
          type == REG_SZ) {
        had_user_dir = true;
        prev_user_dir = buf;
      }
      DWORD val = 0;
      sz = sizeof(val);
      if (RegQueryValueExW(hWeasel, L"LogLevel", nullptr, &type,
                           reinterpret_cast<LPBYTE>(&val), &sz) == ERROR_SUCCESS &&
          type == REG_DWORD) {
        had_log_level = true;
        prev_log_level = val;
      }
      RegCloseKey(hWeasel);
    }

    HKEY hUpd = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Rime\\Weasel\\Updates", 0,
                      KEY_READ, &hUpd) == ERROR_SUCCESS) {
      had_updates = true;
      wchar_t buf[64] = {0};
      DWORD sz = sizeof(buf);
      DWORD type = 0;
      if (RegQueryValueExW(hUpd, L"CheckForUpdates", nullptr, &type,
                           reinterpret_cast<LPBYTE>(buf), &sz) == ERROR_SUCCESS &&
          type == REG_SZ) {
        had_check_upd = true;
        prev_check_upd = buf;
      }
      RegCloseKey(hUpd);
    }

    HKEY hCreated = nullptr;
    RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Rime\\Weasel\\Updates", 0,
                    nullptr, 0, KEY_WRITE, nullptr, &hCreated, nullptr);
    if (hCreated) {
      const wchar_t kZero[] = L"0";
      RegSetValueExW(hCreated, L"CheckForUpdates", 0, REG_SZ,
                     reinterpret_cast<const BYTE*>(kZero), sizeof(kZero));
      RegCloseKey(hCreated);
    }

    RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Rime\\Weasel", 0, nullptr, 0,
                    KEY_WRITE, nullptr, &hCreated, nullptr);
    if (hCreated) {
      const std::wstring udir = smoke_user_dir.wstring();
      RegSetValueExW(hCreated, L"RimeUserDir", 0, REG_SZ,
                     reinterpret_cast<const BYTE*>(udir.c_str()),
                     static_cast<DWORD>((udir.size() + 1) * sizeof(wchar_t)));
      const DWORD lvl = 1;
      RegSetValueExW(hCreated, L"LogLevel", 0, REG_DWORD,
                     reinterpret_cast<const BYTE*>(&lvl), sizeof(lvl));
      RegCloseKey(hCreated);
    }
  }

  void Restore() {
    if (!had_updates) {
      RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Rime\\Weasel\\Updates");
    } else {
      HKEY hUpd = nullptr;
      if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Rime\\Weasel\\Updates",
                        0, KEY_WRITE, &hUpd) == ERROR_SUCCESS) {
        if (had_check_upd) {
          RegSetValueExW(
              hUpd, L"CheckForUpdates", 0, REG_SZ,
              reinterpret_cast<const BYTE*>(prev_check_upd.c_str()),
              static_cast<DWORD>((prev_check_upd.size() + 1) * sizeof(wchar_t)));
        } else {
          RegDeleteValueW(hUpd, L"CheckForUpdates");
        }
        RegCloseKey(hUpd);
      }
    }

    if (!had_weasel) {
      RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Rime\\Weasel");
      if (!had_rime) {
        RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Rime");
      }
    } else {
      HKEY hWeasel = nullptr;
      if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Rime\\Weasel", 0,
                        KEY_WRITE, &hWeasel) == ERROR_SUCCESS) {
        if (had_user_dir) {
          RegSetValueExW(
              hWeasel, L"RimeUserDir", 0, REG_SZ,
              reinterpret_cast<const BYTE*>(prev_user_dir.c_str()),
              static_cast<DWORD>((prev_user_dir.size() + 1) * sizeof(wchar_t)));
        } else {
          RegDeleteValueW(hWeasel, L"RimeUserDir");
        }
        if (had_log_level) {
          RegSetValueExW(hWeasel, L"LogLevel", 0, REG_DWORD,
                         reinterpret_cast<const BYTE*>(&prev_log_level),
                         sizeof(prev_log_level));
        } else {
          RegDeleteValueW(hWeasel, L"LogLevel");
        }
        RegCloseKey(hWeasel);
      }
    }
  }
};

struct TestEnvironment {
  fs::path repo_root = L"D:\\bilingual-ime";
  fs::path weasel_out = L"D:\\bilingual-ime\\windows\\third_party\\weasel\\output";
  fs::path smoke_user = L"D:\\bilingual-ime\\.cache\\phase2_ipc_user";
  fs::path bime_log = WeaselLogPath() / L"bime_server.log";
  ScopedRegistryBackup reg;
  HANDLE server_process = nullptr;
  bool cleaned = false;

  void Cleanup() {
    if (cleaned)
      return;
    cleaned = true;
    if (server_process) {
      if (WaitForSingleObject(server_process, 2000) != WAIT_OBJECT_0) {
        TerminateProcess(server_process, 0);
        WaitForSingleObject(server_process, 2000);
      }
      CloseHandle(server_process);
      server_process = nullptr;
    }
    std::error_code ec;
    fs::remove_all(smoke_user, ec);
    reg.Restore();
  }

  ~TestEnvironment() { Cleanup(); }
};

bool RunProcessWait(const fs::path& exe,
                    const std::wstring& args,
                    const fs::path& workdir,
                    DWORD& exit_code) {
  std::wstring cmd = L"\"" + exe.wstring() + L"\" " + args;
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW, nullptr, workdir.c_str(), &si, &pi)) {
    return false;
  }
  WaitForSingleObject(pi.hProcess, 60000);
  GetExitCodeProcess(pi.hProcess, &exit_code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

HANDLE LaunchServerProcess(const fs::path& exe,
                           const fs::path& workdir,
                           const fs::path& assets_root,
                           const fs::path& core_dll) {
  SetEnvironmentVariableW(L"BIME_ASSETS_ROOT", assets_root.c_str());
  SetEnvironmentVariableW(L"BIME_CORE_DLL_PATH", core_dll.c_str());
  std::wstring cmd = L"\"" + exe.wstring() + L"\"";
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                      0, nullptr, workdir.c_str(), &si, &pi)) {
    return nullptr;
  }
  CloseHandle(pi.hThread);
  return pi.hProcess;
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  SetConsoleOutputCP(CP_UTF8);

  TestEnvironment env;
  std::error_code ec;
  fs::remove_all(env.smoke_user, ec);
  fs::create_directories(env.smoke_user, ec);
  fs::remove(env.bime_log, ec);

  // Copy Simplified Chinese Rime custom configs from assets/rime/
  fs::copy_file(env.repo_root / L"assets\\rime\\default.custom.yaml",
                env.smoke_user / L"default.custom.yaml",
                fs::copy_options::overwrite_existing, ec);
  fs::copy_file(env.repo_root / L"assets\\rime\\luna_pinyin.custom.yaml",
                env.smoke_user / L"luna_pinyin.custom.yaml",
                fs::copy_options::overwrite_existing, ec);
  fs::copy_file(env.repo_root / L"assets\\rime\\luna_pinyin_simp.custom.yaml",
                env.smoke_user / L"luna_pinyin_simp.custom.yaml",
                fs::copy_options::overwrite_existing, ec);
  fs::copy_file(env.repo_root / L"assets\\rime\\weasel.custom.yaml",
                env.smoke_user / L"weasel.custom.yaml",
                fs::copy_options::overwrite_existing, ec);

  env.reg.BackupAndApply(env.smoke_user);

  // Make sure no stale WeaselServer is running
  {
    weasel::Client existing;
    if (existing.Connect()) {
      existing.ShutdownServer();
      Sleep(500);
    }
  }

  DWORD dep_exit = 1;
  if (!RunProcessWait(env.weasel_out / L"WeaselDeployer.exe", L"/deploy",
                      env.weasel_out, dep_exit) ||
      dep_exit != 0) {
    std::printf("FAIL: WeaselDeployer /deploy failed (exit=%lu)\n", dep_exit);
    return 1;
  }
  std::printf("SETUP: WeaselDeployer /deploy OK\n");

  const fs::path assets_root = env.repo_root / L"assets";
  const fs::path core_dll =
      env.repo_root / L"build\\windows-x64-release\\core\\translator_core.dll";
  env.server_process = LaunchServerProcess(
      env.weasel_out / L"WeaselServer.exe", env.weasel_out, assets_root, core_dll);
  if (!env.server_process) {
    std::printf("FAIL: Launch WeaselServer.exe failed (%lu)\n", GetLastError());
    return 1;
  }

  weasel::Client client;
  bool connected = false;
  for (int i = 0; i < 40; ++i) {
    if (client.Connect()) {
      connected = true;
      break;
    }
    Sleep(250);
  }
  if (!connected) {
    std::printf("FAIL: Unable to connect to WeaselServer Named Pipe\n");
    return 1;
  }

  client.StartSession();
  if (!client.Echo()) {
    std::printf("FAIL: WeaselServer Echo() failed\n");
    return 1;
  }
  client.FocusIn();

  // Consume initial session response if any
  std::string tmp_commit;
  ParseResponse(client, tmp_commit);

  // Case 1: zhandou + Space -> 战斗
  if (!TypeKeys(client, "zhandou")) {
    std::printf("FAIL Case 1: TypeKeys zhandou failed\n");
    return 1;
  }
  {
    weasel::Context ctx;
    weasel::Status st;
    std::string c1;
    ParseResponse(client, c1, &ctx, &st);
    std::printf("Case 1 compose candidates (%zu):", ctx.cinfo.candies.size());
    for (size_t i = 0; i < ctx.cinfo.candies.size(); ++i) {
      std::printf(" [%zu]=%s", i, wtou8(ctx.cinfo.candies[i].str).c_str());
    }
    std::printf(" badge=%s sub0=%s\n",
                wtou8(ctx.bime.lang_badge).c_str(),
                ctx.bime.sub_texts.empty()
                    ? ""
                    : wtou8(ctx.bime.sub_texts[0]).c_str());
    if (ctx.bime.lang_badge != L"[EN]" ||
        ctx.bime.sub_texts.size() != ctx.cinfo.candies.size() ||
        ctx.bime.sub_texts.empty() || ctx.bime.sub_texts[0] != L"fight") {
      std::printf("FAIL Case 1: ResponseParser did not populate ctx.bime ([EN]/fight)\n");
      return 1;
    }
  }
  client.ProcessKeyEvent(weasel::KeyEvent(0x20, 0));
  std::string commit1;
  ParseResponse(client, commit1);
  std::printf("Case 1 (zhandou + Space): commit='%s'\n", commit1.c_str());
  if (commit1 != "\xE6\x88\x98\xE6\x96\x97") {  // "战斗"
    std::printf("FAIL Case 1: expected '战斗', got '%s'\n", commit1.c_str());
    return 1;
  }

  // Case 2: zhandou + CommitTranslation(0xFFFFFFFF) -> fight
  if (!TypeKeys(client, "zhandou")) {
    std::printf("FAIL Case 2: TypeKeys zhandou failed\n");
    return 1;
  }
  {
    std::string unused;
    ParseResponse(client, unused);
  }
  if (!client.CommitTranslation(0xFFFFFFFFu)) {
    std::printf("FAIL Case 2: CommitTranslation returned false\n");
    return 1;
  }
  std::string commit2;
  ParseResponse(client, commit2);
  std::printf("Case 2 (zhandou + Shift+Space): commit='%s'\n", commit2.c_str());
  if (commit2 != "fight") {
    std::printf("FAIL Case 2: expected 'fight', got '%s'\n", commit2.c_str());
    return 1;
  }

  // Case 3: zhandou + CommitTranslation(idx_of_颤抖) -> tremble
  if (!TypeKeys(client, "zhandou")) {
    std::printf("FAIL Case 3: TypeKeys zhandou failed\n");
    return 1;
  }
  size_t tremble_idx = static_cast<size_t>(-1);
  {
    weasel::Context ctx;
    std::string unused;
    ParseResponse(client, unused, &ctx);
    for (size_t i = 0; i < ctx.cinfo.candies.size(); ++i) {
      if (wtou8(ctx.cinfo.candies[i].str) == "\xE9\xA2\xA4\xE6\x8A\x96") {  // "颤抖"
        tremble_idx = i;
        break;
      }
    }
  }
  if (tremble_idx == static_cast<size_t>(-1)) {
    std::printf("FAIL Case 3: '颤抖' not found on first candidate page\n");
    return 1;
  }
  if (!client.CommitTranslation(static_cast<DWORD>(tremble_idx))) {
    std::printf("FAIL Case 3: CommitTranslation(%zu) returned false\n", tremble_idx);
    return 1;
  }
  std::string commit3;
  ParseResponse(client, commit3);
  std::printf("Case 3 (zhandou + Shift+%zu for 颤抖): commit='%s'\n",
              tremble_idx + 1, commit3.c_str());
  if (commit3 != "tremble") {
    std::printf("FAIL Case 3: expected 'tremble', got '%s'\n", commit3.c_str());
    return 1;
  }

  // Case 4: OOV woxiangquchihuoguo + immediate (<50ms) CommitTranslation -> <=400ms English hotpot
  if (!TypeKeys(client, "woxiangquchihuoguo")) {
    std::printf("FAIL Case 4: TypeKeys woxiangquchihuoguo failed\n");
    return 1;
  }
  std::string top_cand4;
  {
    weasel::Context ctx;
    std::string unused;
    ParseResponse(client, unused, &ctx);
    if (!ctx.cinfo.candies.empty()) {
      top_cand4 = wtou8(ctx.cinfo.candies[0].str);
    }
    std::printf("Case 4 pre-commit bime: badge=%s pending=%d seq=%llu\n",
                wtou8(ctx.bime.lang_badge).c_str(),
                ctx.bime.pending ? 1 : 0,
                static_cast<unsigned long long>(ctx.bime.seq_id));
    if (ctx.bime.lang_badge != L"[EN]" || !ctx.bime.pending || ctx.bime.seq_id == 0) {
      std::printf("FAIL Case 4: expected badge=[EN] and pending=1 for uncached OOV\n");
      return 1;
    }
  }
  const auto t0 = std::chrono::steady_clock::now();
  const bool ok4 = client.CommitTranslation(0xFFFFFFFFu);
  const auto t1 = std::chrono::steady_clock::now();
  const double elapsed_ms =
      std::chrono::duration<double, std::milli>(t1 - t0).count();
  std::string commit4;
  ParseResponse(client, commit4);
  std::printf("Case 4 (OOV '%s' immediate Shift+Space): commit='%s' elapsed=%.2f ms\n",
              top_cand4.c_str(), commit4.c_str(), elapsed_ms);
  if (!ok4 || commit4.empty() || elapsed_ms > 400.0 ||
      !ContainsAsciiInsensitive(commit4, "hotpot")) {
    std::printf("FAIL Case 4: sync fast-path invalid or >400ms\n");
    return 1;
  }

  // Case 5: CycleTargetLang -> JA, KO, FR, OFF -> back to EN
  struct CycleExpectation {
    const char* name;
    const char* expected_exact;  // nullptr means just non-empty & != "战斗" & != "fight"
  };
  const CycleExpectation cycle_steps[] = {
      {"JA", nullptr},
      {"KO", nullptr},
      {"FR", nullptr},
      {"OFF", "\xE6\x88\x98\xE6\x96\x97"},  // "战斗"
  };
  for (const auto& step : cycle_steps) {
    client.CycleTargetLang();
    if (!TypeKeys(client, "zhandou")) {
      std::printf("FAIL Case 5 (%s): TypeKeys failed\n", step.name);
      return 1;
    }
    {
      std::string unused;
      ParseResponse(client, unused);
    }
    if (!client.CommitTranslation(0xFFFFFFFFu)) {
      std::printf("FAIL Case 5 (%s): CommitTranslation failed\n", step.name);
      return 1;
    }
    std::string c5;
    ParseResponse(client, c5);
    std::printf("Case 5 (%s): commit='%s'\n", step.name, c5.c_str());
    if (c5.empty()) {
      std::printf("FAIL Case 5 (%s): empty commit\n", step.name);
      return 1;
    }
    if (step.expected_exact) {
      if (c5 != step.expected_exact) {
        std::printf("FAIL Case 5 (%s): expected '%s', got '%s'\n",
                    step.name, step.expected_exact, c5.c_str());
        return 1;
      }
    } else {
      if (c5 == "\xE6\x88\x98\xE6\x96\x97" || c5 == "fight") {
        std::printf("FAIL Case 5 (%s): did not translate into target language ('%s')\n",
                    step.name, c5.c_str());
        return 1;
      }
    }
  }
  // Cycle back to EN
  client.CycleTargetLang();
  {
    std::string unused;
    ParseResponse(client, unused);
  }

  // Case 7: ResponseParser bime.* on CycleTargetLang + SetBilingualHwnd + WM_WEASEL_TRANSLATION_READY + SyncBilingual()
  {
    if (!TypeKeys(client, "zhandou")) {
      std::printf("FAIL Case 7: TypeKeys zhandou failed\n");
      return 1;
    }
    {
      weasel::Context ctx;
      std::string unused;
      ParseResponse(client, unused, &ctx);
      if (ctx.bime.lang_badge != L"[EN]" || ctx.bime.sub_texts.empty() ||
          ctx.bime.sub_texts[0] != L"fight") {
        std::printf("FAIL Case 7: expected [EN]/fight before cycle\n");
        return 1;
      }
    }
    if (!client.CycleTargetLang()) {
      std::printf("FAIL Case 7: CycleTargetLang() returned false\n");
      return 1;
    }
    {
      weasel::Context ctx;
      std::string unused;
      ParseResponse(client, unused, &ctx);
      std::printf("Case 7 CycleTargetLang while composing: badge=%s sub0='%s'\n",
                  wtou8(ctx.bime.lang_badge).c_str(),
                  ctx.bime.sub_texts.empty()
                      ? ""
                      : wtou8(ctx.bime.sub_texts[0]).c_str());
      if (ctx.bime.lang_badge != L"[JA]" || ctx.bime.sub_texts.empty() ||
          ctx.bime.sub_texts[0].empty() || ctx.bime.sub_texts[0] == L"fight") {
        std::printf("FAIL Case 7: CycleTargetLang did not return [JA] bime.* state\n");
        return 1;
      }
    }
    client.ClearComposition();
    // Cycle JA -> KO -> FR -> OFF -> EN
    for (int i = 0; i < 4; ++i) {
      if (client.CycleTargetLang()) {
        std::string unused;
        ParseResponse(client, unused);
      }
    }

    HWND notify_hwnd = CreateWindowW(
        L"STATIC", L"BimeTestNotify", WS_OVERLAPPED, 0, 0, 10, 10, nullptr,
        nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!notify_hwnd) {
      std::printf("FAIL Case 7: CreateWindowW failed\n");
      return 1;
    }
    client.SetBilingualHwnd(notify_hwnd);

    if (!TypeKeys(client, "woxiangmaiyibenshu")) {
      DestroyWindow(notify_hwnd);
      std::printf("FAIL Case 7: TypeKeys woxiangmaiyibenshu failed\n");
      return 1;
    }
    weasel::Context oov_ctx;
    {
      std::string unused;
      ParseResponse(client, unused, &oov_ctx);
    }
    std::printf("Case 7 OOV initial: badge=%s pending=%d seq=%llu\n",
                wtou8(oov_ctx.bime.lang_badge).c_str(),
                oov_ctx.bime.pending ? 1 : 0,
                static_cast<unsigned long long>(oov_ctx.bime.seq_id));
    if (oov_ctx.bime.lang_badge != L"[EN]" || !oov_ctx.bime.pending) {
      DestroyWindow(notify_hwnd);
      std::printf("FAIL Case 7: expected [EN] and pending=1 for woxiangmaiyibenshu\n");
      return 1;
    }

    bool got_ready_msg = false;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(3000);
    while (std::chrono::steady_clock::now() < deadline) {
      MSG msg{};
      while (PeekMessageW(&msg, notify_hwnd, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_WEASEL_TRANSLATION_READY) {
          got_ready_msg = true;
        }
        DispatchMessageW(&msg);
      }
      if (got_ready_msg) {
        break;
      }
      Sleep(20);
    }
    if (!got_ready_msg) {
      DestroyWindow(notify_hwnd);
      std::printf("FAIL Case 7: did not receive WM_WEASEL_TRANSLATION_READY on registered HWND\n");
      return 1;
    }

    if (!client.SyncBilingual()) {
      DestroyWindow(notify_hwnd);
      std::printf("FAIL Case 7: SyncBilingual() returned false\n");
      return 1;
    }
    weasel::Context synced_ctx;
    {
      std::string unused;
      ParseResponse(client, unused, &synced_ctx);
    }
    const std::string synced_sub0 =
        synced_ctx.bime.sub_texts.empty()
            ? ""
            : wtou8(synced_ctx.bime.sub_texts[0]);
    std::printf("Case 7 SyncBilingual after WM_WEASEL_TRANSLATION_READY: pending=%d sub0='%s'\n",
                synced_ctx.bime.pending ? 1 : 0, synced_sub0.c_str());
    if (synced_ctx.bime.pending || synced_sub0.empty() ||
        !ContainsAsciiInsensitive(synced_sub0, "book")) {
      DestroyWindow(notify_hwnd);
      std::printf("FAIL Case 7: SyncBilingual did not deliver completed translation\n");
      return 1;
    }
    client.ClearComposition();

    // Also verify SyncBilingual on woxiangquchihuoguo returns hotpot translation.
    if (!TypeKeys(client, "woxiangquchihuoguo")) {
      DestroyWindow(notify_hwnd);
      std::printf("FAIL Case 7: TypeKeys woxiangquchihuoguo failed\n");
      return 1;
    }
    {
      std::string unused;
      ParseResponse(client, unused);
    }
    if (!client.SyncBilingual()) {
      DestroyWindow(notify_hwnd);
      std::printf("FAIL Case 7: SyncBilingual(hotpot) returned false\n");
      return 1;
    }
    weasel::Context hotpot_ctx;
    {
      std::string unused;
      ParseResponse(client, unused, &hotpot_ctx);
    }
    const std::string hotpot_sub0 =
        hotpot_ctx.bime.sub_texts.empty()
            ? ""
            : wtou8(hotpot_ctx.bime.sub_texts[0]);
    std::printf("Case 7 SyncBilingual(hotpot): badge=%s pending=%d sub0='%s'\n",
                wtou8(hotpot_ctx.bime.lang_badge).c_str(),
                hotpot_ctx.bime.pending ? 1 : 0, hotpot_sub0.c_str());
    if (hotpot_ctx.bime.lang_badge != L"[EN]" ||
        !ContainsAsciiInsensitive(hotpot_sub0, "hotpot")) {
      DestroyWindow(notify_hwnd);
      std::printf("FAIL Case 7: SyncBilingual(hotpot) did not return hotpot translation\n");
      return 1;
    }
    client.ClearComposition();
    client.SetBilingualHwnd(nullptr);
    DestroyWindow(notify_hwnd);
  }

  // Case 6: SetPasswordMode(true) -> ZERO Tier 1 and ZERO Tier 2 calls in server log
  const BimeLogCounters before_pw = ReadLatestBimeCounters(env.bime_log);
  client.SetPasswordMode(true);
  if (!TypeKeys(client, "zhandou")) {
    std::printf("FAIL Case 6: TypeKeys in password mode failed\n");
    return 1;
  }
  {
    std::string unused;
    ParseResponse(client, unused);
  }
  const BimeLogCounters during_pw = ReadLatestBimeCounters(env.bime_log);
  if (!client.CommitTranslation(0xFFFFFFFFu)) {
    std::printf("FAIL Case 6: CommitTranslation in password mode failed\n");
    return 1;
  }
  std::string commit6;
  ParseResponse(client, commit6);
  const BimeLogCounters after_pw = ReadLatestBimeCounters(env.bime_log);
  client.SetPasswordMode(false);

  std::printf(
      "Case 6 (PasswordMode): silent=%d before=(%llu,%llu,%llu) during=(%llu,%llu,%llu) after=(%llu,%llu,%llu) fallback_commit='%s'\n",
      during_pw.silent,
      static_cast<unsigned long long>(before_pw.tier1),
      static_cast<unsigned long long>(before_pw.tier2_async),
      static_cast<unsigned long long>(before_pw.tier2_sync),
      static_cast<unsigned long long>(during_pw.tier1),
      static_cast<unsigned long long>(during_pw.tier2_async),
      static_cast<unsigned long long>(during_pw.tier2_sync),
      static_cast<unsigned long long>(after_pw.tier1),
      static_cast<unsigned long long>(after_pw.tier2_async),
      static_cast<unsigned long long>(after_pw.tier2_sync),
      commit6.c_str());

  if (!before_pw.found || !during_pw.found || !after_pw.found ||
      during_pw.silent != 1 ||
      after_pw.tier1 != before_pw.tier1 ||
      after_pw.tier2_async != before_pw.tier2_async ||
      after_pw.tier2_sync != before_pw.tier2_sync ||
      commit6 != "\xE6\x88\x98\xE6\x96\x97") {
    std::printf("FAIL Case 6: password mode leaked Tier 1/2 call or failed fallback\n");
    return 1;
  }

  // Case 8: Maintenance roundtrip preserves bilingual translation + direct-commit '、' & ASCII punct adaptation
  client.EndSession();
  client.StartMaintenance();
  client.EndMaintenance();
  client.StartSession();
  {
    std::string unused;
    ParseResponse(client, unused);
  }
  client.TrayCommand(ID_WEASELTRAY_DISABLE_ASCII);
  if (!TypeKeys(client, "fanyine")) {
    std::printf("FAIL Case 8: TypeKeys after EndMaintenance failed\n");
    return 1;
  }
  weasel::Context post_maint_ctx;
  weasel::Status post_maint_status;
  {
    std::string unused;
    ParseResponse(client, unused, &post_maint_ctx, &post_maint_status);
  }
  if (!client.CommitTranslation(0xFFFFFFFFu)) {
    std::printf("FAIL Case 8: CommitTranslation after EndMaintenance failed\n");
    return 1;
  }
  std::string commit8;
  ParseResponse(client, commit8);
  std::printf("Case 8 (Post-Maintenance): badge=%s commit='%s'\n",
              wtou8(post_maint_ctx.bime.lang_badge).c_str(), commit8.c_str());
  if (post_maint_ctx.bime.lang_badge != L"[EN]" ||
      commit8.empty() || !IsAsciiPrintable(commit8)) {
    std::printf("FAIL Case 8: Bilingual translation was lost across StartMaintenance/EndMaintenance\n");
    return 1;
  }

  // Test '\' in Chinese mode directly commits '、' (no candidate selection popup!)
  {
    const BOOL handled_zh_bs = client.ProcessKeyEvent(
        weasel::KeyEvent(static_cast<UINT>('\\'), 0));
    weasel::Context bs_zh_ctx;
    weasel::Status bs_zh_status;
    std::string bs_zh_commit;
    ParseResponse(client, bs_zh_commit, &bs_zh_ctx, &bs_zh_status);
    std::printf("Case 8 (Punct ZH '\\'): handled=%d composing=%d cands=%zu commit='%s'\n",
                handled_zh_bs ? 1 : 0, bs_zh_status.composing ? 1 : 0,
                bs_zh_ctx.cinfo.candies.size(), bs_zh_commit.c_str());
    if (!handled_zh_bs || bs_zh_status.composing ||
        !bs_zh_ctx.cinfo.candies.empty() ||
        bs_zh_commit != "\xE3\x80\x81") {
      std::printf("FAIL Case 8: '\\' did not direct-commit '、' without selection\n");
      return 1;
    }

    // In ASCII mode, '\' passes through directly without Chinese conversion or popup.
    client.TrayCommand(ID_WEASELTRAY_ENABLE_ASCII);
    const BOOL handled_en_bs = client.ProcessKeyEvent(
        weasel::KeyEvent(static_cast<UINT>('\\'), 0));
    weasel::Context bs_en_ctx;
    weasel::Status bs_en_status;
    std::string bs_en_commit;
    ParseResponse(client, bs_en_commit, &bs_en_ctx, &bs_en_status);
    std::printf("Case 8 (Punct EN '\\'): handled=%d composing=%d cands=%zu commit='%s'\n",
                handled_en_bs ? 1 : 0, bs_en_status.composing ? 1 : 0,
                bs_en_ctx.cinfo.candies.size(), bs_en_commit.c_str());
    if (handled_en_bs || bs_en_status.composing || !bs_en_ctx.cinfo.candies.empty()) {
      std::printf("FAIL Case 8: '\\' in ASCII mode was intercepted unexpectedly\n");
      return 1;
    }
    client.TrayCommand(ID_WEASELTRAY_DISABLE_ASCII);
  }

  client.FocusOut();
  client.EndSession();
  client.ShutdownServer();
  client.Disconnect();

  env.Cleanup();
  std::printf("ALL 8 PHASE 2 GOLDEN IPC CASES PASSED!\n");
  return 0;
}
