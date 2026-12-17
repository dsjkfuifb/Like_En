#define WIN32_LEAN_AND_MEAN
#include "UpdateChecker.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>

namespace {

int g_failures = 0;

void Expect(bool cond, const char* msg) {
  if (!cond) {
    std::cerr << "[FAIL] " << msg << std::endl;
    ++g_failures;
  } else {
    std::cout << "[PASS] " << msg << std::endl;
  }
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc < 2) {
    std::wcerr << L"Usage: update_e2e_test.exe <base_http_url> [temp_dir]"
               << std::endl;
    return 2;
  }
  const std::string base_url = like_en_update::WideToUtf8(argv[1]);
  const std::wstring temp_dir =
      (argc >= 3) ? std::wstring(argv[2])
                  : (std::filesystem::temp_directory_path() / L"like_en_upd_t")
                        .wstring();

  // Save prior registry state to restore cleanly at exit.
  const bool orig_auto = like_en_update::GetAutoCheckEnabled(true);
  const std::string orig_skipped = like_en_update::GetSkippedVersion();
  const uint64_t orig_last = like_en_update::GetLastCheckEpochSec();

  // 1. SemVer comparisons
  Expect(like_en_update::CompareSemVer("0.1.0", "0.2.0") < 0,
         "SemVer 0.1.0 < 0.2.0");
  Expect(like_en_update::CompareSemVer("v0.2.0", "0.2.0") == 0,
         "SemVer v0.2.0 == 0.2.0");
  Expect(like_en_update::CompareSemVer("0.10.0", "0.2.9") > 0,
         "SemVer 0.10.0 > 0.2.9");
  Expect(like_en_update::CompareSemVer("0.2.0", "0.2.0-beta.1") > 0,
         "SemVer release > prerelease");

  // 2. URL safety policy
  Expect(like_en_update::IsAllowedUpdateUrl("https://github.com/a/b/update.json"),
         "HTTPS URL allowed");
  Expect(like_en_update::IsAllowedUpdateUrl("http://127.0.0.1:18999/update.json"),
         "Localhost loopback URL allowed for testing");
  Expect(!like_en_update::IsAllowedUpdateUrl("http://evil.example.com/u.json"),
         "Arbitrary plaintext HTTP URL rejected");

  // 3. Placeholder detection on default bilingual.yaml
  Expect(like_en_update::IsPlaceholderFeedUrl(
             "https://github.com/YOUR_GITHUB_USER/Like_En/releases/latest/download/update.json"),
         "Placeholder URL detected");

  // 4. Native update.json via 302 redirect (simulates GitHub Releases latest/download)
  like_en_update::ClearSkippedVersion();
  like_en_update::SetAutoCheckEnabled(true);
  like_en_update::SetLastCheckEpochSec(0);
  ::SetEnvironmentVariableW(
      L"LIKE_EN_UPDATE_FEED_URL",
      like_en_update::Utf8ToWide(base_url + "/redirect/update.json").c_str());

  auto r1 = like_en_update::CheckForUpdate(L"D:\\bilingual-ime", false, "0.1.0");
  Expect(r1.status == like_en_update::CheckStatus::kUpdateAvailable,
         "302 redirect native update.json detected newer version 0.2.0");
  Expect(r1.manifest.version == "0.2.0", "Manifest version == 0.2.0");
  Expect(r1.manifest.notes.find("SHA-256") != std::string::npos,
         "Manifest Unicode release notes parsed");

  // 5. Auto-check interval throttling right after successful check
  auto r_throttle =
      like_en_update::CheckForUpdate(L"D:\\bilingual-ime", false, "0.1.0");
  Expect(r_throttle.status == like_en_update::CheckStatus::kNotDueYet,
         "Auto-check throttled within check_interval_hours");

  // 6. Manual check bypasses interval throttling & reports up-to-date when on 0.2.0
  auto r_up =
      like_en_update::CheckForUpdate(L"D:\\bilingual-ime", true, "0.2.0");
  Expect(r_up.status == like_en_update::CheckStatus::kUpToDate,
         "Manual check reports kUpToDate when already on 0.2.0");

  // 7. SkippedVersion suppression in auto mode, bypassed in manual mode
  like_en_update::SetSkippedVersion("0.2.0");
  like_en_update::SetLastCheckEpochSec(0);
  auto r_skip_auto =
      like_en_update::CheckForUpdate(L"D:\\bilingual-ime", false, "0.1.0");
  Expect(r_skip_auto.status == like_en_update::CheckStatus::kSkippedVersion,
         "Skipped version suppressed in automatic check");
  auto r_skip_manual =
      like_en_update::CheckForUpdate(L"D:\\bilingual-ime", true, "0.1.0");
  Expect(r_skip_manual.status == like_en_update::CheckStatus::kUpdateAvailable,
         "Skipped version still visible in manual check");

  // 8. GitHub Releases API JSON fallback schema
  like_en_update::ClearSkippedVersion();
  ::SetEnvironmentVariableW(
      L"LIKE_EN_UPDATE_FEED_URL",
      like_en_update::Utf8ToWide(base_url + "/github-api/latest").c_str());
  auto r_gh =
      like_en_update::CheckForUpdate(L"D:\\bilingual-ime", true, "0.1.0");
  Expect(r_gh.status == like_en_update::CheckStatus::kUpdateAvailable &&
             r_gh.manifest.version == "0.2.0" &&
             !r_gh.manifest.sha256.empty(),
         "GitHub Releases API JSON parsed with tag_name, asset URL, and digest");

  // 9. Streaming download + progress callback + BCrypt SHA-256 verification PASS
  std::atomic<bool> cancel_flag{false};
  int progress_ticks = 0;
  uint64_t last_done = 0;
  uint64_t last_total = 0;
  auto dl_ok = like_en_update::DownloadAndVerifyInstaller(
      r1.manifest, temp_dir,
      [&](uint64_t done, uint64_t total) {
        ++progress_ticks;
        last_done = done;
        last_total = total;
      },
      cancel_flag);
  Expect(dl_ok.ok && !dl_ok.sha256_mismatch,
         "Streaming download + SHA-256 verification succeeded");
  Expect(progress_ticks >= 2 && last_done > 0 && last_done == last_total,
         "Download progress callback reported full byte count");
  Expect(std::filesystem::is_regular_file(dl_ok.file_path),
         "Verified installer file saved cleanly");
  Expect(like_en_update::ComputeFileSha256Hex(dl_ok.file_path) ==
             r1.manifest.sha256,
         "On-disk file SHA-256 matches manifest");

  // 10. Tampered SHA-256 MUST fail and delete partial file!
  ::SetEnvironmentVariableW(
      L"LIKE_EN_UPDATE_FEED_URL",
      like_en_update::Utf8ToWide(base_url + "/update-bad-sha.json").c_str());
  auto r_bad =
      like_en_update::CheckForUpdate(L"D:\\bilingual-ime", true, "0.1.0");
  Expect(r_bad.status == like_en_update::CheckStatus::kUpdateAvailable,
         "Bad-SHA manifest fetched");
  const std::wstring bad_dir =
      (std::filesystem::path(temp_dir) / L"bad_sha_case").wstring();
  auto dl_bad = like_en_update::DownloadAndVerifyInstaller(
      r_bad.manifest, bad_dir, nullptr, cancel_flag);
  Expect(!dl_bad.ok && dl_bad.sha256_mismatch,
         "Tampered SHA-256 rejected with sha256_mismatch=true");
  Expect(!std::filesystem::exists(
             std::filesystem::path(bad_dir) / L"Like_En-0.2.0-setup.exe") &&
             !std::filesystem::exists(std::filesystem::path(bad_dir) /
                                      L"Like_En-0.2.0-setup.exe.part"),
         "Tampered download deleted from disk (no partial/exe left behind)");

  // 11. Offline / unreachable server returns kNetworkError gracefully
  ::SetEnvironmentVariableW(L"LIKE_EN_UPDATE_FEED_URL",
                            L"http://127.0.0.1:1/unreachable.json");
  auto r_off =
      like_en_update::CheckForUpdate(L"D:\\bilingual-ime", true, "0.1.0");
  Expect(r_off.status == like_en_update::CheckStatus::kNetworkError,
         "Unreachable server handled gracefully as kNetworkError");

  // Cleanup temp & restore registry
  std::error_code ec;
  std::filesystem::remove_all(temp_dir, ec);
  like_en_update::SetAutoCheckEnabled(orig_auto);
  if (orig_skipped.empty()) {
    like_en_update::ClearSkippedVersion();
  } else {
    like_en_update::SetSkippedVersion(orig_skipped);
  }
  like_en_update::SetLastCheckEpochSec(orig_last);

  std::cout << "\nSummary: failures=" << g_failures << std::endl;
  return g_failures == 0 ? 0 : 1;
}
