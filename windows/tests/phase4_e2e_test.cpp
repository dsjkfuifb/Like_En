#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>

#include <WeaselIPC.h>
#include <WeaselIPCData.h>
#include <ResponseParser.h>
#include <WeaselUtility.h>
#include "../third_party/weasel/WeaselServer/resource.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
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

bool LogContains(const fs::path& log_path, const std::string& needle) {
  std::ifstream ifs(log_path, std::ios::binary);
  if (!ifs.is_open())
    return false;
  std::string line;
  while (std::getline(ifs, line)) {
    if (line.find(needle) != std::string::npos)
      return true;
  }
  return false;
}

struct ProcessMemMB {
  double working_set_mb = 0.0;
  double private_mb = 0.0;
};

bool QueryServerMemMB(HANDLE proc, ProcessMemMB& out) {
  PROCESS_MEMORY_COUNTERS_EX pmc{};
  pmc.cb = sizeof(pmc);
  if (!GetProcessMemoryInfo(proc, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                            sizeof(pmc))) {
    return false;
  }
  out.working_set_mb = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
  out.private_mb = static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0);
  return true;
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

void ShutdownAndCloseServer(HANDLE& server_process) {
  {
    weasel::Client cl;
    if (cl.Connect()) {
      cl.ShutdownServer();
      cl.Disconnect();
    }
  }
  if (server_process) {
    if (WaitForSingleObject(server_process, 5000) != WAIT_OBJECT_0) {
      TerminateProcess(server_process, 0);
      WaitForSingleObject(server_process, 2000);
    }
    CloseHandle(server_process);
    server_process = nullptr;
  }
}

bool RunProcessWait(const fs::path& exe,
                    const std::wstring& args,
                    const fs::path& workdir,
                    DWORD& exit_code) {
  std::wstring cmd = L"\"" + exe.wstring() + L"\"";
  if (!args.empty()) {
    cmd += L" " + args;
  }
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

bool RunProcessCaptureStdout(const fs::path& exe,
                             const std::wstring& args,
                             const fs::path& workdir,
                             DWORD& exit_code,
                             std::string& out_stdout) {
  out_stdout.clear();
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE hRead = nullptr, hWrite = nullptr;
  if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
    return false;
  }
  SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = hWrite;
  si.hStdError = hWrite;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

  std::wstring cmd = L"\"" + exe.wstring() + L"\"";
  if (!args.empty()) {
    cmd += L" " + args;
  }
  PROCESS_INFORMATION pi{};
  const BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr,
                                 TRUE, CREATE_NO_WINDOW, nullptr,
                                 workdir.c_str(), &si, &pi);
  CloseHandle(hWrite);
  if (!ok) {
    CloseHandle(hRead);
    return false;
  }

  char buf[1024];
  DWORD nread = 0;
  while (ReadFile(hRead, buf, sizeof(buf), &nread, nullptr) && nread > 0) {
    out_stdout.append(buf, nread);
  }
  CloseHandle(hRead);
  WaitForSingleObject(pi.hProcess, 30000);
  GetExitCodeProcess(pi.hProcess, &exit_code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

HANDLE LaunchServerNoEnv(const fs::path& exe, const fs::path& workdir) {
  SetEnvironmentVariableW(L"BIME_ASSETS_ROOT", nullptr);
  SetEnvironmentVariableW(L"BIME_CORE_DLL_PATH", nullptr);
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

bool WaitConnectAndSession(weasel::Client& client, int timeout_ms = 10000) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (client.Connect()) {
      client.StartSession();
      client.FocusIn();
      return true;
    }
    Sleep(100);
  }
  return false;
}

int RunChildClient() {
  SetEnvironmentVariableW(L"BIME_ASSETS_ROOT", nullptr);
  SetEnvironmentVariableW(L"BIME_CORE_DLL_PATH", nullptr);
  weasel::Client cl;
  if (!cl.Connect()) {
    std::printf("CHILD_ERR=Connect\n");
    return 2;
  }
  cl.StartSession();
  cl.FocusIn();
  if (!TypeKeys(cl, "zhandou")) {
    std::printf("CHILD_ERR=TypeKeys\n");
    cl.EndSession();
    cl.Disconnect();
    return 3;
  }
  {
    std::string unused;
    ParseResponse(cl, unused);
  }
  if (!cl.CommitTranslation(0xFFFFFFFFu)) {
    std::printf("CHILD_ERR=CommitTranslation\n");
    cl.EndSession();
    cl.Disconnect();
    return 4;
  }
  std::string commit;
  ParseResponse(cl, commit);
  std::printf("CHILD_COMMIT=%s\n", commit.c_str());
  cl.EndSession();
  cl.Disconnect();
  return 0;
}

bool CreateJunction(const fs::path& link_dir, const fs::path& target_dir) {
  std::wstring cmd = L"cmd /c mklink /J \"" + link_dir.wstring() + L"\" \"" +
                     target_dir.wstring() + L"\" >nul 2>&1";
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
    return false;
  }
  WaitForSingleObject(pi.hProcess, 10000);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return code == 0;
}

struct StageCopyGuard {
  fs::path root;
  std::vector<fs::path> junctions;
  bool active = false;

  void Cleanup() {
    if (!active)
      return;
    active = false;
    for (const auto& j : junctions) {
      RemoveDirectoryW(j.c_str());
    }
    junctions.clear();
    std::error_code ec;
    fs::remove_all(root, ec);
  }
  ~StageCopyGuard() { Cleanup(); }
};

bool BuildTempStageCopy(const fs::path& src_stage,
                        const fs::path& dst_stage,
                        StageCopyGuard& guard) {
  std::error_code ec;
  fs::remove_all(dst_stage, ec);
  fs::create_directories(dst_stage, ec);
  guard.root = dst_stage;
  guard.active = true;

  for (const auto& entry : fs::directory_iterator(src_stage)) {
    const auto& p = entry.path();
    const auto name = p.filename();
    if (entry.is_regular_file()) {
      fs::copy_file(p, dst_stage / name, fs::copy_options::overwrite_existing, ec);
      if (ec)
        return false;
    } else if (entry.is_directory()) {
      if (name == L"assets") {
        fs::create_directories(dst_stage / L"assets\\config", ec);
        fs::create_directories(dst_stage / L"assets\\models", ec);
        fs::copy(p / L"config", dst_stage / L"assets\\config",
                 fs::copy_options::recursive | fs::copy_options::overwrite_existing,
                 ec);
        if (ec)
          return false;
        fs::copy_file(p / L"models\\manifest.json",
                      dst_stage / L"assets\\models\\manifest.json",
                      fs::copy_options::overwrite_existing, ec);
        if (ec)
          return false;
        // Junction large dicts & models so copy is instant and safe to clean up.
        if (!CreateJunction(dst_stage / L"assets\\dicts", p / L"dicts"))
          return false;
        guard.junctions.push_back(dst_stage / L"assets\\dicts");
        for (const auto& m : fs::directory_iterator(p / L"models")) {
          if (m.is_directory()) {
            const fs::path link = dst_stage / L"assets\\models" / m.path().filename();
            if (!CreateJunction(link, m.path()))
              return false;
            guard.junctions.push_back(link);
          }
        }
      } else {
        fs::copy(p, dst_stage / name,
                 fs::copy_options::recursive | fs::copy_options::overwrite_existing,
                 ec);
        if (ec)
          return false;
      }
    }
  }
  return true;
}

bool AppendExcludedProcessToYaml(const fs::path& yaml_path,
                                 const std::string& proc_name,
                                 bool bump_mtime_2s) {
  std::ifstream ifs(yaml_path, std::ios::binary);
  if (!ifs.is_open())
    return false;
  std::stringstream ss;
  ss << ifs.rdbuf();
  ifs.close();
  std::string content = ss.str();
  const std::string marker = "excluded_processes:";
  const size_t pos = content.find(marker);
  if (pos == std::string::npos)
    return false;
  const size_t line_end = content.find('\n', pos);
  if (line_end == std::string::npos)
    return false;
  content.insert(line_end + 1, "    - \"" + proc_name + "\"\n");

  std::ofstream ofs(yaml_path, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open())
    return false;
  ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
  ofs.close();

  if (bump_mtime_2s) {
    HANDLE h = CreateFileW(yaml_path.c_str(), FILE_WRITE_ATTRIBUTES | FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      FILETIME ft{};
      if (GetFileTime(h, nullptr, nullptr, &ft)) {
        ULARGE_INTEGER ui{};
        ui.LowPart = ft.dwLowDateTime;
        ui.HighPart = ft.dwHighDateTime;
        ui.QuadPart += 30000000ULL;  // +3 seconds (> 100ns tick)
        ft.dwLowDateTime = ui.LowPart;
        ft.dwHighDateTime = ui.HighPart;
        SetFileTime(h, nullptr, nullptr, &ft);
      }
      CloseHandle(h);
    }
  }
  return true;
}

std::string CommitWordWithKeys(weasel::Client& client,
                               const char* keys,
                               std::string* out_cand0 = nullptr) {
  if (!TypeKeys(client, keys))
    return "";
  {
    weasel::Context ctx;
    std::string unused;
    ParseResponse(client, unused, &ctx);
    if (out_cand0) {
      *out_cand0 = ctx.cinfo.candies.empty() ? "" : wtou8(ctx.cinfo.candies[0].str);
    }
  }
  if (!client.CommitTranslation(0xFFFFFFFFu))
    return "";
  std::string commit;
  ParseResponse(client, commit);
  return commit;
}

struct Phase4CleanupGuard {
  fs::path smoke_user;
  fs::path tmp_dir;
  HANDLE* server_proc = nullptr;
  ScopedRegistryBackup* reg = nullptr;
  StageCopyGuard* stage_copy = nullptr;
  bool done = false;

  void Cleanup() {
    if (done)
      return;
    done = true;
    if (server_proc) {
      ShutdownAndCloseServer(*server_proc);
    }
    if (stage_copy) {
      stage_copy->Cleanup();
    }
    std::error_code ec;
    if (!tmp_dir.empty())
      fs::remove_all(tmp_dir, ec);
    if (!smoke_user.empty())
      fs::remove_all(smoke_user, ec);
    if (reg)
      reg->Restore();
  }
  ~Phase4CleanupGuard() { Cleanup(); }
};

}  // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  SetConsoleOutputCP(CP_UTF8);

  if (argc >= 2 && std::strcmp(argv[1], "--child-client") == 0) {
    return RunChildClient();
  }

  SetEnvironmentVariableW(L"BIME_ASSETS_ROOT", nullptr);
  SetEnvironmentVariableW(L"BIME_CORE_DLL_PATH", nullptr);

  const fs::path stage_dir = L"D:\\bilingual-ime\\out\\release-stage";
  const fs::path smoke_user = L"D:\\bilingual-ime\\.cache\\phase4_e2e_user";
  const fs::path tmp_dir = L"D:\\bilingual-ime\\.cache\\phase4_e2e_tmp";
  const fs::path stage_copy_dir = L"D:\\bilingual-ime\\.cache\\phase4_stage_copy";
  const fs::path bime_log = WeaselLogPath() / L"bime_server.log";

  if (!fs::exists(stage_dir / L"WeaselServer.exe") ||
      !fs::exists(stage_dir / L"translator_core.dll")) {
    std::printf("FAIL: staged release bundle missing in %s\n",
                stage_dir.string().c_str());
    return 1;
  }

  std::error_code ec;
  fs::remove_all(smoke_user, ec);
  fs::remove_all(tmp_dir, ec);
  fs::create_directories(smoke_user, ec);
  fs::create_directories(tmp_dir, ec);
  fs::remove(bime_log, ec);

  // Use the staged bundle's own data/*.custom.yaml!
  fs::copy_file(stage_dir / L"data\\default.custom.yaml",
                smoke_user / L"default.custom.yaml",
                fs::copy_options::overwrite_existing, ec);
  fs::copy_file(stage_dir / L"data\\luna_pinyin.custom.yaml",
                smoke_user / L"luna_pinyin.custom.yaml",
                fs::copy_options::overwrite_existing, ec);
  fs::copy_file(stage_dir / L"data\\weasel.custom.yaml",
                smoke_user / L"weasel.custom.yaml",
                fs::copy_options::overwrite_existing, ec);

  ScopedRegistryBackup reg;
  reg.BackupAndApply(smoke_user);

  HANDLE server_proc = nullptr;
  StageCopyGuard stage_copy_guard;
  Phase4CleanupGuard cleanup{smoke_user, tmp_dir, &server_proc, &reg,
                             &stage_copy_guard};

  // Ensure no pre-existing WeaselServer is running.
  {
    weasel::Client existing;
    if (existing.Connect()) {
      existing.ShutdownServer();
      Sleep(500);
    }
  }

  DWORD dep_exit = 1;
  if (!RunProcessWait(stage_dir / L"WeaselDeployer.exe", L"/deploy", stage_dir,
                      dep_exit) ||
      dep_exit != 0) {
    std::printf("FAIL: staged WeaselDeployer /deploy failed (exit=%lu)\n",
                dep_exit);
    return 1;
  }
  std::printf("SETUP: staged WeaselDeployer /deploy OK (zero env vars)\n");

  server_proc = LaunchServerNoEnv(stage_dir / L"WeaselServer.exe", stage_dir);
  if (!server_proc) {
    std::printf("FAIL: CreateProcess staged WeaselServer.exe failed\n");
    return 1;
  }

  weasel::Client client;
  if (!WaitConnectAndSession(client)) {
    std::printf("FAIL: WaitConnectAndSession staged WeaselServer failed\n");
    return 1;
  }

  // Ensure Chinese input mode (not ASCII).
  client.TrayCommand(ID_WEASELTRAY_DISABLE_ASCII);

  // =========================================================================
  // Case 1: Tray Menu Language Switching & Toggle via WEASEL_IPC_TRAY_COMMAND
  // =========================================================================
  {
    struct TrayLangStep {
      UINT cmd;
      const char* label;
      const char* expected_exact;
    };
    const TrayLangStep steps[] = {
        {ID_BIME_LANG_JA, "ID_BIME_LANG_JA", "\xE6\x88\xA6\xE9\x97\x98"},      // 戦闘
        {ID_BIME_LANG_KO, "ID_BIME_LANG_KO", "\xEC\xA0\x84\xED\x88\xAC"},      // 전투
        {ID_BIME_LANG_FR, "ID_BIME_LANG_FR", "combat"},
        {ID_BIME_TOGGLE_ENABLED, "ID_BIME_TOGGLE_ENABLED(OFF)",
         "\xE6\x88\x98\xE6\x96\x97"},                                          // 战斗
        {ID_BIME_TOGGLE_ENABLED, "ID_BIME_TOGGLE_ENABLED(ON->FR)", "combat"},
        {ID_BIME_LANG_EN, "ID_BIME_LANG_EN", "fight"},
    };
    for (const auto& s : steps) {
      client.TrayCommand(s.cmd);
      const std::string got = CommitWordWithKeys(client, "zhandou");
      std::printf("Case 1 (%s): commit='%s'\n", s.label, got.c_str());
      if (got != s.expected_exact) {
        std::printf("FAIL Case 1 (%s): expected '%s', got '%s'\n", s.label,
                    s.expected_exact, got.c_str());
        return 1;
      }
    }
  }

  // =========================================================================
  // Case 2: Manual Model Memory Release (ID_BIME_UNLOAD_MODELS) + Lazy Reload
  // =========================================================================
  {
    std::string top_oov;
    const std::string oov_commit =
        CommitWordWithKeys(client, "woxiangquchihuoguo", &top_oov);
    std::printf("Case 2 OOV1 ('%s'): commit='%s'\n", top_oov.c_str(),
                oov_commit.c_str());
    if (oov_commit.empty() || oov_commit == top_oov ||
        !ContainsAsciiInsensitive(oov_commit, "hotpot")) {
      std::printf("FAIL Case 2: OOV1 NMT failed\n");
      return 1;
    }

    ProcessMemMB mem_loaded{};
    QueryServerMemMB(server_proc, mem_loaded);

    client.TrayCommand(ID_BIME_UNLOAD_MODELS);
    ProcessMemMB mem_unloaded{};
    for (int i = 0; i < 20; ++i) {
      Sleep(100);
      QueryServerMemMB(server_proc, mem_unloaded);
      if (mem_loaded.private_mb - mem_unloaded.private_mb >= 20.0) {
        break;
      }
    }
    std::printf(
        "Case 2 Memory: Private %.1f MB -> %.1f MB, WorkingSet %.1f MB -> %.1f MB\n",
        mem_loaded.private_mb, mem_unloaded.private_mb,
        mem_loaded.working_set_mb, mem_unloaded.working_set_mb);

    if (mem_loaded.private_mb - mem_unloaded.private_mb < 20.0) {
      std::printf("FAIL Case 2: PrivateBytes did not drop >= 20 MB after UnloadModelsNow\n");
      return 1;
    }
    if (!LogContains(bime_log, "BIME_UNLOAD_MODELS") &&
        !LogContains(bime_log, "tray_unload_models ok=1")) {
      std::printf("FAIL Case 2: unload log entry missing\n");
      return 1;
    }

    std::string top_oov2;
    const std::string oov2_commit =
        CommitWordWithKeys(client, "woxiangmaiyibenshu", &top_oov2);
    std::printf("Case 2 OOV2 lazy reload ('%s'): commit='%s'\n",
                top_oov2.c_str(), oov2_commit.c_str());
    if (oov2_commit.empty() || oov2_commit == top_oov2 ||
        !IsAsciiPrintable(oov2_commit)) {
      std::printf("FAIL Case 2: OOV2 lazy reload did not return English NMT\n");
      return 1;
    }
  }

  // =========================================================================
  // Case 3: Built-in excluded_processes (KeePassXC.exe) Zero-Trigger Silence
  // =========================================================================
  {
    wchar_t self_path[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, self_path, MAX_PATH);
    const fs::path keepass_exe = tmp_dir / L"KeePassXC.exe";
    fs::copy_file(self_path, keepass_exe, fs::copy_options::overwrite_existing, ec);
    if (ec) {
      std::printf("FAIL Case 3: copy self -> KeePassXC.exe failed\n");
      return 1;
    }

    const BimeLogCounters before = ReadLatestBimeCounters(bime_log);
    DWORD child_exit = 1;
    std::string child_out;
    if (!RunProcessCaptureStdout(keepass_exe, L"--child-client", tmp_dir,
                                 child_exit, child_out) ||
        child_exit != 0) {
      std::printf("FAIL Case 3: KeePassXC.exe --child-client failed (%s)\n",
                  child_out.c_str());
      return 1;
    }
    const BimeLogCounters after = ReadLatestBimeCounters(bime_log);
    const std::string expected_line = "CHILD_COMMIT=\xE6\x88\x98\xE6\x96\x97";  // 战斗
    std::printf("Case 3 (KeePassXC.exe): out='%s' silent=%d counters=(%llu,%llu,%llu)->(%llu,%llu,%llu)\n",
                child_out.c_str(), after.silent,
                before.tier1, before.tier2_async, before.tier2_sync,
                after.tier1, after.tier2_async, after.tier2_sync);
    if (child_out.find(expected_line) == std::string::npos ||
        !after.found || after.silent != 1 ||
        after.tier1 != before.tier1 ||
        after.tier2_async != before.tier2_async ||
        after.tier2_sync != before.tier2_sync) {
      std::printf("FAIL Case 3: KeePassXC.exe was not cleanly silenced\n");
      return 1;
    }
  }

  client.EndSession();
  client.Disconnect();
  ShutdownAndCloseServer(server_proc);

  // =========================================================================
  // Case 4: bilingual.yaml Hot-Reload on Temporary Staged Copy
  // =========================================================================
  if (!BuildTempStageCopy(stage_dir, stage_copy_dir, stage_copy_guard)) {
    std::printf("FAIL Case 4: BuildTempStageCopy failed\n");
    return 1;
  }
  server_proc = LaunchServerNoEnv(stage_copy_dir / L"WeaselServer.exe",
                                    stage_copy_dir);
  if (!server_proc) {
    std::printf("FAIL Case 4: LaunchServerNoEnv(stage_copy) failed\n");
    return 1;
  }
  weasel::Client client4;
  if (!WaitConnectAndSession(client4)) {
    std::printf("FAIL Case 4: WaitConnectAndSession(stage_copy) failed\n");
    return 1;
  }
  client4.TrayCommand(ID_WEASELTRAY_DISABLE_ASCII);

  {
    wchar_t self_path[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, self_path, MAX_PATH);
    const fs::path blocked1 = tmp_dir / L"TestBlockedApp.exe";
    const fs::path blocked2 = tmp_dir / L"SecondBlockedApp.exe";
    fs::copy_file(self_path, blocked1, fs::copy_options::overwrite_existing, ec);
    fs::copy_file(self_path, blocked2, fs::copy_options::overwrite_existing, ec);

    // Before reload: TestBlockedApp.exe is NOT excluded -> commits "fight".
    DWORD ce = 1;
    std::string co;
    if (!RunProcessCaptureStdout(blocked1, L"--child-client", tmp_dir, ce, co) ||
        ce != 0 || co.find("CHILD_COMMIT=fight") == std::string::npos) {
      std::printf("FAIL Case 4A: TestBlockedApp.exe before hot-reload got: %s\n",
                  co.c_str());
      return 1;
    }
    std::printf("Case 4A (before reload TestBlockedApp.exe): %s", co.c_str());

    // Edit temp copy's bilingual.yaml + ID_BIME_RELOAD_CONFIG.
    const fs::path tmp_yaml = stage_copy_dir / L"assets\\config\\bilingual.yaml";
    if (!AppendExcludedProcessToYaml(tmp_yaml, "TestBlockedApp.exe", true)) {
      std::printf("FAIL Case 4B: AppendExcludedProcessToYaml failed\n");
      return 1;
    }
    client4.TrayCommand(ID_BIME_RELOAD_CONFIG);

    const BimeLogCounters b4b = ReadLatestBimeCounters(bime_log);
    if (!RunProcessCaptureStdout(blocked1, L"--child-client", tmp_dir, ce, co) ||
        ce != 0) {
      std::printf("FAIL Case 4B: child run failed\n");
      return 1;
    }
    const BimeLogCounters a4b = ReadLatestBimeCounters(bime_log);
    std::printf("Case 4B (after ID_BIME_RELOAD_CONFIG TestBlockedApp.exe): silent=%d counters=(%llu,%llu,%llu)->(%llu,%llu,%llu) %s",
                a4b.silent, b4b.tier1, b4b.tier2_async, b4b.tier2_sync,
                a4b.tier1, a4b.tier2_async, a4b.tier2_sync, co.c_str());
    if (co.find("CHILD_COMMIT=\xE6\x88\x98\xE6\x96\x97") == std::string::npos ||
        !a4b.found || a4b.silent != 1 ||
        a4b.tier1 != b4b.tier1 ||
        a4b.tier2_async != b4b.tier2_async ||
        a4b.tier2_sync != b4b.tier2_sync) {
      std::printf("FAIL Case 4B: TestBlockedApp.exe not blocked after ID_BIME_RELOAD_CONFIG\n");
      return 1;
    }

    // Step 4C: mtime auto-reload via FocusIn without ID_BIME_RELOAD_CONFIG.
    if (!AppendExcludedProcessToYaml(tmp_yaml, "SecondBlockedApp.exe", true)) {
      std::printf("FAIL Case 4C: AppendExcludedProcessToYaml failed\n");
      return 1;
    }
    client4.FocusIn();  // Triggers ReloadConfigIfChanged()
    const BimeLogCounters b4c = ReadLatestBimeCounters(bime_log);
    if (!RunProcessCaptureStdout(blocked2, L"--child-client", tmp_dir, ce, co) ||
        ce != 0) {
      std::printf("FAIL Case 4C: child2 run failed\n");
      return 1;
    }
    const BimeLogCounters a4c = ReadLatestBimeCounters(bime_log);
    std::printf("Case 4C (mtime FocusIn auto-reload SecondBlockedApp.exe): silent=%d counters=(%llu,%llu,%llu)->(%llu,%llu,%llu) %s",
                a4c.silent, b4c.tier1, b4c.tier2_async, b4c.tier2_sync,
                a4c.tier1, a4c.tier2_async, a4c.tier2_sync, co.c_str());
    if (co.find("CHILD_COMMIT=\xE6\x88\x98\xE6\x96\x97") == std::string::npos ||
        !a4c.found || a4c.silent != 1 ||
        a4c.tier1 != b4c.tier1 ||
        a4c.tier2_async != b4c.tier2_async ||
        a4c.tier2_sync != b4c.tier2_sync) {
      std::printf("FAIL Case 4C: SecondBlockedApp.exe not blocked after mtime auto-reload\n");
      return 1;
    }
  }

  client4.EndSession();
  client4.Disconnect();
  cleanup.Cleanup();

  std::printf("ALL 4 PHASE 4 STAGED RELEASE E2E CASES PASSED!\n");
  return 0;
}
