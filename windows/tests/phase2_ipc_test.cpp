#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <WeaselIPC.h>
#include <WeaselIPCData.h>
#include <KeyEvent.h>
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

std::vector<uint32_t> DecodeUtf8Codepoints(const std::string& s) {
  std::vector<uint32_t> out;
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    uint32_t cp = 0;
    if (c < 0x80) {
      cp = c;
      i += 1;
    } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
      cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
      i += 2;
    } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
      cp = ((c & 0x0F) << 12) |
           ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
           (static_cast<unsigned char>(s[i + 2]) & 0x3F);
      i += 3;
    } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
      cp = ((c & 0x07) << 18) |
           ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
           ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
           (static_cast<unsigned char>(s[i + 3]) & 0x3F);
      i += 4;
    } else {
      cp = c;
      i += 1;
    }
    out.push_back(cp);
  }
  return out;
}

bool IsCommonSimplifiedChar(uint32_t cp) {
  // Whitelist everyday modern GB2312-L2 particle '喔' (U+5594)
  if (cp == 0x5594) {
    return true;
  }
  // Reject non-BMP (CJK Ext-B+), CJK Ext-A, and CJK Compatibility ideographs
  if (cp < 0x4E00 || cp > 0x9FFF) {
    return false;
  }
  wchar_t w = static_cast<wchar_t>(cp);
  char gb[4] = {0};
  BOOL used_default = FALSE;
  const int n = WideCharToMultiByte(936, WC_NO_BEST_FIT_CHARS, &w, 1, gb,
                                    sizeof(gb), nullptr, &used_default);
  if (n != 2 || used_default) {
    return false;
  }
  const unsigned char lead = static_cast<unsigned char>(gb[0]);
  const unsigned char trail = static_cast<unsigned char>(gb[1]);
  // GB2312 Level 1 (3,755 most common Simplified Chinese characters): B0A1..D7F9
  return (lead >= 0xB0 && lead <= 0xD7 && trail >= 0xA1 && trail <= 0xFE &&
          !(lead == 0xD7 && trail >= 0xFA));
}

bool AllCjkCharsCommon(const std::string& utf8) {
  const auto cps = DecodeUtf8Codepoints(utf8);
  if (cps.empty()) {
    return false;
  }
  for (uint32_t cp : cps) {
    if (cp >= 0x80 && !IsCommonSimplifiedChar(cp)) {
      return false;
    }
  }
  return true;
}

size_t Utf8EditDistance(const std::string& a_utf8, const std::string& b_utf8) {
  const auto a = DecodeUtf8Codepoints(a_utf8);
  const auto b = DecodeUtf8Codepoints(b_utf8);
  const size_t n = a.size();
  const size_t m = b.size();
  std::vector<size_t> dp(m + 1);
  for (size_t j = 0; j <= m; ++j)
    dp[j] = j;
  for (size_t i = 1; i <= n; ++i) {
    size_t prev = dp[0];
    dp[0] = i;
    for (size_t j = 1; j <= m; ++j) {
      size_t tmp = dp[j];
      if (a[i - 1] == b[j - 1]) {
        dp[j] = prev;
      } else {
        dp[j] = 1 + (std::min)({prev, dp[j], dp[j - 1]});
      }
      prev = tmp;
    }
  }
  return dp[m];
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

  // Copy Simplified Chinese Rime custom configs, modern lexicon (cn_dicts) & Qwen Octagram .gram from assets/rime/
  fs::copy(env.repo_root / L"assets\\rime", env.smoke_user,
           fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
  if (ec) {
    std::printf("FAIL: recursive copy of assets\\rime failed (ec=%d)\n", ec.value());
    return 1;
  }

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
      (!ContainsAsciiInsensitive(commit4, "hotpot") &&
       !ContainsAsciiInsensitive(commit4, "hot pot"))) {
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
        (!ContainsAsciiInsensitive(hotpot_sub0, "hotpot") &&
         !ContainsAsciiInsensitive(hotpot_sub0, "hot pot"))) {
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

  // Case 9: Pinyin typo / adjacent-letter transposition tolerance + live [EN] translation
  {
    struct TypoExpectation {
      const char* keys;
      const char* expected_zh;
      const char* expected_en_sub1;
      const char* expected_en_sub2;
      size_t max_rank;  // 0-based inclusive max index
    };
    const TypoExpectation typo_cases[] = {
        {"kaisih", "\xE5\xBC\x80\xE5\xA7\x8B", "begin", "start", 2},          // 开始
        {"zhognwen", "\xE4\xB8\xAD\xE6\x96\x87", "chinese", nullptr, 2},      // 中文
        {"nihoa", "\xE4\xBD\xA0\xE5\xA5\xBD", "hello", "hi", 2},              // 你好
        {"xihuna", "\xE5\x96\x9C\xE6\xAC\xA2", "like", "fond", 2},            // 喜欢
        {"shijei", "\xE4\xB8\x96\xE7\x95\x8C", "world", nullptr, 2},          // 世界
        {"sihjie", "\xE4\xB8\x96\xE7\x95\x8C", "world", nullptr, 2},          // 世界
    };
    for (const auto& tc : typo_cases) {
      if (!TypeKeys(client, tc.keys)) {
        std::printf("FAIL Case 9: TypeKeys '%s' failed\n", tc.keys);
        return 1;
      }
      weasel::Context ctx;
      std::string unused;
      ParseResponse(client, unused, &ctx);
      size_t found_idx = static_cast<size_t>(-1);
      for (size_t i = 0; i < ctx.cinfo.candies.size(); ++i) {
        if (wtou8(ctx.cinfo.candies[i].str) == tc.expected_zh) {
          found_idx = i;
          break;
        }
      }
      std::string matched_sub;
      if (found_idx != static_cast<size_t>(-1) &&
          found_idx < ctx.bime.sub_texts.size()) {
        matched_sub = wtou8(ctx.bime.sub_texts[found_idx]);
      }
      std::printf("Case 9 (Typo '%s'): badge=%s rank=%s cand='%s' sub='%s'\n",
                  tc.keys, wtou8(ctx.bime.lang_badge).c_str(),
                  found_idx == static_cast<size_t>(-1)
                      ? "MISS"
                      : std::to_string(found_idx + 1).c_str(),
                  found_idx == static_cast<size_t>(-1)
                      ? ""
                      : wtou8(ctx.cinfo.candies[found_idx].str).c_str(),
                  matched_sub.c_str());
      const bool en_ok =
          (tc.expected_en_sub1 &&
           ContainsAsciiInsensitive(matched_sub, tc.expected_en_sub1)) ||
          (tc.expected_en_sub2 &&
           ContainsAsciiInsensitive(matched_sub, tc.expected_en_sub2));
      if (ctx.bime.lang_badge != L"[EN]" ||
          found_idx == static_cast<size_t>(-1) || found_idx > tc.max_rank ||
          !en_ok) {
        std::printf("FAIL Case 9: typo '%s' did not yield expected ZH+EN\n",
                    tc.keys);
        return 1;
      }
      // Verify Shift+Space / CommitTranslation commits the English translation for kaisih
      if (std::string(tc.keys) == "kaisih") {
        if (!client.CommitTranslation(static_cast<DWORD>(found_idx))) {
          std::printf("FAIL Case 9: CommitTranslation for kaisih failed\n");
          return 1;
        }
        std::string commit_k;
        ParseResponse(client, commit_k);
        std::printf("Case 9 (kaisih CommitTranslation): commit='%s'\n",
                    commit_k.c_str());
        if (!ContainsAsciiInsensitive(commit_k, "begin") &&
            !ContainsAsciiInsensitive(commit_k, "start")) {
          std::printf("FAIL Case 9: kaisih commit '%s' not begin/start\n",
                      commit_k.c_str());
          return 1;
        }
      } else {
        client.ClearComposition();
      }
    }
  }

  // Case 10: Exact-match #1 preservation + collision-safe spelling/transposition tolerance.
  // Start a clean session so Case 9's CommitTranslation("开始") commit_history does not
  // trigger contextual_suggestions ("开始"+"zhandou"->"颤抖") during standalone exact-match checks.
  client.FocusOut();
  client.EndSession();
  client.StartSession();
  client.FocusIn();
  {
    std::string unused;
    ParseResponse(client, unused);
  }
  client.TrayCommand(ID_WEASELTRAY_DISABLE_ASCII);
  // Note: Broad dialect fuzzy pairs (z/zh, c/ch, s/sh, an/ang, en/eng, in/ing, n/l, r/l) and
  // QWERTY neighbor corrector (enable_correction) were intentionally removed because they
  // empirically degraded 18-sentence exact top-1 accuracy from 83.3% down to 55.6% (corrupting
  // exact typing such as 但是->当时, 你->里, 离线->理想, 拿->啦, 公司->公是, 附近->服经).
  // Collision-safe adjacent-letter transpositions (Case 9 + below) and v/u normalization remain active.
  {
    struct ExactCheck {
      const char* keys;
      const char* expected_top1;
    };
    const ExactCheck exact_cases[] = {
        {"zhandou", "\xE6\x88\x98\xE6\x96\x97"},    // 战斗
        {"kaishi", "\xE5\xBC\x80\xE5\xA7\x8B"},     // 开始
        {"nihao", "\xE4\xBD\xA0\xE5\xA5\xBD"},      // 你好
        {"zhongwen", "\xE4\xB8\xAD\xE6\x96\x87"},   // 中文
    };
    for (const auto& ec_item : exact_cases) {
      if (!TypeKeys(client, ec_item.keys)) {
        std::printf("FAIL Case 10: TypeKeys exact '%s' failed\n", ec_item.keys);
        return 1;
      }
      weasel::Context ctx;
      std::string unused;
      ParseResponse(client, unused, &ctx);
      const std::string top1 =
          ctx.cinfo.candies.empty() ? "" : wtou8(ctx.cinfo.candies[0].str);
      std::printf("Case 10 (Exact '%s'): top1='%s'\n", ec_item.keys,
                  top1.c_str());
      client.ClearComposition();
      if (top1 != ec_item.expected_top1) {
        std::printf("FAIL Case 10: exact '%s' lost #1 rank (got '%s')\n",
                    ec_item.keys, top1.c_str());
        return 1;
      }
    }

    struct SpellingCheck {
      const char* keys;
      const char* expected_zh;
    };
    const SpellingCheck spelling_cases[] = {
        {"kaisih", "\xE5\xBC\x80\xE5\xA7\x8B"},     // sh transposition -> 开始
        {"zhognwen", "\xE4\xB8\xAD\xE6\x96\x87"},   // ong transposition -> 中文
        {"fagnfa", "\xE6\x96\xB9\xE6\xB3\x95"},     // ang transposition -> 方法
        {"renmni", "\xE4\xBA\xBA\xE6\xB0\x91"},     // in transposition -> 人民
        {"ruguo", "\xE5\xA6\x82\xE6\x9E\x9C"},      // exact 如果
        {"lveguo", "\xE7\x95\xA5\xE8\xBF\x87"},     // v/u spelling -> 略过
        {"lueguo", "\xE7\x95\xA5\xE8\xBF\x87"},     // u/v spelling -> 略过
    };
    for (const auto& sc : spelling_cases) {
      if (!TypeKeys(client, sc.keys)) {
        std::printf("FAIL Case 10: TypeKeys spelling '%s' failed\n", sc.keys);
        return 1;
      }
      weasel::Context ctx;
      std::string unused;
      ParseResponse(client, unused, &ctx);
      size_t found_idx = static_cast<size_t>(-1);
      for (size_t i = 0; i < ctx.cinfo.candies.size(); ++i) {
        if (wtou8(ctx.cinfo.candies[i].str) == sc.expected_zh) {
          found_idx = i;
          break;
        }
      }
      std::printf("Case 10 (Spelling '%s'): rank=%s cand='%s'\n", sc.keys,
                  found_idx == static_cast<size_t>(-1)
                      ? "MISS"
                      : std::to_string(found_idx + 1).c_str(),
                  found_idx == static_cast<size_t>(-1)
                      ? ""
                      : wtou8(ctx.cinfo.candies[found_idx].str).c_str());
      client.ClearComposition();
      if (found_idx == static_cast<size_t>(-1) || found_idx > 2) {
        std::printf("FAIL Case 10: spelling '%s' did not find expected candidate in top 3\n",
                    sc.keys);
        return 1;
      }
    }
  }

  // Case 11: Comprehensive 18 long & complex modern Chinese sentence accuracy verification
  {
    struct SentenceCase {
      const char* pinyin;
      const char* expected_utf8;
    };
    const SentenceCase sentences[] = {
        {"jintianxiawusandianwomenkaihuitaolunyixiazhegexiangmudejindu",
         "今天下午三点我们开会讨论一下这个项目的进度"},
        {"zhegeshurufadefanyisuduhenkuaierqiezhunquelvhengao",
         "这个输入法的翻译速度很快而且准确率很高"},
        {"mingtianzhongwuyiqiquchihuoguozenmeyang",
         "明天中午一起去吃火锅怎么样"},
        {"qingbangwojianchayixiazheduandaimayoumeiyoushenmewenti",
         "请帮我检查一下这段代码有没有什么问题"},
        {"suirantianqibushihenhaodanshiwomenhaishijuedingchumen",
         "虽然天气不是很好但是我们还是决定出门"},
        {"wogangcaikandaozhegegongnengjuedefeichangshiyong",
         "我刚才看到这个功能觉得非常实用"},
        {"niyijinganzhuanghaozuixinbanbendeshurufalema",
         "你已经安装好最新版本的输入法了吗"},
        {"ruguoyudaorenhewentiqingjishilianxiwomen",
         "如果遇到任何问题请及时联系我们"},
        {"xianzairengongzhinengjishufazhandefeichangxunsu",
         "现在人工智能技术发展得非常迅速"},
        {"woxiangbaozhengmeicigengxindounenggengjiawending",
         "我想保证每次更新都能更加稳定"},
        {"dajiazhoumoyoushenmeanpai",
         "大家周末有什么安排"},
        {"zhuyishijianbuyaochidaole",
         "注意时间不要迟到了"},
        {"zhegejiekoudexiangyingshijianxuyaoyouhuayixia",
         "这个接口的响应时间需要优化一下"},
        {"zuijindegongzuoyaliyouxiedaxiangxiuxijitian",
         "最近的工作压力有些大想休息几天"},
        {"fanyishurufarangdazigengjiagaoxiao",
         "翻译输入法让打字更加高效"},
        {"womengongsizhengzaikaifayikuanquanxindelixianshuangyushurufa",
         "我们公司正在开发一款全新的离线双语输入法"},
        {"mingtianzaoshangbadianguolaiwozhelinahetong",
         "明天早上八点过来我这里拿合同"},
        {"qingwenfujinyoumeiyouhaochidechuancaiguan",
         "请问附近有没有好吃的川菜馆"},
    };
    size_t exact_matches = 0;
    size_t total_chars = 0;
    size_t total_edits = 0;
    for (size_t idx = 0; idx < std::size(sentences); ++idx) {
      const auto& sc = sentences[idx];
      if (!TypeKeys(client, sc.pinyin)) {
        std::printf("FAIL Case 11: TypeKeys[%zu] failed\n", idx + 1);
        return 1;
      }
      weasel::Context ctx;
      std::string unused;
      ParseResponse(client, unused, &ctx);
      const std::string top1 =
          ctx.cinfo.candies.empty() ? "" : wtou8(ctx.cinfo.candies[0].str);
      const bool exact = (top1 == sc.expected_utf8);
      if (exact) {
        ++exact_matches;
      }
      const size_t exp_len = DecodeUtf8Codepoints(sc.expected_utf8).size();
      const size_t ed = Utf8EditDistance(sc.expected_utf8, top1);
      total_chars += exp_len;
      total_edits += ed;
      const double sent_acc =
          exp_len == 0 ? 0.0
                       : (std::max)(0.0, 1.0 - static_cast<double>(ed) / exp_len) * 100.0;
      std::printf("Case 11 [%02zu] %s (%.1f%%): exp='%s' got='%s'\n",
                  idx + 1, exact ? "EXACT" : "DIFF ", sent_acc,
                  sc.expected_utf8, top1.c_str());
      client.ClearComposition();
      if (sent_acc < 90.0) {
        std::printf("FAIL Case 11: sentence [%02zu] char accuracy %.1f%% < 90.0%%\n",
                    idx + 1, sent_acc);
        return 1;
      }
    }
    const double overall_acc =
        total_chars == 0
            ? 0.0
            : (std::max)(0.0, 1.0 - static_cast<double>(total_edits) / total_chars) * 100.0;
    std::printf("Case 11 SUMMARY: exact=%zu/%zu (%.1f%%), char_acc=%.2f%% (ed=%zu/%zu)\n",
                exact_matches, std::size(sentences),
                100.0 * static_cast<double>(exact_matches) / std::size(sentences),
                overall_acc, total_edits, total_chars);
    if (exact_matches < 14 || overall_acc < 95.0) {
      std::printf("FAIL Case 11: expected >=14/18 exact and >=95.0%% char_acc\n");
      return 1;
    }
  }

  // Case 12: Shift+Space / Ctrl+Shift+L must NOT accidentally switch to English (ascii_mode),
  // while a normal bare Shift_L tap MUST still toggle Chinese <-> English!
  {
    // Ensure we start in Chinese mode (ascii_mode = false)
    client.TrayCommand(ID_WEASELTRAY_DISABLE_ASCII);

    // 12a: zhandou -> Shift_L Down -> CommitTranslation -> Shift_L Up => MUST stay Chinese!
    if (!TypeKeys(client, "zhandou")) {
      std::printf("FAIL Case 12a: TypeKeys zhandou failed\n");
      return 1;
    }
    {
      std::string unused;
      ParseResponse(client, unused);
    }
    client.ProcessKeyEvent(weasel::KeyEvent(ibus::Shift_L, 0));
    {
      std::string unused;
      ParseResponse(client, unused);
    }
    if (!client.CommitTranslation(0xFFFFFFFFu)) {
      std::printf("FAIL Case 12a: CommitTranslation failed\n");
      return 1;
    }
    std::string commit12a;
    weasel::Status st12a_commit;
    ParseResponse(client, commit12a, nullptr, &st12a_commit);
    // Simulate trailing Shift_L KeyUp arriving at server even without TSF suppression
    client.ProcessKeyEvent(
        weasel::KeyEvent(ibus::Shift_L, ibus::RELEASE_MASK | ibus::SHIFT_MASK));
    weasel::Status st12a_after_up;
    {
      std::string unused;
      ParseResponse(client, unused, nullptr, &st12a_after_up);
    }
    std::printf(
        "Case 12a (Shift_L Down -> CommitTranslation -> Shift_L Up): commit='%s' ascii_after_commit=%d ascii_after_up=%d\n",
        commit12a.c_str(), st12a_commit.ascii_mode ? 1 : 0,
        st12a_after_up.ascii_mode ? 1 : 0);
    if (commit12a != "fight" || st12a_commit.ascii_mode ||
        st12a_after_up.ascii_mode) {
      std::printf("FAIL Case 12a: Shift+Space accidentally switched to English mode!\n");
      return 1;
    }

    // Verify typing 'nihao' immediately after STILL produces Chinese '你好'
    if (!TypeKeys(client, "nihao")) {
      std::printf("FAIL Case 12a: TypeKeys nihao failed\n");
      return 1;
    }
    weasel::Context nihao_ctx;
    weasel::Status nihao_st;
    {
      std::string unused;
      ParseResponse(client, unused, &nihao_ctx, &nihao_st);
    }
    const std::string nihao_top1 =
        nihao_ctx.cinfo.candies.empty() ? "" : wtou8(nihao_ctx.cinfo.candies[0].str);
    std::printf("Case 12a post-Shift+Space 'nihao': ascii=%d composing=%d top1='%s'\n",
                nihao_st.ascii_mode ? 1 : 0, nihao_st.composing ? 1 : 0,
                nihao_top1.c_str());
    if (nihao_st.ascii_mode || !nihao_st.composing ||
        nihao_top1 != "\xE4\xBD\xA0\xE5\xA5\xBD") {
      std::printf("FAIL Case 12a: typing 'nihao' after Shift+Space did not produce Chinese '你好'\n");
      return 1;
    }

    // 12b: While composing 'nihao', Shift_L Down -> CycleTargetLang -> Shift_L Up
    // MUST stay Chinese AND preserve active composition!
    client.ProcessKeyEvent(weasel::KeyEvent(ibus::Shift_L, 0));
    {
      std::string unused;
      ParseResponse(client, unused);
    }
    if (!client.CycleTargetLang()) {
      std::printf("FAIL Case 12b: CycleTargetLang failed\n");
      return 1;
    }
    weasel::Context cyc_ctx;
    weasel::Status cyc_st;
    {
      std::string unused;
      ParseResponse(client, unused, &cyc_ctx, &cyc_st);
    }
    client.ProcessKeyEvent(
        weasel::KeyEvent(ibus::Shift_L, ibus::RELEASE_MASK | ibus::SHIFT_MASK));
    weasel::Context cyc_after_ctx;
    weasel::Status cyc_after_st;
    {
      std::string unused;
      ParseResponse(client, unused, &cyc_after_ctx, &cyc_after_st);
    }
    std::printf(
        "Case 12b (Shift_L Down -> CycleTargetLang while composing -> Shift_L Up): badge=%s composing=%d ascii=%d\n",
        wtou8(cyc_ctx.bime.lang_badge).c_str(), cyc_after_st.composing ? 1 : 0,
        cyc_after_st.ascii_mode ? 1 : 0);
    if (cyc_ctx.bime.lang_badge != L"[JA]" || !cyc_after_st.composing ||
        cyc_after_st.ascii_mode) {
      std::printf("FAIL Case 12b: Ctrl+Shift+L broke composition or switched to English mode!\n");
      return 1;
    }
    client.ClearComposition();
    // Restore EN language (JA -> KO -> FR -> OFF -> EN)
    for (int i = 0; i < 4; ++i) {
      if (client.CycleTargetLang()) {
        std::string unused;
        ParseResponse(client, unused);
      }
    }

    // 12c: Normal bare Shift_L Down + Shift_L Up WITHOUT hotkey MUST STILL toggle ascii_mode!
    client.ProcessKeyEvent(weasel::KeyEvent(ibus::Shift_L, 0));
    {
      std::string unused;
      ParseResponse(client, unused);
    }
    client.ProcessKeyEvent(
        weasel::KeyEvent(ibus::Shift_L, ibus::RELEASE_MASK | ibus::SHIFT_MASK));
    weasel::Status bare1_st;
    {
      std::string unused;
      ParseResponse(client, unused, nullptr, &bare1_st);
    }
    // Tap bare Shift_L again to toggle back to Chinese
    client.ProcessKeyEvent(weasel::KeyEvent(ibus::Shift_L, 0));
    {
      std::string unused;
      ParseResponse(client, unused);
    }
    client.ProcessKeyEvent(
        weasel::KeyEvent(ibus::Shift_L, ibus::RELEASE_MASK | ibus::SHIFT_MASK));
    weasel::Status bare2_st;
    {
      std::string unused;
      ParseResponse(client, unused, nullptr, &bare2_st);
    }
    std::printf(
        "Case 12c (Bare Shift_L toggle): after_tap1_ascii=%d after_tap2_ascii=%d\n",
        bare1_st.ascii_mode ? 1 : 0, bare2_st.ascii_mode ? 1 : 0);
    if (!bare1_st.ascii_mode || bare2_st.ascii_mode) {
      std::printf("FAIL Case 12c: Bare Shift_L tap no longer toggles Chinese <-> English!\n");
      return 1;
    }
  }

  // Case 13: v0.3.0 upgrades (13a common-freq ordering & zero rare chars,
  // 13b personal habit learning via Space AND Shift+Space, 13c mixed CN/EN typing & translation)
  {
    client.TrayCommand(ID_WEASELTRAY_DISABLE_ASCII);

    // 13a: woxihuanni top-7 coherence & zero rare chars on common single syllables
    {
      if (!TypeKeys(client, "woxihuanni")) {
        std::printf("FAIL Case 13a: TypeKeys woxihuanni failed\n");
        return 1;
      }
      weasel::Context ctx;
      std::string unused;
      ParseResponse(client, unused, &ctx);
      std::printf("Case 13a (woxihuanni top-%zu):", ctx.cinfo.candies.size());
      for (size_t i = 0; i < ctx.cinfo.candies.size(); ++i) {
        std::printf(" [%zu]=%s", i + 1, wtou8(ctx.cinfo.candies[i].str).c_str());
      }
      std::printf("\n");
      client.ClearComposition();

      if (ctx.cinfo.candies.size() < 2 ||
          wtou8(ctx.cinfo.candies[0].str) != "\xE6\x88\x91\xE5\x96\x9C\xE6\xAC\xA2\xE4\xBD\xA0" ||  // 我喜欢你
          wtou8(ctx.cinfo.candies[1].str) != "\xE6\x88\x91\xE5\x96\x9C\xE6\xAC\xA2") {              // 我喜欢
        std::printf("FAIL Case 13a: woxihuanni top-2 must be '我喜欢你', '我喜欢'\n");
        return 1;
      }
      const char* banned_frags[] = {
          "\xE6\x88\x91\xE5\x96\x9C\xE6\xAC\xA2\xE4\xBD\xA0\xE7\x9A\x84",  // 我喜欢你的
          "\xE6\x88\x91\xE7\xB3\xBB",                                      // 我系
          "\xE6\x88\x91\xE6\xB4\x97",                                      // 我洗
          "\xE6\x88\x91\xE5\x96\x9C",                                      // 我喜
      };
      for (size_t i = 0; i < ctx.cinfo.candies.size() && i < 7; ++i) {
        const std::string cand = wtou8(ctx.cinfo.candies[i].str);
        if (!AllCjkCharsCommon(cand)) {
          std::printf("FAIL Case 13a: rare/non-common char in woxihuanni[%zu]='%s'\n",
                      i + 1, cand.c_str());
          return 1;
        }
        for (const char* bad : banned_frags) {
          if (cand == bad) {
            std::printf("FAIL Case 13a: awkward fragment '%s' in woxihuanni top-7\n",
                        cand.c_str());
            return 1;
          }
        }
      }

      const char* common_syllables[] = {
          "shi", "yi", "ji", "li", "de", "wo", "zai", "shuo"};
      const char* banned_rare_chars[] = {
          "\xE5\xB1\x8E",  // 屎
          "\xE5\x98\x9A",  // 嘚
          "\xE9\x94\x9D",  // 锝
          "\xE5\x80\xAD",  // 倭
          "\xE9\x93\x84",  // 铄
          "\xE6\xA7\x8A",  // 槊
          "\xE6\x90\xA0",  // 搠
          "\xE7\x94\xBE",  // 甾
      };
      for (const char* syl : common_syllables) {
        if (!TypeKeys(client, syl)) {
          std::printf("FAIL Case 13a: TypeKeys '%s' failed\n", syl);
          return 1;
        }
        weasel::Context sctx;
        ParseResponse(client, unused, &sctx);
        std::printf("Case 13a ('%s' top-%zu):", syl, sctx.cinfo.candies.size());
        for (size_t i = 0; i < sctx.cinfo.candies.size() && i < 7; ++i) {
          std::printf(" %s", wtou8(sctx.cinfo.candies[i].str).c_str());
        }
        std::printf("\n");
        client.ClearComposition();

        if (sctx.cinfo.candies.empty()) {
          std::printf("FAIL Case 13a: empty candidates for '%s'\n", syl);
          return 1;
        }
        for (size_t i = 0; i < sctx.cinfo.candies.size() && i < 7; ++i) {
          const std::string cand = wtou8(sctx.cinfo.candies[i].str);
          if (!AllCjkCharsCommon(cand)) {
            std::printf("FAIL Case 13a: rare/non-common char '%s' at '%s' rank #%zu\n",
                        cand.c_str(), syl, i + 1);
            return 1;
          }
          for (const char* bad : banned_rare_chars) {
            if (cand == bad) {
              std::printf("FAIL Case 13a: banned rare char '%s' at '%s' rank #%zu\n",
                          cand.c_str(), syl, i + 1);
              return 1;
            }
          }
        }
      }
    }

    // 13b: Personal habit learning via BOTH Space AND Shift+Space (CommitTranslation)
    {
      // Part 1: Space commits promote a non-#1 candidate on 'kaishi' to #1
      if (!TypeKeys(client, "kaishi")) {
        std::printf("FAIL Case 13b(Space): TypeKeys kaishi failed\n");
        return 1;
      }
      weasel::Context init_ctx;
      std::string unused;
      ParseResponse(client, unused, &init_ctx);
      client.ClearComposition();
      if (init_ctx.cinfo.candies.size() < 4) {
        std::printf("FAIL Case 13b(Space): expected >=4 candidates for kaishi\n");
        return 1;
      }
      const size_t space_init_idx = 2;  // rank #3 (initially NOT #1)
      const std::string space_target = wtou8(init_ctx.cinfo.candies[space_init_idx].str);
      if (space_target == wtou8(init_ctx.cinfo.candies[0].str)) {
        std::printf("FAIL Case 13b(Space): target already #1\n");
        return 1;
      }
      for (int rep = 0; rep < 3; ++rep) {
        if (!TypeKeys(client, "kaishi")) {
          std::printf("FAIL Case 13b(Space): rep %d TypeKeys failed\n", rep + 1);
          return 1;
        }
        weasel::Context rctx;
        ParseResponse(client, unused, &rctx);
        size_t cur_idx = static_cast<size_t>(-1);
        for (size_t i = 0; i < rctx.cinfo.candies.size(); ++i) {
          if (wtou8(rctx.cinfo.candies[i].str) == space_target) {
            cur_idx = i;
            break;
          }
        }
        if (cur_idx == static_cast<size_t>(-1)) {
          std::printf("FAIL Case 13b(Space): target '%s' missing on rep %d\n",
                      space_target.c_str(), rep + 1);
          return 1;
        }
        for (size_t step = 0; step < cur_idx; ++step) {
          client.ProcessKeyEvent(weasel::KeyEvent(ibus::Right, 0));
          ParseResponse(client, unused);
        }
        client.ProcessKeyEvent(weasel::KeyEvent(0x20, 0));
        std::string committed;
        ParseResponse(client, committed);
        if (committed != space_target) {
          std::printf("FAIL Case 13b(Space): rep %d expected '%s', got '%s'\n",
                      rep + 1, space_target.c_str(), committed.c_str());
          return 1;
        }
      }
      if (!TypeKeys(client, "kaishi")) {
        std::printf("FAIL Case 13b(Space): verify TypeKeys failed\n");
        return 1;
      }
      weasel::Context verify_space_ctx;
      ParseResponse(client, unused, &verify_space_ctx);
      client.ClearComposition();
      const std::string space_after_top1 =
          verify_space_ctx.cinfo.candies.empty()
              ? ""
              : wtou8(verify_space_ctx.cinfo.candies[0].str);
      std::printf("Case 13b (Space learning 'kaishi'): '%s' rank #%zu -> top1='%s'\n",
                  space_target.c_str(), space_init_idx + 1,
                  space_after_top1.c_str());
      if (space_after_top1 != space_target) {
        std::printf("FAIL Case 13b(Space): '%s' did not climb to #1 (got '%s')\n",
                    space_target.c_str(), space_after_top1.c_str());
        return 1;
      }

      // Part 2: Shift+Space (CommitTranslation) commits promote a non-#1 candidate on 'shijian' to #1
      // while preserving ascii_mode == 0!
      if (!TypeKeys(client, "shijian")) {
        std::printf("FAIL Case 13b(Shift+Space): TypeKeys shijian failed\n");
        return 1;
      }
      weasel::Context init_shift_ctx;
      ParseResponse(client, unused, &init_shift_ctx);
      client.ClearComposition();
      size_t shift_init_idx = static_cast<size_t>(-1);
      for (size_t i = 1; i < init_shift_ctx.cinfo.candies.size() && i <= 4; ++i) {
        if (i < init_shift_ctx.bime.sub_texts.size() &&
            !init_shift_ctx.bime.sub_texts[i].empty()) {
          shift_init_idx = i;
          break;
        }
      }
      if (shift_init_idx == static_cast<size_t>(-1)) {
        std::printf("FAIL Case 13b(Shift+Space): no translatable candidate at rank #2-#5 for shijian\n");
        return 1;
      }
      const std::string shift_target =
          wtou8(init_shift_ctx.cinfo.candies[shift_init_idx].str);
      std::string last_en_commit;
      for (int rep = 0; rep < 3; ++rep) {
        if (!TypeKeys(client, "shijian")) {
          std::printf("FAIL Case 13b(Shift+Space): rep %d TypeKeys failed\n", rep + 1);
          return 1;
        }
        weasel::Context rctx;
        ParseResponse(client, unused, &rctx);
        size_t cur_idx = static_cast<size_t>(-1);
        for (size_t i = 0; i < rctx.cinfo.candies.size(); ++i) {
          if (wtou8(rctx.cinfo.candies[i].str) == shift_target) {
            cur_idx = i;
            break;
          }
        }
        if (cur_idx == static_cast<size_t>(-1)) {
          std::printf("FAIL Case 13b(Shift+Space): target '%s' missing on rep %d\n",
                      shift_target.c_str(), rep + 1);
          return 1;
        }
        for (size_t step = 0; step < cur_idx; ++step) {
          client.ProcessKeyEvent(weasel::KeyEvent(ibus::Right, 0));
          ParseResponse(client, unused);
        }
        client.ProcessKeyEvent(weasel::KeyEvent(ibus::Shift_L, 0));
        ParseResponse(client, unused);
        if (!client.CommitTranslation(0xFFFFFFFFu)) {
          std::printf("FAIL Case 13b(Shift+Space): rep %d CommitTranslation failed\n", rep + 1);
          return 1;
        }
        weasel::Status st_commit;
        ParseResponse(client, last_en_commit, nullptr, &st_commit);
        client.ProcessKeyEvent(
            weasel::KeyEvent(ibus::Shift_L, ibus::RELEASE_MASK | ibus::SHIFT_MASK));
        weasel::Status st_up;
        ParseResponse(client, unused, nullptr, &st_up);
        if (last_en_commit.empty() || last_en_commit == shift_target ||
            !IsAsciiPrintable(last_en_commit) ||
            st_commit.ascii_mode || st_up.ascii_mode) {
          std::printf("FAIL Case 13b(Shift+Space): rep %d invalid commit='%s' ascii=(%d,%d)\n",
                      rep + 1, last_en_commit.c_str(),
                      st_commit.ascii_mode ? 1 : 0, st_up.ascii_mode ? 1 : 0);
          return 1;
        }
      }
      if (!TypeKeys(client, "shijian")) {
        std::printf("FAIL Case 13b(Shift+Space): verify TypeKeys failed\n");
        return 1;
      }
      weasel::Context verify_shift_ctx;
      weasel::Status verify_shift_st;
      ParseResponse(client, unused, &verify_shift_ctx, &verify_shift_st);
      client.ClearComposition();
      const std::string shift_after_top1 =
          verify_shift_ctx.cinfo.candies.empty()
              ? ""
              : wtou8(verify_shift_ctx.cinfo.candies[0].str);
      std::printf(
          "Case 13b (Shift+Space learning 'shijian'): '%s' rank #%zu -> top1='%s' en='%s' ascii=%d\n",
          shift_target.c_str(), shift_init_idx + 1, shift_after_top1.c_str(),
          last_en_commit.c_str(), verify_shift_st.ascii_mode ? 1 : 0);
      if (shift_after_top1 != shift_target || verify_shift_st.ascii_mode) {
        std::printf("FAIL Case 13b(Shift+Space): '%s' did not climb to #1 or ascii_mode changed\n",
                    shift_target.c_str());
        return 1;
      }
    }

    // 13c: Mixed CN/EN typing & translation polish
    {
      std::string unused;
      // python -> Python (top-1 & Shift+Space returns Python cleanly without NMT hallucination)
      if (!TypeKeys(client, "python")) {
        std::printf("FAIL Case 13c: TypeKeys python failed\n");
        return 1;
      }
      weasel::Context py_ctx;
      ParseResponse(client, unused, &py_ctx);
      const std::string py_top1 =
          py_ctx.cinfo.candies.empty() ? "" : wtou8(py_ctx.cinfo.candies[0].str);
      if (!client.CommitTranslation(0xFFFFFFFFu)) {
        std::printf("FAIL Case 13c: CommitTranslation python failed\n");
        return 1;
      }
      std::string py_commit;
      ParseResponse(client, py_commit);
      std::printf("Case 13c (Mixed 'python'): top1='%s' shift_space='%s'\n",
                  py_top1.c_str(), py_commit.c_str());
      if (py_top1 != "Python" || py_commit != "Python") {
        std::printf("FAIL Case 13c: expected top1='Python' and commit='Python'\n");
        return 1;
      }

      // vscode -> VSCode
      if (!TypeKeys(client, "vscode")) {
        std::printf("FAIL Case 13c: TypeKeys vscode failed\n");
        return 1;
      }
      weasel::Context vs_ctx;
      ParseResponse(client, unused, &vs_ctx);
      const std::string vs_top1 =
          vs_ctx.cinfo.candies.empty() ? "" : wtou8(vs_ctx.cinfo.candies[0].str);
      if (!client.CommitTranslation(0xFFFFFFFFu)) {
        std::printf("FAIL Case 13c: CommitTranslation vscode failed\n");
        return 1;
      }
      std::string vs_commit;
      ParseResponse(client, vs_commit);
      std::printf("Case 13c (Mixed 'vscode'): top1='%s' shift_space='%s'\n",
                  vs_top1.c_str(), vs_commit.c_str());
      if (vs_top1 != "VSCode" || vs_commit != "VSCode") {
        std::printf("FAIL Case 13c: expected top1='VSCode' and commit='VSCode'\n");
        return 1;
      }

      // Short Chinese Pinyin 'ai' MUST still rank '爱' #1 (never stolen by 'AI')
      if (!TypeKeys(client, "ai")) {
        std::printf("FAIL Case 13c: TypeKeys ai failed\n");
        return 1;
      }
      weasel::Context ai_ctx;
      ParseResponse(client, unused, &ai_ctx);
      client.ClearComposition();
      const std::string ai_top1 =
          ai_ctx.cinfo.candies.empty() ? "" : wtou8(ai_ctx.cinfo.candies[0].str);
      bool has_ai_en = false;
      for (size_t i = 0; i < ai_ctx.cinfo.candies.size() && i < 7; ++i) {
        if (wtou8(ai_ctx.cinfo.candies[i].str) == "AI") {
          has_ai_en = true;
          break;
        }
      }
      std::printf("Case 13c (Collision guard 'ai'): top1='%s' has_AI_in_top7=%d\n",
                  ai_top1.c_str(), has_ai_en ? 1 : 0);
      if (ai_top1 != "\xE7\x88\xB1" || !has_ai_en) {  // 爱
        std::printf("FAIL Case 13c: 'ai' must rank '爱' #1 while offering 'AI' in top-7\n");
        return 1;
      }

      // Mixed CN/EN sentence: woyongpythonxiedaima -> 我用Python写代码 -> capitalized EN with exact 'Python'
      if (!TypeKeys(client, "woyongpythonxiedaima")) {
        std::printf("FAIL Case 13c: TypeKeys woyongpythonxiedaima failed\n");
        return 1;
      }
      weasel::Context mix_ctx;
      ParseResponse(client, unused, &mix_ctx);
      const std::string mix_top1 =
          mix_ctx.cinfo.candies.empty() ? "" : wtou8(mix_ctx.cinfo.candies[0].str);
      if (!client.CommitTranslation(0xFFFFFFFFu)) {
        std::printf("FAIL Case 13c: CommitTranslation woyongpythonxiedaima failed\n");
        return 1;
      }
      std::string mix_commit;
      weasel::Status mix_st;
      ParseResponse(client, mix_commit, nullptr, &mix_st);
      std::printf("Case 13c (Mixed sentence): top1='%s' en='%s' ascii=%d\n",
                  mix_top1.c_str(), mix_commit.c_str(),
                  mix_st.ascii_mode ? 1 : 0);
      const bool first_upper =
          !mix_commit.empty() &&
          std::isupper(static_cast<unsigned char>(mix_commit[0])) != 0;
      if (mix_top1 != "\xE6\x88\x91\xE7\x94\xA8Python\xE5\x86\x99\xE4\xBB\xA3\xE7\xA0\x81" ||
          mix_commit.find("Python") == std::string::npos ||
          !ContainsAsciiInsensitive(mix_commit, "code") ||
          !first_upper || mix_st.ascii_mode) {
        std::printf("FAIL Case 13c: mixed CN/EN sentence or translation polish failed\n");
        return 1;
      }
    }
  }

  client.FocusOut();
  client.EndSession();
  client.ShutdownServer();
  client.Disconnect();

  env.Cleanup();
  std::printf("ALL 13 PHASE 2 GOLDEN IPC CASES PASSED!\n");
  return 0;
}
