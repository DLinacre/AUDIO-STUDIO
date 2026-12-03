#include "updater.h"
#include "core.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#endif

namespace fs = std::filesystem;

namespace studio::updater {

namespace {

constexpr size_t kMaxMetadataBytes = 64 * 1024;
constexpr size_t kMaxReleasesApiBytes = 512 * 1024;
constexpr uint64_t kMaxInstallerBytes = 256ULL * 1024ULL * 1024ULL;
constexpr const char* kDownloadPrefix =
    "https://github.com/DLinacre/AUDIO-STUDIO/releases/download/";
constexpr const char* kReleasesPrefix =
    "https://github.com/DLinacre/AUDIO-STUDIO/releases/";

std::string json_escape_local(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
          out += buf;
        } else {
          out.push_back(static_cast<char>(c));
        }
    }
  }
  return out;
}

std::string utc_now_iso() {
  std::time_t t = std::time(nullptr);
  std::tm tm_utc{};
#ifdef _WIN32
  gmtime_s(&tm_utc, &t);
#else
  gmtime_r(&t, &tm_utc);
#endif
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                tm_utc.tm_year + 1900, tm_utc.tm_mon + 1, tm_utc.tm_mday,
                tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec);
  return buf;
}

bool is_all_digits(const std::string& s) {
  if (s.empty()) return false;
  for (unsigned char c : s) {
    if (!std::isdigit(c)) return false;
  }
  return true;
}

bool is_valid_hex64(const std::string& s) {
  if (s.size() != 64) return false;
  for (unsigned char c : s) {
    if (!std::isxdigit(c)) return false;
  }
  return true;
}

std::vector<std::string> split_dot(const std::string& s) {
  std::vector<std::string> out;
  size_t start = 0;
  while (start <= s.size()) {
    size_t dot = s.find('.', start);
    if (dot == std::string::npos) {
      out.push_back(s.substr(start));
      break;
    }
    out.push_back(s.substr(start, dot - start));
    start = dot + 1;
  }
  return out;
}

// Pure C++17 FIPS 180-4 SHA-256 context
class Sha256 {
 public:
  Sha256() { reset(); }

  void reset() {
    state_ = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
              0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    total_bytes_ = 0;
    buf_len_ = 0;
  }

  void update(const uint8_t* data, size_t len) {
    if (!data || len == 0) return;
    total_bytes_ += len;
    size_t idx = 0;
    if (buf_len_ > 0) {
      size_t take = std::min(len, size_t{64} - buf_len_);
      std::memcpy(buf_.data() + buf_len_, data, take);
      buf_len_ += take;
      idx += take;
      if (buf_len_ == 64) {
        transform(buf_.data());
        buf_len_ = 0;
      }
    }
    while (idx + 64 <= len) {
      transform(data + idx);
      idx += 64;
    }
    if (idx < len) {
      buf_len_ = len - idx;
      std::memcpy(buf_.data(), data + idx, buf_len_);
    }
  }

  std::string finish_hex() {
    uint64_t bit_len = total_bytes_ * 8ULL;
    uint8_t pad = 0x80;
    update(&pad, 1);
    uint8_t zero = 0x00;
    while (buf_len_ != 56) {
      update(&zero, 1);
    }
    uint8_t len_be[8]{};
    for (int i = 0; i < 8; ++i) {
      len_be[7 - i] = static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFFu);
    }
    // Transform final 64-byte block directly without mutating total_bytes_
    std::memcpy(buf_.data() + 56, len_be, 8);
    transform(buf_.data());

    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (uint32_t w : state_) {
      for (int shift = 28; shift >= 0; shift -= 4) {
        out.push_back(kHex[(w >> shift) & 0x0Fu]);
      }
    }
    return out;
  }

 private:
  static inline uint32_t rotr(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
  }

  void transform(const uint8_t block[64]) {
    static constexpr uint32_t K[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

    uint32_t w[64]{};
    for (int i = 0; i < 16; ++i) {
      w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
             (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
             (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
             static_cast<uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
      uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
    uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
    for (int i = 0; i < 64; ++i) {
      uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      uint32_t ch = (e & f) ^ ((~e) & g);
      uint32_t temp1 = h + s1 + ch + K[i] + w[i];
      uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      uint32_t temp2 = s0 + maj;

      h = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
  }

  std::array<uint32_t, 8> state_{};
  uint64_t total_bytes_ = 0;
  std::array<uint8_t, 64> buf_{};
  size_t buf_len_ = 0;
};

#ifdef _WIN32
bool parse_https_url(const std::string& url, std::wstring& host_out, std::wstring& path_out) {
  if (!ytl::starts_with(url, "https://")) return false;
  std::string rest = url.substr(8);
  size_t slash = rest.find('/');
  std::string host = (slash == std::string::npos) ? rest : rest.substr(0, slash);
  std::string path = (slash == std::string::npos) ? "/" : rest.substr(slash);
  if (host.empty()) return false;
  if (host != "github.com" && host != "api.github.com") return false;
  host_out = ytl::utf8_to_wide(host);
  path_out = ytl::utf8_to_wide(path);
  return true;
}

bool winhttp_get_text(const std::string& url,
                      size_t max_bytes,
                      const wchar_t* accept_header,
                      std::string& body_out,
                      DWORD& status_out,
                      std::string& err_out) {
  body_out.clear();
  status_out = 0;
  std::wstring whost, wpath;
  if (!parse_https_url(url, whost, wpath)) {
    err_out = "Blocked non-GitHub or non-HTTPS URL.";
    return false;
  }

  HINTERNET sess = WinHttpOpen(L"LIN4CRE-AudioStudio/1.0 (+https://github.com/DLinacre/AUDIO-STUDIO)",
                               WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS,
                               0);
  if (!sess) {
    err_out = "WinHttpOpen failed.";
    return false;
  }
  DWORD redir_policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
  WinHttpSetOption(sess, WINHTTP_OPTION_REDIRECT_POLICY, &redir_policy, sizeof(redir_policy));
  WinHttpSetTimeouts(sess, 6000, 6000, 8000, 12000);

  HINTERNET conn = WinHttpConnect(sess, whost.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
  if (!conn) {
    WinHttpCloseHandle(sess);
    err_out = "Failed to connect to GitHub over HTTPS.";
    return false;
  }

  HINTERNET req = WinHttpOpenRequest(conn, L"GET", wpath.c_str(), nullptr,
                                     WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     WINHTTP_FLAG_SECURE);
  if (!req) {
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(sess);
    err_out = "WinHttpOpenRequest failed.";
    return false;
  }

  const wchar_t* hdrs = accept_header ? accept_header : WINHTTP_NO_ADDITIONAL_HEADERS;
  DWORD hdr_len = accept_header ? static_cast<DWORD>(-1) : 0;
  BOOL sent = WinHttpSendRequest(req, hdrs, hdr_len, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
  if (!sent || !WinHttpReceiveResponse(req, nullptr)) {
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(sess);
    err_out = "GitHub request failed (check internet connection).";
    return false;
  }

  DWORD st_size = sizeof(status_out);
  WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &status_out, &st_size, WINHTTP_NO_HEADER_INDEX);

  if (status_out < 200 || status_out >= 300) {
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(sess);
    err_out = "GitHub returned HTTP " + std::to_string(status_out) + ".";
    return false;
  }

  for (;;) {
    DWORD avail = 0;
    if (!WinHttpQueryDataAvailable(req, &avail)) {
      WinHttpCloseHandle(req);
      WinHttpCloseHandle(conn);
      WinHttpCloseHandle(sess);
      err_out = "Interrupted while reading update metadata.";
      return false;
    }
    if (avail == 0) break;
    if (body_out.size() + avail > max_bytes) {
      WinHttpCloseHandle(req);
      WinHttpCloseHandle(conn);
      WinHttpCloseHandle(sess);
      err_out = "Update metadata exceeded strict size limit.";
      return false;
    }
    std::vector<char> chunk(avail);
    DWORD got = 0;
    if (!WinHttpReadData(req, chunk.data(), avail, &got)) {
      WinHttpCloseHandle(req);
      WinHttpCloseHandle(conn);
      WinHttpCloseHandle(sess);
      err_out = "Failed reading update metadata stream.";
      return false;
    }
    if (got == 0) break;
    body_out.append(chunk.data(), got);
  }

  WinHttpCloseHandle(req);
  WinHttpCloseHandle(conn);
  WinHttpCloseHandle(sess);
  return true;
}

bool winhttp_download_file(const std::string& url,
                           const fs::path& dst_part,
                           uint64_t expected_bytes,
                           const std::atomic<bool>& cancel_flag,
                           const std::function<void(uint64_t, uint64_t)>& progress_cb,
                           std::string& err_out) {
  std::wstring whost, wpath;
  if (!parse_https_url(url, whost, wpath)) {
    err_out = "Installer URL must be an official GitHub Release download.";
    return false;
  }

  HINTERNET sess = WinHttpOpen(L"LIN4CRE-AudioStudio/1.0 (+https://github.com/DLinacre/AUDIO-STUDIO)",
                               WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS,
                               0);
  if (!sess) {
    err_out = "WinHttpOpen failed.";
    return false;
  }
  DWORD redir_policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
  WinHttpSetOption(sess, WINHTTP_OPTION_REDIRECT_POLICY, &redir_policy, sizeof(redir_policy));
  WinHttpSetTimeouts(sess, 8000, 8000, 15000, 30000);

  HINTERNET conn = WinHttpConnect(sess, whost.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
  if (!conn) {
    WinHttpCloseHandle(sess);
    err_out = "Could not connect to GitHub Releases.";
    return false;
  }

  HINTERNET req = WinHttpOpenRequest(conn, L"GET", wpath.c_str(), nullptr,
                                     WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     WINHTTP_FLAG_SECURE);
  if (!req) {
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(sess);
    err_out = "WinHttpOpenRequest failed.";
    return false;
  }

  BOOL sent = WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
  if (!sent || !WinHttpReceiveResponse(req, nullptr)) {
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(sess);
    err_out = "Failed downloading installer from GitHub Releases.";
    return false;
  }

  DWORD status_code = 0;
  DWORD st_size = sizeof(status_code);
  WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &st_size, WINHTTP_NO_HEADER_INDEX);
  if (status_code < 200 || status_code >= 300) {
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(sess);
    err_out = "Installer download returned HTTP " + std::to_string(status_code) + ".";
    return false;
  }

  std::ofstream out(dst_part, std::ios::binary | std::ios::trunc);
  if (!out) {
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(sess);
    err_out = "Could not open temporary update file for writing.";
    return false;
  }

  uint64_t total_got = 0;
  std::vector<char> buf(65536);
  for (;;) {
    if (cancel_flag.load()) {
      out.close();
      std::error_code ec;
      fs::remove(dst_part, ec);
      WinHttpCloseHandle(req);
      WinHttpCloseHandle(conn);
      WinHttpCloseHandle(sess);
      err_out = "Update download cancelled.";
      return false;
    }

    DWORD avail = 0;
    if (!WinHttpQueryDataAvailable(req, &avail)) {
      out.close();
      std::error_code ec;
      fs::remove(dst_part, ec);
      WinHttpCloseHandle(req);
      WinHttpCloseHandle(conn);
      WinHttpCloseHandle(sess);
      err_out = "Download interrupted before completion.";
      return false;
    }
    if (avail == 0) break;

    DWORD to_read = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
    DWORD got = 0;
    if (!WinHttpReadData(req, buf.data(), to_read, &got)) {
      out.close();
      std::error_code ec;
      fs::remove(dst_part, ec);
      WinHttpCloseHandle(req);
      WinHttpCloseHandle(conn);
      WinHttpCloseHandle(sess);
      err_out = "Network read failed during installer download.";
      return false;
    }
    if (got == 0) break;

    total_got += got;
    if (total_got > expected_bytes || total_got > kMaxInstallerBytes) {
      out.close();
      std::error_code ec;
      fs::remove(dst_part, ec);
      WinHttpCloseHandle(req);
      WinHttpCloseHandle(conn);
      WinHttpCloseHandle(sess);
      err_out = "Installer exceeded expected size from version.json; rejected.";
      return false;
    }

    out.write(buf.data(), static_cast<std::streamsize>(got));
    if (!out) {
      out.close();
      std::error_code ec;
      fs::remove(dst_part, ec);
      WinHttpCloseHandle(req);
      WinHttpCloseHandle(conn);
      WinHttpCloseHandle(sess);
      err_out = "Disk write failed while saving update.";
      return false;
    }

    if (progress_cb) progress_cb(total_got, expected_bytes);
  }

  out.close();
  WinHttpCloseHandle(req);
  WinHttpCloseHandle(conn);
  WinHttpCloseHandle(sess);

  if (total_got != expected_bytes) {
    std::error_code ec;
    fs::remove(dst_part, ec);
    err_out = "Incomplete download (" + std::to_string(total_got) + " of " +
              std::to_string(expected_bytes) + " bytes). Partial file deleted.";
    return false;
  }

  return true;
}

std::string ps_single_quote(const std::string& s) {
  std::string out = "'";
  for (char c : s) {
    if (c == '\'') out += "''";
    else out.push_back(c);
  }
  out.push_back('\'');
  return out;
}
#endif

}  // namespace

bool parse_studio_version(const std::string& text, StudioVersion& out) {
  std::string t = ytl::trim(text);
  if (t.empty()) return false;
  if (t[0] == 'v' || t[0] == 'V') t.erase(0, 1);
  if (t.empty()) return false;

  std::string core = t;
  std::string pre;
  size_t dash = t.find('-');
  if (dash != std::string::npos) {
    core = t.substr(0, dash);
    pre = t.substr(dash + 1);
    if (pre.empty()) return false;
    for (unsigned char c : pre) {
      if (!(std::isalnum(c) || c == '.' || c == '-')) return false;
    }
  }

  auto parts = split_dot(core);
  if (parts.size() != 3) return false;

  StudioVersion parsed{};
  uint64_t* dst[3] = {&parsed.major, &parsed.minor, &parsed.patch};
  for (size_t i = 0; i < 3; ++i) {
    const std::string& p = parts[i];
    if (!is_all_digits(p)) return false;
    if (p.size() > 1 && p[0] == '0') return false;
    uint64_t v = 0;
    for (unsigned char c : p) {
      uint64_t d = static_cast<uint64_t>(c - '0');
      if (v > (std::numeric_limits<uint64_t>::max() - d) / 10ULL) return false;
      v = v * 10ULL + d;
    }
    *dst[i] = v;
  }
  parsed.prerelease = pre;
  out = std::move(parsed);
  return true;
}

int compare_studio_versions(const StudioVersion& a, const StudioVersion& b) {
  if (a.major != b.major) return a.major < b.major ? -1 : 1;
  if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
  if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;

  if (a.prerelease.empty() && b.prerelease.empty()) return 0;
  if (a.prerelease.empty()) return 1;   // stable > prerelease
  if (b.prerelease.empty()) return -1;  // prerelease < stable

  auto ap = split_dot(a.prerelease);
  auto bp = split_dot(b.prerelease);
  size_t n = std::min(ap.size(), bp.size());
  for (size_t i = 0; i < n; ++i) {
    if (ap[i] == bp[i]) continue;
    bool an = is_all_digits(ap[i]);
    bool bn = is_all_digits(bp[i]);
    if (an && bn) {
      uint64_t av = std::strtoull(ap[i].c_str(), nullptr, 10);
      uint64_t bv = std::strtoull(bp[i].c_str(), nullptr, 10);
      if (av != bv) return av < bv ? -1 : 1;
    } else if (an != bn) {
      return an ? -1 : 1;  // numeric < alphanumeric per SemVer
    } else {
      return ap[i] < bp[i] ? -1 : 1;
    }
  }
  if (ap.size() == bp.size()) return 0;
  return ap.size() < bp.size() ? -1 : 1;
}

std::string sha256_bytes_hex(const uint8_t* data, size_t len) {
  Sha256 ctx;
  ctx.update(data, len);
  return ctx.finish_hex();
}

bool sha256_file_hex(const std::string& path, std::string& hex_out, uint64_t* bytes_out) {
  hex_out.clear();
  if (bytes_out) *bytes_out = 0;
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  Sha256 ctx;
  std::array<uint8_t, 65536> buf{};
  uint64_t total = 0;
  while (in) {
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    std::streamsize got = in.gcount();
    if (got > 0) {
      ctx.update(buf.data(), static_cast<size_t>(got));
      total += static_cast<uint64_t>(got);
    }
  }
  if (in.bad()) return false;
  hex_out = ctx.finish_hex();
  if (bytes_out) *bytes_out = total;
  return hex_out.size() == 64;
}

bool parse_studio_release_manifest(const std::string& json,
                                   StudioReleaseManifest& out,
                                   std::string* err_out) {
  auto fail = [&](const std::string& msg) {
    if (err_out) *err_out = msg;
    return false;
  };
  if (json.empty() || json.size() > kMaxMetadataBytes) {
    return fail("Release version.json is empty or oversized.");
  }
  ytl::JValue root;
  if (!ytl::json_parse(json, root) || !root.is_object()) {
    return fail("Release version.json is malformed JSON.");
  }
  if (root.get_num("schema_version", 0) != 1.0) {
    return fail("Unsupported version.json schema_version.");
  }

  StudioReleaseManifest m;
  m.repository = root.get_str("repository");
  m.tag = root.get_str("tag");
  m.version = root.get_str("version");
  m.channel = root.get_str("channel");
  m.architecture = root.get_str("architecture");
  m.installer_asset = root.get_str("installer_asset");
  m.installer_url = root.get_str("installer_url");
  m.installer_sha256 = ytl::to_lower_ascii(ytl::trim(root.get_str("installer_sha256")));
  m.release_notes_url = root.get_str("release_notes_url");
  m.published_at_utc = root.get_str("published_at_utc");

  const ytl::JValue* sz_val = root.find("installer_size_bytes");
  if (!sz_val || !sz_val->is_number() || !std::isfinite(sz_val->num) ||
      sz_val->num < 1.0 || sz_val->num > static_cast<double>(kMaxInstallerBytes) ||
      std::floor(sz_val->num) != sz_val->num) {
    return fail("Invalid installer_size_bytes in version.json.");
  }
  m.installer_size_bytes = static_cast<uint64_t>(sz_val->num);

  if (m.repository != UpdateManager::kRepository) {
    return fail("Unexpected repository in version.json.");
  }
  if (m.architecture != "x64") {
    return fail("Unsupported architecture in version.json.");
  }
  if (m.channel != "stable" && m.channel != "development") {
    return fail("Unsupported release channel in version.json.");
  }
  if (m.installer_asset != "LIN4CRE-AudioStudio-Setup.exe") {
    return fail("Unexpected installer asset name in version.json.");
  }

  StudioVersion tag_ver{}, man_ver{};
  if (m.tag.size() < 2 || m.tag[0] != 'v' ||
      !parse_studio_version(m.tag.substr(1), tag_ver) ||
      !parse_studio_version(m.version, man_ver) ||
      compare_studio_versions(tag_ver, man_ver) != 0) {
    return fail("Mismatched or invalid version/tag in version.json.");
  }

  std::string expected_url = std::string(kDownloadPrefix) + m.tag + "/" + m.installer_asset;
  if (m.installer_url != expected_url) {
    return fail("Installer URL does not match official GitHub release asset path.");
  }

  if (!is_valid_hex64(m.installer_sha256)) {
    return fail("Invalid or unreadable SHA-256 digest in version.json.");
  }

  if (!m.release_notes_url.empty() && !ytl::starts_with(m.release_notes_url, kReleasesPrefix)) {
    return fail("Unexpected release_notes_url host.");
  }

  out = std::move(m);
  return true;
}

bool pick_latest_release_version_json_url(const std::string& releases_json,
                                          bool include_prereleases,
                                          std::string& url_out,
                                          std::string& tag_out,
                                          std::string* version_out) {
  url_out.clear();
  tag_out.clear();
  if (version_out) version_out->clear();

  ytl::JValue arr;
  if (releases_json.empty() || releases_json.size() > kMaxReleasesApiBytes ||
      !ytl::json_parse(releases_json, arr) || !arr.is_array()) {
    return false;
  }

  bool found = false;
  StudioVersion best_ver{};
  std::string best_url;
  std::string best_tag;
  std::string best_ver_str;

  for (const auto& rel : arr.arr) {
    if (!rel.is_object()) continue;
    const ytl::JValue* draft = rel.find("draft");
    if (draft && draft->b) continue;
    const ytl::JValue* pre = rel.find("prerelease");
    if (pre && pre->b && !include_prereleases) continue;

    std::string tag = rel.get_str("tag_name");
    StudioVersion ver{};
    if (!parse_studio_version(tag, ver)) continue;

    const ytl::JValue* assets = rel.find("assets");
    if (!assets || !assets->is_array()) continue;

    std::string expected_meta = std::string(kDownloadPrefix) + tag + "/version.json";
    std::string matched_url;
    for (const auto& a : assets->arr) {
      if (!a.is_object()) continue;
      if (a.get_str("name") == "version.json") {
        std::string dl = a.get_str("browser_download_url");
        if (dl == expected_meta) {
          matched_url = dl;
          break;
        }
      }
    }
    if (matched_url.empty()) continue;

    if (!found || compare_studio_versions(ver, best_ver) > 0) {
      found = true;
      best_ver = ver;
      best_url = matched_url;
      best_tag = tag;
      best_ver_str = (!tag.empty() && (tag[0] == 'v' || tag[0] == 'V')) ? tag.substr(1) : tag;
    }
  }

  if (!found) return false;
  url_out = std::move(best_url);
  tag_out = std::move(best_tag);
  if (version_out) *version_out = std::move(best_ver_str);
  return true;
}

UpdateManager::UpdateManager(std::string current_version,
                             std::string current_channel,
                             std::string exe_dir,
                             std::function<void()> request_shutdown)
    : current_version_(std::move(current_version)),
      current_channel_(std::move(current_channel)),
      exe_dir_(std::move(exe_dir)),
      request_shutdown_(std::move(request_shutdown)) {
  status_.current_version = current_version_;
  status_.current_channel = current_channel_;
  status_.include_prereleases = (current_channel_ == "development");
  status_.release_notes_url = kReleasesUrl;
  status_.message = "Ready to check GitHub Releases for verified updates.";
}

UpdateManager::~UpdateManager() {
  cancel();
  join_worker();
}

void UpdateManager::join_worker() {
  if (worker_.joinable()) {
    worker_.join();
  }
}

void UpdateManager::set_preferences(bool auto_check, bool auto_install, bool include_prereleases) {
  std::lock_guard<std::mutex> lk(mu_);
  status_.auto_check_enabled = auto_check;
  status_.auto_install_enabled = auto_install;
  status_.include_prereleases = include_prereleases;
}

void UpdateManager::set_shutdown_callback(std::function<void()> cb) {
  std::lock_guard<std::mutex> lk(mu_);
  request_shutdown_ = std::move(cb);
}

bool UpdateManager::check_now(bool allow_auto_install) {
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (status_.busy) return false;
    status_.busy = true;
    status_.state = "checking";
    status_.progress_percent = 0;
    status_.last_error.clear();
    status_.message = "Checking GitHub Releases for version.json...";
  }
  join_worker();
  cancel_requested_.store(false);
  worker_ = std::thread(&UpdateManager::run_check, this, allow_auto_install);
  return true;
}

bool UpdateManager::download_and_install() {
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (status_.busy) return false;
    if (!has_manifest_ || !status_.update_available) {
      status_.state = "error";
      status_.last_error = "No verified newer release is currently queued. Check for updates first.";
      status_.message = status_.last_error;
      return false;
    }
    status_.busy = true;
    status_.state = "downloading";
    status_.progress_percent = 0;
    status_.downloaded_bytes = 0;
    status_.total_bytes = pending_manifest_.installer_size_bytes;
    status_.last_error.clear();
    status_.message = "Downloading verified installer " + pending_manifest_.tag + "...";
  }
  join_worker();
  cancel_requested_.store(false);
  worker_ = std::thread(&UpdateManager::run_download_and_install, this);
  return true;
}

void UpdateManager::cancel() {
  cancel_requested_.store(true);
}

UpdateStatus UpdateManager::status() const {
  std::lock_guard<std::mutex> lk(mu_);
  return status_;
}

std::string UpdateManager::status_json() const {
  UpdateStatus st = status();
  std::ostringstream os;
  os << "{"
     << "\"current_version\":\"" << json_escape_local(st.current_version) << "\","
     << "\"current_channel\":\"" << json_escape_local(st.current_channel) << "\","
     << "\"state\":\"" << json_escape_local(st.state) << "\","
     << "\"update_available\":" << (st.update_available ? "true" : "false") << ","
     << "\"busy\":" << (st.busy ? "true" : "false") << ","
     << "\"auto_check_enabled\":" << (st.auto_check_enabled ? "true" : "false") << ","
     << "\"auto_install_enabled\":" << (st.auto_install_enabled ? "true" : "false") << ","
     << "\"include_prereleases\":" << (st.include_prereleases ? "true" : "false") << ","
     << "\"progress_percent\":" << st.progress_percent << ","
     << "\"downloaded_bytes\":" << st.downloaded_bytes << ","
     << "\"total_bytes\":" << st.total_bytes << ","
     << "\"latest_version\":\"" << json_escape_local(st.latest_version) << "\","
     << "\"latest_tag\":\"" << json_escape_local(st.latest_tag) << "\","
     << "\"latest_channel\":\"" << json_escape_local(st.latest_channel) << "\","
     << "\"latest_sha256\":\"" << json_escape_local(st.latest_sha256) << "\","
     << "\"release_notes_url\":\"" << json_escape_local(st.release_notes_url) << "\","
     << "\"support_url\":\"" << kSupportUrl << "\","
     << "\"site_url\":\"" << kSiteUrl << "\","
     << "\"message\":\"" << json_escape_local(st.message) << "\","
     << "\"last_error\":\"" << json_escape_local(st.last_error) << "\","
     << "\"last_checked_utc\":\"" << json_escape_local(st.last_checked_utc) << "\""
     << "}";
  return os.str();
}

void UpdateManager::run_check(bool allow_auto_install) {
#ifndef _WIN32
  (void)allow_auto_install;
  std::lock_guard<std::mutex> lk(mu_);
  status_.busy = false;
  status_.state = "up_to_date";
  status_.update_available = false;
  status_.last_checked_utc = utc_now_iso();
  status_.message = "Auto-update installer runs on Windows 10/11.";
#else
  bool include_pre = true;
  bool auto_install = false;
  {
    std::lock_guard<std::mutex> lk(mu_);
    include_pre = status_.include_prereleases;
    auto_install = status_.auto_install_enabled;
  }

  std::string meta_url;
  std::string matched_tag;
  std::string api_body;
  DWORD api_status = 0;
  std::string api_err;
  if (winhttp_get_text("https://api.github.com/repos/DLinacre/AUDIO-STUDIO/releases?per_page=8",
                       kMaxReleasesApiBytes,
                       L"Accept: application/vnd.github+json\r\n",
                       api_body,
                       api_status,
                       api_err)) {
    pick_latest_release_version_json_url(api_body, include_pre, meta_url, matched_tag);
  }

  if (meta_url.empty()) {
    meta_url = "https://github.com/DLinacre/AUDIO-STUDIO/releases/latest/download/version.json";
  }

  std::string meta_body;
  DWORD meta_status = 0;
  std::string meta_err;
  if (!winhttp_get_text(meta_url, kMaxMetadataBytes, nullptr, meta_body, meta_status, meta_err)) {
    std::lock_guard<std::mutex> lk(mu_);
    status_.busy = false;
    status_.last_checked_utc = utc_now_iso();
    if (meta_status == 404 && !api_err.empty()) {
      status_.state = "error";
      status_.last_error = api_err;
      status_.message = api_err;
    } else if (meta_status == 404) {
      status_.state = "up_to_date";
      status_.update_available = false;
      status_.message = "No newer release manifest published yet (" + current_version_ + ").";
    } else {
      status_.state = "error";
      status_.last_error = meta_err;
      status_.message = meta_err;
    }
    return;
  }

  StudioReleaseManifest manifest;
  std::string parse_err;
  if (!parse_studio_release_manifest(meta_body, manifest, &parse_err)) {
    std::lock_guard<std::mutex> lk(mu_);
    status_.busy = false;
    status_.state = "error";
    status_.last_checked_utc = utc_now_iso();
    status_.last_error = parse_err;
    status_.message = parse_err;
    return;
  }

  StudioVersion cur_ver{}, rem_ver{};
  bool cur_ok = parse_studio_version(current_version_, cur_ver);
  bool rem_ok = parse_studio_version(manifest.version, rem_ver);
  bool newer = cur_ok && rem_ok && compare_studio_versions(rem_ver, cur_ver) > 0;

  {
    std::lock_guard<std::mutex> lk(mu_);
    pending_manifest_ = manifest;
    has_manifest_ = newer;
    status_.latest_version = manifest.version;
    status_.latest_tag = manifest.tag;
    status_.latest_channel = manifest.channel;
    status_.latest_sha256 = manifest.installer_sha256;
    status_.total_bytes = manifest.installer_size_bytes;
    status_.release_notes_url =
        manifest.release_notes_url.empty() ? std::string(kReleasesUrl) : manifest.release_notes_url;
    status_.last_checked_utc = utc_now_iso();
    status_.update_available = newer;

    if (!newer) {
      status_.busy = false;
      status_.state = "up_to_date";
      status_.message = "You are on the latest version (" + current_version_ + ").";
      return;
    }

    if (!(allow_auto_install && auto_install)) {
      status_.busy = false;
      status_.state = "update_available";
      status_.message = "Update " + manifest.tag + " is available (SHA-256 verified manifest).";
      return;
    }

    status_.state = "downloading";
    status_.progress_percent = 0;
    status_.downloaded_bytes = 0;
    status_.message = "Auto-installing verified update " + manifest.tag + "...";
  }

  run_download_and_install();
#endif
}

void UpdateManager::run_download_and_install() {
#ifndef _WIN32
  std::lock_guard<std::mutex> lk(mu_);
  status_.busy = false;
  status_.state = "error";
  status_.last_error = "Windows installer execution is unavailable on Linux.";
  status_.message = status_.last_error;
#else
  StudioReleaseManifest manifest;
  std::function<void()> shutdown_cb;
  {
    std::lock_guard<std::mutex> lk(mu_);
    manifest = pending_manifest_;
    shutdown_cb = request_shutdown_;
  }

  wchar_t temp_buf[MAX_PATH]{};
  DWORD tlen = GetTempPathW(MAX_PATH, temp_buf);
  fs::path update_dir = (tlen > 0)
                            ? (fs::path(temp_buf) / "LIN4CRE-AudioStudio-Update")
                            : (fs::temp_directory_path() / "LIN4CRE-AudioStudio-Update");
  std::error_code ec;
  fs::create_directories(update_dir, ec);

  fs::path part_path = update_dir / "LIN4CRE-AudioStudio-Setup.exe.part";
  fs::path setup_path = update_dir / "LIN4CRE-AudioStudio-Setup.exe";
  fs::remove(part_path, ec);

  std::string dl_err;
  bool dl_ok = winhttp_download_file(
      manifest.installer_url,
      part_path,
      manifest.installer_size_bytes,
      cancel_requested_,
      [this](uint64_t got, uint64_t total) {
        std::lock_guard<std::mutex> lk(mu_);
        status_.downloaded_bytes = got;
        status_.total_bytes = total;
        status_.progress_percent = total > 0 ? static_cast<int>((got * 100ULL) / total) : 0;
      },
      dl_err);

  if (!dl_ok) {
    std::lock_guard<std::mutex> lk(mu_);
    status_.busy = false;
    status_.progress_percent = 0;
    if (cancel_requested_.load()) {
      status_.state = "cancelled";
      status_.last_error.clear();
      status_.message = "Update download cancelled.";
    } else {
      status_.state = "error";
      status_.last_error = dl_err;
      status_.message = dl_err;
    }
    return;
  }

  {
    std::lock_guard<std::mutex> lk(mu_);
    status_.state = "verifying";
    status_.progress_percent = 100;
    status_.message = "Verifying SHA-256 checksum of downloaded installer...";
  }

  std::string actual_sha;
  uint64_t actual_bytes = 0;
  if (!sha256_file_hex(part_path.string(), actual_sha, &actual_bytes) ||
      actual_bytes != manifest.installer_size_bytes ||
      actual_sha != manifest.installer_sha256) {
    fs::remove(part_path, ec);
    std::lock_guard<std::mutex> lk(mu_);
    status_.busy = false;
    status_.state = "error";
    status_.last_error = "SHA-256 verification failed; deleted unverified download. Visit GitHub Releases manually.";
    status_.message = status_.last_error;
    return;
  }

  fs::remove(setup_path, ec);
  fs::rename(part_path, setup_path, ec);
  if (ec) {
    fs::remove(part_path, ec);
    std::lock_guard<std::mutex> lk(mu_);
    status_.busy = false;
    status_.state = "error";
    status_.last_error = "Failed staging verified installer.";
    status_.message = status_.last_error;
    return;
  }

  // Determine install directory (in-place if installed by Inno Setup, otherwise default user dir)
  bool has_uninstaller = fs::exists(fs::path(exe_dir_) / "unins000.exe", ec);
  std::string target_dir;
  if (has_uninstaller) {
    target_dir = exe_dir_;
  } else {
    const char* local_app = std::getenv("LOCALAPPDATA");
    target_dir = (local_app && *local_app)
                     ? (fs::path(local_app) / "Programs" / "LIN4CRE Audio Studio").string()
                     : exe_dir_;
  }
  std::string relaunch_exe = (fs::path(target_dir) / "AudioStudio.exe").string();
  std::string dir_arg = "/DIR=" + target_dir;

  fs::path script_path = update_dir / "apply_update.ps1";
  {
    std::ofstream ps(script_path, std::ios::binary | std::ios::trunc);
    if (!ps) {
      std::lock_guard<std::mutex> lk(mu_);
      status_.busy = false;
      status_.state = "error";
      status_.last_error = "Failed writing updater helper script.";
      status_.message = status_.last_error;
      return;
    }
    DWORD pid = GetCurrentProcessId();
    ps << "$ErrorActionPreference = 'SilentlyContinue'\n"
       << "Wait-Process -Id " << pid << " -Timeout 15\n"
       << "Start-Sleep -Milliseconds 400\n"
       << "$p = Start-Process -FilePath " << ps_single_quote(setup_path.string())
       << " -ArgumentList @('/SILENT','/SUPPRESSMSGBOXES','/NORESTART',"
       << ps_single_quote(dir_arg) << ") -Wait -PassThru\n"
       << "if ($p -and $p.ExitCode -eq 0 -and (Test-Path -LiteralPath "
       << ps_single_quote(relaunch_exe) << ")) {\n"
       << "  Start-Process -FilePath " << ps_single_quote(relaunch_exe) << "\n"
       << "}\n";
  }

  std::wstring cmd = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"" +
                     ytl::utf8_to_wide(script_path.string()) + L"\"";
  std::vector<wchar_t> cmd_mut(cmd.begin(), cmd.end());
  cmd_mut.push_back(L'\0');

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  BOOL launched = CreateProcessW(nullptr, cmd_mut.data(), nullptr, nullptr, FALSE,
                                 CREATE_NO_WINDOW | DETACHED_PROCESS,
                                 nullptr, nullptr, &si, &pi);
  if (!launched) {
    std::lock_guard<std::mutex> lk(mu_);
    status_.busy = false;
    status_.state = "error";
    status_.last_error = "Verified installer is staged at " + setup_path.string() +
                         " but could not be auto-launched.";
    status_.message = status_.last_error;
    return;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);

  {
    std::lock_guard<std::mutex> lk(mu_);
    status_.busy = false;
    status_.state = "installing";
    status_.message = "SHA-256 verified. Installing " + manifest.tag + " and restarting...";
  }

  if (shutdown_cb) {
    shutdown_cb();
  }
#endif
}

}  // namespace studio::updater
