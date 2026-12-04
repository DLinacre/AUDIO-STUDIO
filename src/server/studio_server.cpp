#include "studio_server.h"
#include "../../third_party/dr_libs/dr_wav.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commdlg.h>
#include <shobjidl.h>
#include <winhttp.h>
#include <bcrypt.h>
using sock_t = SOCKET;
static constexpr sock_t kInvalidSock = INVALID_SOCKET;
static void close_sock(sock_t s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using sock_t = int;
static constexpr sock_t kInvalidSock = -1;
static void close_sock(sock_t s) { close(s); }
#endif

namespace fs = std::filesystem;

namespace studio::server {

namespace {

constexpr size_t kMaxRequestBytes = 2 * 1024 * 1024;  // 2 MB strict body limit

bool default_os_random_bytes(uint8_t* dst, size_t len, std::string* err_out) {
  if (!dst || len == 0) {
    if (err_out) *err_out = "Invalid RNG buffer arguments.";
    return false;
  }
#ifdef _WIN32
  NTSTATUS st = BCryptGenRandom(nullptr, dst, static_cast<ULONG>(len),
                                BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  if (st != 0) {
    if (err_out) {
      char buf[96];
      std::snprintf(buf, sizeof(buf), "OS CSPRNG BCryptGenRandom failed (NTSTATUS 0x%08lX).",
                    static_cast<unsigned long>(st));
      *err_out = buf;
    }
    return false;
  }
  return true;
#else
  int fd = ::open("/dev/urandom", O_RDONLY);
  if (fd < 0) {
    if (err_out) {
      *err_out = std::string("OS CSPRNG open(/dev/urandom) failed: ") + std::strerror(errno);
    }
    return false;
  }
  size_t total = 0;
  while (total < len) {
    ssize_t n = ::read(fd, dst + total, len - total);
    if (n < 0) {
      if (errno == EINTR) continue;
      if (err_out) {
        *err_out = std::string("OS CSPRNG read(/dev/urandom) failed: ") + std::strerror(errno);
      }
      ::close(fd);
      return false;
    }
    if (n == 0) {
      if (err_out) *err_out = "OS CSPRNG read(/dev/urandom) hit unexpected EOF.";
      ::close(fd);
      return false;
    }
    total += static_cast<size_t>(n);
  }
  ::close(fd);
  return true;
#endif
}

bool generate_random_hex_token(
    const std::function<bool(uint8_t*, size_t, std::string*)>& rng_fn,
    std::string& token_out,
    std::string& err_out) {
  token_out.clear();
  err_out.clear();
  std::array<unsigned char, 32> bytes{};
  bool ok = rng_fn ? rng_fn(bytes.data(), bytes.size(), &err_out)
                   : default_os_random_bytes(bytes.data(), bytes.size(), &err_out);
  if (!ok) {
    if (err_out.empty()) err_out = "OS cryptographic random number generator failed.";
    return false;
  }
  static const char kHex[] = "0123456789abcdef";
  token_out.reserve(bytes.size() * 2);
  for (unsigned char b : bytes) {
    token_out.push_back(kHex[(b >> 4) & 0x0F]);
    token_out.push_back(kHex[b & 0x0F]);
  }
  return token_out.size() == 64;
}

void append_calibration_json(std::ostringstream& os, const studio::audio::CalibrationStatus& cal) {
  os << "{"
     << "\"state\":\"" << studio::audio::calibration_state_name(cal.state) << "\","
     << "\"phase\":\"" << studio::audio::calibration_phase_name(cal.phase) << "\","
     << "\"reference_endpoint_id\":\"" << studio::library::json_escape(cal.reference_endpoint_id) << "\","
     << "\"target_endpoint_id\":\"" << studio::library::json_escape(cal.target_endpoint_id) << "\","
     << "\"mic_device_id\":\"" << studio::library::json_escape(cal.mic_device_id) << "\","
     << "\"mic_ready\":" << (cal.mic_ready ? "true" : "false") << ","
     << "\"valid\":" << (cal.valid ? "true" : "false") << ","
     << "\"delay_ms\":" << cal.delay_ms << ","
     << "\"reference_arrival_ms\":" << cal.reference_arrival_ms << ","
     << "\"target_arrival_ms\":" << cal.target_arrival_ms << ","
     << "\"reference_correlation\":" << cal.reference_correlation << ","
     << "\"target_correlation\":" << cal.target_correlation << ","
     << "\"peak_correlation\":" << cal.peak_correlation << ","
     << "\"recommended_delay_endpoint_id\":\"" << studio::library::json_escape(cal.recommended_delay_endpoint_id) << "\","
     << "\"recommended_delay_ms\":" << cal.recommended_delay_ms << ","
     << "\"applied\":" << (cal.applied ? "true" : "false") << ","
     << "\"can_undo\":" << (cal.can_undo ? "true" : "false") << ","
     << "\"message\":\"" << studio::library::json_escape(cal.message) << "\""
     << "}";
}

void append_bt_peripherals_json(std::ostringstream& os, const studio::audio::BluetoothSnapshot& bt) {
  os << "[";
  for (size_t i = 0; i < bt.peripherals.size(); ++i) {
    const auto& p = bt.peripherals[i];
    if (i > 0) os << ",";
    os << "{"
       << "\"aep_id\":\"" << studio::library::json_escape(p.aep_id) << "\","
       << "\"name\":\"" << studio::library::json_escape(p.name) << "\","
       << "\"container_id\":\"" << studio::library::json_escape(p.container_id) << "\","
       << "\"address\":\"" << studio::library::json_escape(p.address) << "\","
       << "\"category\":\"" << studio::library::json_escape(p.category) << "\","
       << "\"is_connected\":" << (p.known_connected ? (p.is_connected ? "true" : "false") : "null") << ","
       << "\"is_paired\":" << (p.known_paired ? (p.is_paired ? "true" : "false") : "null") << ","
       << "\"is_present\":" << (p.known_present ? (p.is_present ? "true" : "false") : "null") << ","
       << "\"link_state\":\"" << studio::audio::bt_link_state_name(p.link_state) << "\","
       << "\"kind\":\"" << studio::audio::bt_device_kind_name(p.kind) << "\","
       << "\"profile\":\"" << studio::audio::bt_profile_name(p.profile) << "\","
       << "\"profile_label\":\"" << studio::library::json_escape(studio::audio::bt_profile_label(p.profile)) << "\","
       << "\"render_endpoint_ids\":[";
    for (size_t j = 0; j < p.render_endpoint_ids.size(); ++j) {
      if (j > 0) os << ",";
      os << "\"" << studio::library::json_escape(p.render_endpoint_ids[j]) << "\"";
    }
    os << "],\"capture_endpoint_ids\":[";
    for (size_t j = 0; j < p.capture_endpoint_ids.size(); ++j) {
      if (j > 0) os << ",";
      os << "\"" << studio::library::json_escape(p.capture_endpoint_ids[j]) << "\"";
    }
    os << "]}";
  }
  os << "]";
}

std::string url_decode(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '%' && i + 2 < in.size()) {
      char hex[3] = {in[i + 1], in[i + 2], 0};
      char* end = nullptr;
      long val = std::strtol(hex, &end, 16);
      if (end == hex + 2) {
        out.push_back(static_cast<char>(val));
        i += 2;
        continue;
      }
    } else if (in[i] == '+') {
      out.push_back(' ');
      continue;
    }
    out.push_back(in[i]);
  }
  return out;
}

std::string query_param(const std::string& query, const std::string& key) {
  size_t pos = 0;
  while (pos < query.size()) {
    size_t amp = query.find('&', pos);
    std::string part = (amp == std::string::npos) ? query.substr(pos) : query.substr(pos, amp - pos);
    size_t eq = part.find('=');
    if (eq != std::string::npos) {
      if (url_decode(part.substr(0, eq)) == key) {
        return url_decode(part.substr(eq + 1));
      }
    }
    if (amp == std::string::npos) break;
    pos = amp + 1;
  }
  return {};
}

std::string mime_for_ext(const std::string& ext) {
  std::string e = ytl::to_lower_ascii(ext);
  if (e == ".html") return "text/html; charset=utf-8";
  if (e == ".css") return "text/css; charset=utf-8";
  if (e == ".js") return "application/javascript; charset=utf-8";
  if (e == ".json") return "application/json; charset=utf-8";
  if (e == ".svg") return "image/svg+xml";
  if (e == ".png") return "image/png";
  if (e == ".jpg" || e == ".jpeg") return "image/jpeg";
  return "application/octet-stream";
}

HttpResponse json_resp(int status, const std::string& json) {
  HttpResponse r;
  r.status = status;
  r.content_type = "application/json; charset=utf-8";
  r.body = json;
  return r;
}

HttpResponse json_error(int status, const std::string& message) {
  return json_resp(status, "{\"ok\":false,\"error\":\"" + studio::library::json_escape(message) + "\"}");
}

std::string read_file_bytes(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

std::string status_phrase(int code) {
  switch (code) {
    case 200: return "OK";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default: return "OK";
  }
}

bool parse_http_request(const std::string& raw, HttpRequest& out) {
  size_t hdr_end = raw.find("\r\n\r\n");
  if (hdr_end == std::string::npos) return false;
  std::string head = raw.substr(0, hdr_end);
  out.body = raw.substr(hdr_end + 4);

  std::istringstream iss(head);
  std::string req_line;
  if (!std::getline(iss, req_line)) return false;
  if (!req_line.empty() && req_line.back() == '\r') req_line.pop_back();

  size_t sp1 = req_line.find(' ');
  if (sp1 == std::string::npos) return false;
  size_t sp2 = req_line.find(' ', sp1 + 1);
  if (sp2 == std::string::npos) return false;

  out.method = req_line.substr(0, sp1);
  std::string target = req_line.substr(sp1 + 1, sp2 - sp1 - 1);
  size_t q = target.find('?');
  if (q == std::string::npos) {
    out.path = target;
    out.query.clear();
  } else {
    out.path = target.substr(0, q);
    out.query = target.substr(q + 1);
  }

  std::string line;
  while (std::getline(iss, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    size_t col = line.find(':');
    if (col == std::string::npos) continue;
    std::string k = ytl::to_lower_ascii(ytl::trim(line.substr(0, col)));
    std::string v = ytl::trim(line.substr(col + 1));
    out.headers[k] = v;
  }
  return true;
}

#ifdef _WIN32
std::string winhttp_get_lrclib(const std::string& host,
                               const std::string& path_and_query,
                               int* status_out,
                               std::string* retry_after_out) {
  if (status_out) *status_out = 0;
  if (retry_after_out) retry_after_out->clear();
  HINTERNET sess = WinHttpOpen(L"LIN4CRE-AudioStudio/1.0 (https://github.com/LIN4CRE)",
                               WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!sess) return {};
  WinHttpSetTimeouts(sess, 6000, 6000, 6000, 10000);
  HINTERNET conn = WinHttpConnect(sess, ytl::utf8_to_wide(host).c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
  if (!conn) { WinHttpCloseHandle(sess); return {}; }
  HINTERNET req = WinHttpOpenRequest(conn, L"GET", ytl::utf8_to_wide(path_and_query).c_str(),
                                     nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     WINHTTP_FLAG_SECURE);
  if (!req) { WinHttpCloseHandle(conn); WinHttpCloseHandle(sess); return {}; }
  std::string out;
  if (WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
      WinHttpReceiveResponse(req, nullptr)) {
    DWORD st = 0, st_len = sizeof(st);
    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &st, &st_len, WINHTTP_NO_HEADER_INDEX)) {
      if (status_out) *status_out = static_cast<int>(st);
    }
    wchar_t ra_buf[64]{};
    DWORD ra_len = sizeof(ra_buf);
    if (retry_after_out &&
        WinHttpQueryHeaders(req, WINHTTP_QUERY_RETRY_AFTER,
                            WINHTTP_HEADER_NAME_BY_INDEX, ra_buf, &ra_len, WINHTTP_NO_HEADER_INDEX)) {
      *retry_after_out = ytl::wide_to_utf8(ra_buf);
    }
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(req, &avail) && avail > 0 && out.size() < (1u << 20)) {
      std::string chunk(avail, '\0');
      DWORD got = 0;
      if (!WinHttpReadData(req, chunk.data(), avail, &got) || got == 0) break;
      chunk.resize(got);
      out += chunk;
    }
  }
  WinHttpCloseHandle(req);
  WinHttpCloseHandle(conn);
  WinHttpCloseHandle(sess);
  return out;
}

std::string url_encode_utf8(const std::string& s) {
  static const char hex[] = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : s) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else if (c == ' ') {
      out += "%20";
    } else {
      out.push_back('%');
      out.push_back(hex[(c >> 4) & 0xF]);
      out.push_back(hex[c & 0xF]);
    }
  }
  return out;
}
#endif

}  // namespace

StudioServer::StudioServer(studio::audio::AudioEngine& engine,
                           studio::library::MusicLibrary& library,
                           const std::string& ui_dir,
                           DesktopLyricsBridge bridge)
    : engine_(engine),
      library_(library),
      ui_dir_(ui_dir),
      bridge_(std::move(bridge)) {
  token_ok_ = generate_random_hex_token(bridge_.os_random_bytes, session_token_, startup_error_);
  if (!token_ok_) {
    session_token_.clear();
  }
}

StudioServer::~StudioServer() {
  stop();
}

std::string StudioServer::base_url() const {
  return "http://127.0.0.1:" + std::to_string(port_);
}

std::string StudioServer::authorized_ui_url() const {
  if (!token_ok_ || session_token_.empty()) return "";
  return base_url() + "/?token=" + session_token_;
}

bool StudioServer::start(uint16_t preferred_port) {
  if (running_.load()) return true;
  if (!token_ok_ || session_token_.size() != 64) {
    if (startup_error_.empty()) {
      startup_error_ = "Refusing to start HTTP server without a valid OS CSPRNG session token.";
    }
    return false;
  }
#ifdef _WIN32
  WSADATA wsa{};
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    startup_error_ = "WSAStartup failed.";
    return false;
  }
#endif

  sock_t fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (fd == kInvalidSock) {
    startup_error_ = "Failed to create loopback TCP socket.";
    return false;
  }

  int reuse = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // STRICTLY 127.0.0.1!
  addr.sin_port = htons(preferred_port);

  if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    startup_error_ = "Failed to bind local server on 127.0.0.1.";
    close_sock(fd);
    return false;
  }
  if (listen(fd, 32) != 0) {
    startup_error_ = "Failed to listen on 127.0.0.1 socket.";
    close_sock(fd);
    return false;
  }

  sockaddr_in bound{};
  socklen_t blen = sizeof(bound);
  if (getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &blen) == 0) {
    port_ = ntohs(bound.sin_port);
  }
  listen_fd_ = static_cast<intptr_t>(fd);
  running_.store(true);
  accept_thread_ = std::thread(&StudioServer::accept_loop, this);
  return true;
}

void StudioServer::stop() {
  if (!running_.exchange(false)) return;
  if (listen_fd_ != -1) {
#ifdef _WIN32
    shutdown(static_cast<sock_t>(listen_fd_), SD_BOTH);
#else
    shutdown(static_cast<sock_t>(listen_fd_), SHUT_RDWR);
#endif
    close_sock(static_cast<sock_t>(listen_fd_));
    listen_fd_ = -1;
  }
  if (accept_thread_.joinable()) accept_thread_.join();
  for (int i = 0; i < 150 && active_clients_.load() > 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

void StudioServer::accept_loop() {
  while (running_.load()) {
    sockaddr_in cli{};
    socklen_t clen = sizeof(cli);
    sock_t cfd = accept(static_cast<sock_t>(listen_fd_), reinterpret_cast<sockaddr*>(&cli), &clen);
    if (cfd == kInvalidSock) {
      if (!running_.load()) break;
      continue;
    }
    if (active_clients_.load() >= kMaxConcurrentClients) {
      static const char kBusy[] =
          "HTTP/1.1 503 Service Unavailable\r\nContent-Type: application/json\r\n"
          "Connection: close\r\nContent-Length: 42\r\n\r\n"
          "{\"ok\":false,\"error\":\"Server busy\"}";
      send(cfd, kBusy, sizeof(kBusy) - 1, 0);
      close_sock(cfd);
      continue;
    }
    active_clients_.fetch_add(1);
    std::thread(&StudioServer::handle_client, this, static_cast<intptr_t>(cfd)).detach();
  }
}

void StudioServer::handle_client(intptr_t sock_fd) {
  struct ClientGuard {
    std::atomic<int>& cnt;
    ~ClientGuard() { cnt.fetch_sub(1); }
  } cguard{active_clients_};

  sock_t fd = static_cast<sock_t>(sock_fd);
#ifdef _WIN32
  DWORD tv_ms = 10000;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv_ms), sizeof(tv_ms));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv_ms), sizeof(tv_ms));
#else
  timeval tv{10, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
  std::string raw;
  char buf[4096];
  size_t content_len = 0;
  size_t hdr_end = std::string::npos;

  while (raw.size() < kMaxRequestBytes + 16384) {
    int n = recv(fd, buf, sizeof(buf), 0);
    if (n <= 0) break;
    raw.append(buf, static_cast<size_t>(n));
    if (hdr_end == std::string::npos) {
      hdr_end = raw.find("\r\n\r\n");
      if (hdr_end != std::string::npos) {
        std::string head_l = ytl::to_lower_ascii(raw.substr(0, hdr_end));
        size_t cl_pos = head_l.find("content-length:");
        if (cl_pos != std::string::npos) {
          content_len = static_cast<size_t>(std::strtoull(head_l.c_str() + cl_pos + 15, nullptr, 10));
          if (content_len > kMaxRequestBytes) {
            HttpResponse r = json_error(413, "Request payload exceeds 2 MB limit.");
            std::ostringstream out;
            out << "HTTP/1.1 413 Payload Too Large\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: "
                << r.body.size() << "\r\n\r\n" << r.body;
            std::string s = out.str();
            send(fd, s.data(), static_cast<int>(s.size()), 0);
            close_sock(fd);
            return;
          }
        }
      }
    }
    if (hdr_end != std::string::npos && raw.size() >= hdr_end + 4 + content_len) {
      break;
    }
  }

  HttpRequest req;
  HttpResponse resp;
  if (!parse_http_request(raw, req)) {
    resp = json_error(400, "Malformed HTTP request.");
  } else {
    resp = handle_http_request(req);
  }

  std::ostringstream out;
  out << "HTTP/1.1 " << resp.status << " " << status_phrase(resp.status) << "\r\n"
      << "Content-Type: " << resp.content_type << "\r\n"
      << "X-Content-Type-Options: nosniff\r\n"
      << "Referrer-Policy: no-referrer\r\n"
      << "Cache-Control: no-store\r\n"
      << "Content-Length: " << resp.body.size() << "\r\n"
      << "Connection: close\r\n";
  for (const auto& [k, v] : resp.extra_headers) {
    out << k << ": " << v << "\r\n";
  }
  out << "\r\n" << resp.body;
  std::string payload = out.str();
  size_t sent = 0;
  while (sent < payload.size()) {
    int n = send(fd, payload.data() + sent, static_cast<int>(payload.size() - sent), 0);
    if (n <= 0) break;
    sent += static_cast<size_t>(n);
  }
  close_sock(fd);
}

bool StudioServer::validate_security(const HttpRequest& req, std::string& reject_reason) const {
  if (!token_ok_ || session_token_.size() != 64) {
    reject_reason = startup_error_.empty() ? "Session token unavailable (OS CSPRNG failure)." : startup_error_;
    return false;
  }
  // 1. Strict Host header validation (DNS rebinding defence)
  auto hit = req.headers.find("host");
  if (hit == req.headers.end() && port_ > 0) {
    reject_reason = "Missing Host header.";
    return false;
  }
  if (hit != req.headers.end()) {
    std::string h = ytl::to_lower_ascii(hit->second);
    std::string expected1 = "127.0.0.1:" + std::to_string(port_);
    std::string expected2 = "localhost:" + std::to_string(port_);
    if (port_ == 0) {
      if (h.rfind("127.0.0.1", 0) != 0 && h.rfind("localhost", 0) != 0) {
        reject_reason = "Invalid Host header.";
        return false;
      }
    } else if (h != expected1 && h != expected2) {
      reject_reason = "Invalid Host header.";
      return false;
    }
  }

  // 2. Strict Origin validation (no wildcard CORS, block cross-origin requests)
  auto oit = req.headers.find("origin");
  if (oit != req.headers.end()) {
    std::string orig = ytl::to_lower_ascii(oit->second);
    std::string allowed1 = "http://127.0.0.1:" + std::to_string(port_);
    std::string allowed2 = "http://localhost:" + std::to_string(port_);
    if (orig != allowed1 && orig != allowed2) {
      reject_reason = "Cross-origin request rejected.";
      return false;
    }
  }

  // 3. Reject cross-site Sec-Fetch-Site requests
  auto sfit = req.headers.find("sec-fetch-site");
  if (sfit != req.headers.end()) {
    std::string sf = ytl::to_lower_ascii(sfit->second);
    if (sf == "cross-site") {
      reject_reason = "Cross-site fetch rejected.";
      return false;
    }
  }

  // 4. Require session token on ALL /api/* requests (either X-Studio-Token header or query token)
  if (ytl::starts_with(req.path, "/api/")) {
    auto tit = req.headers.find("x-studio-token");
    std::string provided = (tit != req.headers.end()) ? tit->second : query_param(req.query, "token");
    if (provided != session_token_) {
      reject_reason = "Missing or invalid X-Studio-Token.";
      return false;
    }
  }

  return true;
}

HttpResponse StudioServer::handle_http_request(const HttpRequest& req) {
  std::string reject_reason;
  if (!validate_security(req, reject_reason)) {
    return json_error(403, reject_reason);
  }
  if (ytl::starts_with(req.path, "/api/")) {
    return route_api(req);
  }
  if (req.method != "GET") {
    return json_error(405, "Method not allowed.");
  }
  return serve_static(req);
}

HttpResponse StudioServer::serve_static(const HttpRequest& req) {
  std::string rel = url_decode(req.path);
  if (rel == "/" || rel.empty()) rel = "/index.html";
  if (rel.front() == '/') rel.erase(rel.begin());

  // Block path traversal, nested traversal, or NUL bytes
  if (rel.find("..") != std::string::npos || rel.find('\\') != std::string::npos ||
      rel.find('\0') != std::string::npos) {
    return json_error(400, "Invalid path.");
  }

  std::string target;
  if (!studio::library::resolve_safe_child_path(ui_dir_, rel, target)) {
    return json_error(400, "Path escapes UI directory.");
  }
  std::error_code ec;
  if (!fs::is_regular_file(target, ec)) {
    return json_error(404, "UI asset not found: " + rel);
  }

  std::string content = read_file_bytes(target);
  if (content.empty()) {
    return json_error(404, "UI asset not found: " + rel);
  }

  // Inject session token cleanly into index.html for local authorized WebView/Edge session
  if (rel == "index.html") {
    const std::string marker = "__STUDIO_TOKEN_PLACEHOLDER__";
    size_t pos = content.find(marker);
    if (pos != std::string::npos) {
      content.replace(pos, marker.size(), session_token_);
    }
  }

  HttpResponse r;
  r.status = 200;
  r.content_type = mime_for_ext(fs::path(target).extension().string());
  r.body = std::move(content);
  return r;
}

HttpResponse StudioServer::route_api(const HttpRequest& req) {
  ytl::JValue body_json;
  if (!req.body.empty()) {
    if (!ytl::json_parse(req.body, body_json) || !body_json.is_object()) {
      return json_error(400, "Request body must be valid JSON object.");
    }
  }

  // 1. Unified State & Diagnostics
  if (req.method == "GET" && req.path == "/api/state") {
    auto diag = engine_.get_diagnostics();
    const auto& spec = diag.spectrum;
    auto settings = library_.get_settings();
    // Auto-restore persistent Bluetooth latency memory for newly attached BT endpoints
    if (!settings.bt_latency_profiles.empty()) {
      auto cur_cfgs = engine_.get_endpoint_configs();
      bool restored_any = false;
      for (auto& c : cur_cfgs) {
        if (c.is_bluetooth && c.bt_latency_source == "none" &&
            studio::library::restore_bt_latency(settings, c.container_id, c.aep_id, c.name,
                                                c.bluetooth_latency_ms, c.user_offset_ms,
                                                c.bt_latency_source)) {
          engine_.upsert_endpoint_config(c);
          restored_any = true;
        }
      }
      if (restored_any) diag = engine_.get_diagnostics();
    }
    studio::copilot::LyricsContextInfo lyr;
    if (bridge_.get_context) lyr = bridge_.get_context();
    studio::audio::BluetoothSnapshot bt_snap;
    if (bridge_.get_bluetooth_snapshot) bt_snap = bridge_.get_bluetooth_snapshot();

    // Compute canonical engine system status from enabled active render endpoints
    size_t active_enabled_count = 0;
    bool any_recovering = false;
    bool any_disconnected = false;
    bool any_endpoint_error = false;
    for (const auto& ep : diag.endpoints) {
      if (ep.enabled && ep.state == studio::audio::EndpointState::Active) {
        ++active_enabled_count;
      }
      if (ep.enabled && ep.state == studio::audio::EndpointState::Recovering) any_recovering = true;
      if (ep.enabled && ep.state == studio::audio::EndpointState::Disconnected) any_disconnected = true;
      if (ep.enabled && ep.state == studio::audio::EndpointState::Error) any_endpoint_error = true;
    }

    std::string sys_code = "all_operational";
    std::string sys_label = "All systems operational";
    if (diag.paused) {
      sys_code = "engine_paused";
      sys_label = "Engine paused";
    } else if ((diag.engine_errors > 0 && active_enabled_count == 0) || any_endpoint_error) {
      sys_code = "audio_error";
      sys_label = "Audio error";
    } else if (any_recovering) {
      sys_code = "recovering";
      sys_label = "Recovering";
    } else if (any_disconnected) {
      sys_code = "device_disconnected";
      sys_label = "Device disconnected";
    } else if (active_enabled_count == 0) {
      sys_code = "no_active_output";
      sys_label = "No active output";
    }

    std::ostringstream os;
    os << "{\"ok\":true,"
       << "\"mode\":\"" << (diag.mode == studio::audio::EngineMode::LoopbackMirror ? "loopback" : "studio_transport") << "\","
       << "\"paused\":" << (diag.paused ? "true" : "false") << ","
       << "\"system_status\":\"" << sys_code << "\","
       << "\"system_status_label\":\"" << sys_label << "\","
       << "\"active_output_count\":" << active_enabled_count << ","
       << "\"sample_rate\":" << diag.sample_rate << ","
       << "\"primary_device_id\":\"" << studio::library::json_escape(diag.primary_device_id) << "\","
       << "\"primary_device_name\":\"" << studio::library::json_escape(diag.primary_device_name) << "\","
       << "\"primary_drift_ppm\":" << diag.primary_drift_ppm << ","
       << "\"master_volume\":" << diag.master_volume << ","
       << "\"master_muted\":" << (diag.master_muted ? "true" : "false") << ","
       << "\"peak_left\":" << diag.peak_left << ","
       << "\"peak_right\":" << diag.peak_right << ","
       << "\"mic_enabled\":" << (diag.mic_enabled ? "true" : "false") << ","
       << "\"mic_peak\":" << diag.mic_pitch.rms_level << ","
       << "\"mic_pitch_hz\":" << diag.mic_pitch.frequency_hz << ","
       << "\"mic_note\":\"" << studio::library::json_escape(diag.mic_pitch.note_name) << "\","
       << "\"recording\":" << (diag.recording_active ? "true" : "false") << ","
       << "\"recording_dropped_frames\":" << diag.recording_dropped_frames << ","
       << "\"transport_playing\":" << (diag.transport_playing ? "true" : "false") << ","
       << "\"transport_pos_ms\":" << diag.transport_pos_ms << ","
       << "\"transport_duration_ms\":" << diag.transport_duration_ms << ","
       << "\"playback_speed\":" << diag.playback_speed << ","
       << "\"pitch_semitones\":" << diag.pitch_semitones << ","
       << "\"vocal_mix\":" << diag.vocal_mix_level << ","
       << "\"instrumental_loaded\":" << (diag.transport_loaded ? "true" : "false") << ","
       << "\"engine_errors\":" << diag.engine_errors << ","
       << "\"last_engine_error\":\"" << studio::library::json_escape(diag.last_engine_error) << "\","
       << "\"bluetooth_adapter\":\"" << studio::audio::adapter_state_name(bt_snap.adapter_state) << "\","
       << "\"bluetooth_adapter_detail\":\"" << studio::library::json_escape(bt_snap.adapter_detail) << "\","
       << "\"bluetooth_peripherals\":";
    append_bt_peripherals_json(os, bt_snap);
    os << ",\"endpoints\":[";
    for (size_t i = 0; i < diag.endpoints.size(); ++i) {
      const auto& ep = diag.endpoints[i];
      if (i > 0) os << ",";
      os << "{"
         << "\"id\":\"" << studio::library::json_escape(ep.id) << "\","
         << "\"name\":\"" << studio::library::json_escape(ep.name) << "\","
         << "\"enabled\":" << (ep.enabled ? "true" : "false") << ","
         << "\"is_primary\":" << (ep.is_primary ? "true" : "false") << ","
         << "\"is_bluetooth\":" << (ep.is_bluetooth ? "true" : "false") << ","
         << "\"is_hands_free\":" << (ep.is_hands_free ? "true" : "false") << ","
         << "\"bt_profile_label\":\"" << studio::library::json_escape(ep.bt_profile_label) << "\","
         << "\"container_id\":\"" << studio::library::json_escape(ep.container_id) << "\","
         << "\"aep_id\":\"" << studio::library::json_escape(ep.aep_id) << "\","
         << "\"is_connected\":" << (ep.is_connected ? "true" : "false") << ","
         << "\"state\":\"" << studio::audio::endpoint_state_name(ep.state) << "\","
         << "\"format\":\"" << studio::audio::sample_format_name(ep.format.format) << "\","
         << "\"sample_rate\":" << ep.format.sample_rate << ","
         << "\"channels\":" << ep.format.channels << ","
         << "\"drift_ppm\":" << ep.drift_ppm << ","
         << "\"buffer_depth_ms\":" << ep.buffer_depth_ms << ","
         << "\"resampling_ratio\":" << ep.resampling_ratio << ","
         << "\"peak_left\":" << ep.peak_left << ","
         << "\"peak_right\":" << ep.peak_right << ","
         << "\"underruns\":" << ep.underruns << ","
         << "\"overruns\":" << ep.overruns << ","
         << "\"recovery_events\":" << ep.recovery_events << ","
         << "\"endpoint_latency_ms\":" << ep.latency.endpoint_latency_ms << ","
         << "\"hardware_latency_ms\":" << ep.latency.hardware_latency_ms << ","
         << "\"bluetooth_latency_ms\":" << ep.latency.bluetooth_latency_ms << ","
         << "\"bt_latency_source\":\"" << studio::library::json_escape(ep.latency.bt_latency_source) << "\","
         << "\"user_offset_ms\":" << ep.latency.user_offset_ms << ","
         << "\"measured_delay_valid\":" << (ep.latency.measured_delay_valid ? "true" : "false") << ","
         << "\"measured_relative_delay_ms\":" << ep.latency.measured_relative_delay_ms << ","
         << "\"measured_reference_id\":\"" << studio::library::json_escape(ep.latency.measured_reference_id) << "\","
         << "\"total_delay_ms\":" << (ep.latency.total_pipeline_ms() + ep.latency.user_offset_ms) << ","
         << "\"applied_delay_ms\":" << ep.buffer_depth_ms << ","
         << "\"volume\":" << ep.dsp.volume << ","
         << "\"muted\":" << (ep.dsp.muted ? "true" : "false") << ","
         << "\"channel_mode\":" << static_cast<int>(ep.dsp.channel_mode) << ","
         << "\"clarity\":" << static_cast<int>(ep.dsp.clarity) << ","
         << "\"bypass\":" << (ep.dsp.bypass ? "true" : "false") << ","
         << "\"soft_limiter\":" << (ep.dsp.soft_limiter ? "true" : "false") << ","
         << "\"last_error\":\"" << studio::library::json_escape(ep.last_error) << "\""
         << "}";
    }
    os << "],\"scenes\":[";
    for (size_t i = 0; i < settings.scenes.size(); ++i) {
      const auto& sc = settings.scenes[i];
      if (i > 0) os << ",";
      os << "{"
         << "\"id\":\"" << studio::library::json_escape(sc.id) << "\","
         << "\"name\":\"" << studio::library::json_escape(sc.name) << "\","
         << "\"follow_windows_default\":" << (sc.follow_windows_default ? "true" : "false") << ","
         << "\"primary_device_id\":\"" << studio::library::json_escape(sc.primary_device_id) << "\","
         << "\"endpoint_count\":" << sc.endpoints.size()
         << "}";
    }
    os << "],\"spectrum\":[";
    for (size_t i = 0; i < spec.size(); ++i) {
      if (i > 0) os << ",";
      os << spec[i];
    }
    auto cal = engine_.get_calibration_status();
    os << "],\"calibration\":";
    append_calibration_json(os, cal);
    os << ",\"lyrics\":{"
       << "\"track_title\":\"" << studio::library::json_escape(lyr.track_title) << "\","
       << "\"track_artist\":\"" << studio::library::json_escape(lyr.track_artist) << "\","
       << "\"state\":\"" << studio::library::json_escape(lyr.lyrics_state) << "\","
       << "\"source\":\"" << studio::library::json_escape(lyr.lyrics_source) << "\","
       << "\"synced\":" << (lyr.lyrics_synced ? "true" : "false") << ","
       << "\"desktop_phase\":\"" << studio::library::json_escape(lyr.desktop_phase) << "\","
       << "\"desktop_detail\":\"" << studio::library::json_escape(lyr.desktop_detail) << "\""
       << "},\"settings\":{"
       << "\"ui_theme\":\"" << studio::library::json_escape(settings.ui_theme) << "\","
       << "\"follow_windows_default\":" << (engine_.follow_windows_default() ? "true" : "false") << ","
       << "\"hfp_auto_guard\":" << (settings.hfp_auto_guard ? "true" : "false") << ","
       << "\"global_bypass_dsp\":" << (settings.global_bypass_dsp ? "true" : "false") << ","
       << "\"clarity_preset\":" << settings.clarity_preset << ","
       << "\"desktop_mode\":\"" << studio::library::json_escape(settings.desktop_mode) << "\","
       << "\"desktop_monitors\":\"" << studio::library::json_escape(settings.desktop_monitors) << "\","
       << "\"media_follow_mode\":\"" << studio::library::json_escape(settings.media_follow_mode) << "\","
       << "\"font_scale\":" << settings.font_scale << ","
       << "\"theme_index\":" << settings.theme_index << ","
       << "\"global_sync_offset_ms\":" << settings.global_sync_offset_ms << ","
       << "\"copilot_enabled\":" << (settings.copilot_enabled ? "true" : "false") << ","
       << "\"copilot_backend\":\"" << studio::library::json_escape(settings.copilot_backend) << "\","
       << "\"copilot_endpoint\":\"" << studio::library::json_escape(settings.copilot_endpoint) << "\","
       << "\"copilot_model\":\"" << studio::library::json_escape(settings.copilot_model) << "\","
       << "\"auto_check_updates\":" << (settings.auto_check_updates ? "true" : "false") << ","
       << "\"auto_install_updates\":" << (settings.auto_install_updates ? "true" : "false") << ","
       << "\"include_prerelease_updates\":" << (settings.include_prerelease_updates ? "true" : "false")
       << "},\"update\":"
       << (bridge_.get_update_status_json
               ? bridge_.get_update_status_json()
               : "{\"current_version\":\"1.2.1-dev\",\"current_channel\":\"development\",\"state\":\"idle\",\"update_available\":false,\"busy\":false,\"support_url\":\"https://www.paypal.me/dlinacre16\",\"site_url\":\"https://lin4cre-audio-studio.vercel.app\"}")
       << "}";
    return json_resp(200, os.str());
  }

  // 2. Enumerate & Scan Devices (auto-discovers wired & Bluetooth endpoints)
  if ((req.method == "GET" && req.path == "/api/devices") ||
      (req.method == "POST" && req.path == "/api/devices/scan")) {
    if (req.method == "POST" && bridge_.refresh_audio_endpoints) {
      bridge_.refresh_audio_endpoints();
      std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
    std::vector<studio::audio::DeviceDescriptor> devs;
    if (bridge_.enumerate_devices) {
      devs = bridge_.enumerate_devices();
    } else {
      for (const auto& ep : engine_.get_endpoint_configs()) {
        studio::audio::DeviceDescriptor dd;
        dd.id = ep.id;
        dd.name = ep.name;
        dd.is_default_render = ep.is_primary;
        dd.is_bluetooth = ep.is_bluetooth;
        dd.is_hands_free = ep.is_hands_free;
        dd.is_active = ep.is_connected;
        dd.bt_profile_label = ep.bt_profile_label;
        dd.container_id = ep.container_id;
        dd.aep_id = ep.aep_id;
        dd.connection_type = ep.is_bluetooth
                                 ? (!ep.bt_profile_label.empty() ? ep.bt_profile_label : "Bluetooth Audio — Profile Unknown")
                                 : "Wired / System";
        dd.state_label = ep.is_connected ? "active" : "unplugged";
        devs.push_back(std::move(dd));
      }
    }
    studio::audio::BluetoothSnapshot bt_snap;
    if (bridge_.get_bluetooth_snapshot) bt_snap = bridge_.get_bluetooth_snapshot();
    std::ostringstream os;
    os << "{\"ok\":true,"
       << "\"bluetooth_adapter\":\"" << studio::audio::adapter_state_name(bt_snap.adapter_state) << "\","
       << "\"bluetooth_adapter_detail\":\"" << studio::library::json_escape(bt_snap.adapter_detail) << "\","
       << "\"bluetooth_peripherals\":";
    append_bt_peripherals_json(os, bt_snap);
    os << ",\"devices\":[";
    for (size_t i = 0; i < devs.size(); ++i) {
      if (i > 0) os << ",";
      os << "{\"id\":\"" << studio::library::json_escape(devs[i].id) << "\","
         << "\"name\":\"" << studio::library::json_escape(devs[i].name) << "\","
         << "\"is_default\":" << (devs[i].is_default_render ? "true" : "false") << ","
         << "\"is_bluetooth\":" << (devs[i].is_bluetooth ? "true" : "false") << ","
         << "\"is_hands_free\":" << (devs[i].is_hands_free ? "true" : "false") << ","
         << "\"bt_profile\":\"" << studio::audio::bt_profile_name(devs[i].bt_profile) << "\","
         << "\"bt_profile_label\":\"" << studio::library::json_escape(devs[i].bt_profile_label) << "\","
         << "\"container_id\":\"" << studio::library::json_escape(devs[i].container_id) << "\","
         << "\"aep_id\":\"" << studio::library::json_escape(devs[i].aep_id) << "\","
         << "\"is_active\":" << (devs[i].is_active ? "true" : "false") << ","
         << "\"is_capture\":" << (devs[i].is_capture ? "true" : "false") << ","
         << "\"connection_type\":\"" << studio::library::json_escape(devs[i].connection_type) << "\","
         << "\"state_label\":\"" << studio::library::json_escape(devs[i].state_label) << "\","
         << "\"sample_rate\":" << devs[i].native_format.sample_rate << ","
         << "\"channels\":" << devs[i].native_format.channels << ","
         << "\"format\":\"" << studio::audio::sample_format_name(devs[i].native_format.format) << "\"}";
    }
    os << "]}";
    return json_resp(200, os.str());
  }

  // 3. Routing Mode & Endpoint Config
  if (req.method == "POST" && req.path == "/api/routing/mode") {
    std::string mode = body_json.get_str("mode");
    if (mode == "loopback") engine_.set_mode(studio::audio::EngineMode::LoopbackMirror);
    else if (mode == "studio_transport") engine_.set_mode(studio::audio::EngineMode::StudioTransport);
    if (const auto* p = body_json.find("paused")) engine_.set_paused(p->b);
    auto s = library_.get_settings();
    bool s_dirty = false;
    if (const auto* fw = body_json.find("follow_windows_default")) {
      engine_.set_follow_windows_default(fw->b);
      s.follow_windows_default = fw->b;
      s_dirty = true;
    }
    std::string pid = body_json.get_str("primary_device_id");
    if (!pid.empty()) {
      engine_.set_follow_windows_default(false);
      engine_.set_primary_device(pid);
      s.follow_windows_default = false;
      s.primary_device_id = pid;
      s_dirty = true;
    }
    if (s_dirty) library_.update_settings(s);
    if (bridge_.refresh_audio_endpoints) bridge_.refresh_audio_endpoints();
    return json_resp(200, "{\"ok\":true}");
  }

  if (req.method == "POST" && req.path == "/api/routing/endpoint") {
    std::string id = body_json.get_str("id");
    if (id.empty()) return json_error(400, "Endpoint id is required.");
    studio::audio::OutputEndpointConfig cfg;
    cfg.id = id;
    auto existing = engine_.get_endpoint_configs();
    for (const auto& e : existing) {
      if (e.id == id) { cfg = e; break; }
    }
    if (!body_json.get_str("name").empty()) cfg.name = body_json.get_str("name");
    if (!body_json.get_str("container_id").empty()) cfg.container_id = body_json.get_str("container_id");
    if (!body_json.get_str("aep_id").empty()) cfg.aep_id = body_json.get_str("aep_id");
    if (const auto* v = body_json.find("enabled")) cfg.enabled = v->b;
    if (const auto* v = body_json.find("is_bluetooth")) cfg.is_bluetooth = v->b;
    if (const auto* v = body_json.find("is_hands_free")) cfg.is_hands_free = v->b;
    bool latency_edited = false;
    if (const auto* v = body_json.find("bluetooth_latency_ms")) {
      cfg.bluetooth_latency_ms = std::clamp(v->num, 0.0, 1000.0);
      cfg.bt_latency_source = (cfg.bluetooth_latency_ms > 0.0) ? "user" : "none";
      latency_edited = true;
    }
    if (const auto* v = body_json.find("user_offset_ms")) {
      cfg.user_offset_ms = v->num;
      latency_edited = true;
    }
    if (const auto* v = body_json.find("volume")) cfg.dsp.volume = static_cast<float>(std::clamp(v->num, 0.0, 2.0));
    if (const auto* v = body_json.find("muted")) cfg.dsp.muted = v->b;
    if (const auto* v = body_json.find("bypass")) cfg.dsp.bypass = v->b;
    if (const auto* v = body_json.find("soft_limiter")) cfg.dsp.soft_limiter = v->b;
    if (const auto* v = body_json.find("clarity")) {
      int p = static_cast<int>(v->num);
      cfg.dsp.clarity = static_cast<studio::audio::ClarityPreset>(std::clamp(p, 0, 2));
      if (p > 0) cfg.dsp.bypass = false;
    }
    if (const auto* v = body_json.find("channel_mode")) {
      int cm = static_cast<int>(v->num);
      cfg.dsp.channel_mode = static_cast<studio::audio::ChannelMode>(std::clamp(cm, 0, 3));
    }

    auto s = library_.get_settings();
    if (cfg.is_bluetooth && !latency_edited && cfg.bt_latency_source == "none") {
      studio::library::restore_bt_latency(s, cfg.container_id, cfg.aep_id, cfg.name,
                                          cfg.bluetooth_latency_ms, cfg.user_offset_ms,
                                          cfg.bt_latency_source);
    }
    if (cfg.is_bluetooth && latency_edited) {
      studio::library::remember_bt_latency(s, cfg.container_id, cfg.aep_id, cfg.name,
                                           cfg.bluetooth_latency_ms, cfg.user_offset_ms);
    }
    engine_.upsert_endpoint_config(cfg);

    // Persist endpoint configuration
    bool found = false;
    for (auto& sep : s.endpoints) {
      if (sep.id == id) {
        sep.name = cfg.name;
        sep.enabled = cfg.enabled;
        sep.is_bluetooth = cfg.is_bluetooth;
        sep.bluetooth_latency_ms = cfg.bluetooth_latency_ms;
        sep.user_offset_ms = cfg.user_offset_ms;
        sep.volume = cfg.dsp.volume;
        sep.muted = cfg.dsp.muted;
        sep.bypass = cfg.dsp.bypass;
        sep.soft_limiter = cfg.dsp.soft_limiter;
        sep.clarity_preset = static_cast<int>(cfg.dsp.clarity);
        sep.channel_mode = static_cast<int>(cfg.dsp.channel_mode);
        found = true;
        break;
      }
    }
    if (!found) {
      studio::library::EndpointSavedConfig sep;
      sep.id = cfg.id; sep.name = cfg.name; sep.enabled = cfg.enabled;
      sep.is_bluetooth = cfg.is_bluetooth;
      sep.bluetooth_latency_ms = cfg.bluetooth_latency_ms;
      sep.user_offset_ms = cfg.user_offset_ms;
      sep.volume = cfg.dsp.volume; sep.muted = cfg.dsp.muted;
      sep.bypass = cfg.dsp.bypass;
      sep.soft_limiter = cfg.dsp.soft_limiter;
      sep.clarity_preset = static_cast<int>(cfg.dsp.clarity);
      sep.channel_mode = static_cast<int>(cfg.dsp.channel_mode);
      s.endpoints.push_back(std::move(sep));
    }
    library_.update_settings(s);
    if (bridge_.refresh_audio_endpoints) bridge_.refresh_audio_endpoints();
    return json_resp(200, "{\"ok\":true}");
  }

  // 3b. Speaker Scenes / Room Presets
  if (req.method == "GET" && req.path == "/api/scenes") {
    auto s = library_.get_settings();
    std::ostringstream os;
    os << "{\"ok\":true,\"scenes\":[";
    for (size_t i = 0; i < s.scenes.size(); ++i) {
      const auto& sc = s.scenes[i];
      if (i > 0) os << ",";
      os << "{"
         << "\"id\":\"" << studio::library::json_escape(sc.id) << "\","
         << "\"name\":\"" << studio::library::json_escape(sc.name) << "\","
         << "\"follow_windows_default\":" << (sc.follow_windows_default ? "true" : "false") << ","
         << "\"primary_device_id\":\"" << studio::library::json_escape(sc.primary_device_id) << "\","
         << "\"endpoint_count\":" << sc.endpoints.size()
         << "}";
    }
    os << "]}";
    return json_resp(200, os.str());
  }

  if (req.method == "POST" && req.path == "/api/scenes") {
    std::string action = body_json.get_str("action");
    if (action.empty()) action = "save";
    auto s = library_.get_settings();

    if (action == "save") {
      std::string name = ytl::trim(body_json.get_str("name"));
      if (name.empty()) return json_error(400, "Scene name is required.");
      if (name.size() > 64) name.resize(64);
      std::string id = body_json.get_str("id");
      if (id.empty()) {
        for (unsigned char ch : name) {
          if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '_' || ch == '-') {
            id.push_back(static_cast<char>(std::tolower(ch)));
          } else if (ch == ' ') {
            if (id.empty() || id.back() != '_') id.push_back('_');
          }
        }
        while (!id.empty() && id.back() == '_') id.pop_back();
        if (id.empty()) {
          id = "scene_" + std::to_string(
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::system_clock::now().time_since_epoch()).count());
        }
        if (id.size() > 64) id.resize(64);
      }
      if (!studio::library::is_safe_id(id)) {
        return json_error(400, "Scene id must contain only letters, digits, underscores, or hyphens.");
      }

      studio::library::SpeakerScene sc;
      sc.id = id;
      sc.name = name;
      sc.follow_windows_default = engine_.follow_windows_default();
      sc.primary_device_id = engine_.get_diagnostics().primary_device_id;
      for (const auto& ep : engine_.get_endpoint_configs()) {
        studio::library::EndpointSavedConfig sep;
        sep.id = ep.id;
        sep.name = ep.name;
        sep.enabled = ep.enabled;
        sep.is_bluetooth = ep.is_bluetooth;
        sep.bluetooth_latency_ms = ep.bluetooth_latency_ms;
        sep.user_offset_ms = ep.user_offset_ms;
        sep.volume = ep.dsp.volume;
        sep.muted = ep.dsp.muted;
        sep.channel_mode = static_cast<int>(ep.dsp.channel_mode);
        sep.clarity_preset = static_cast<int>(ep.dsp.clarity);
        sep.bypass = ep.dsp.bypass;
        sep.soft_limiter = ep.dsp.soft_limiter;
        sc.endpoints.push_back(std::move(sep));
      }

      bool updated = false;
      for (auto& existing_sc : s.scenes) {
        if (existing_sc.id == sc.id) {
          existing_sc = sc;
          updated = true;
          break;
        }
      }
      if (!updated) s.scenes.push_back(sc);
      library_.update_settings(s);
      return json_resp(200, "{\"ok\":true,\"id\":\"" + studio::library::json_escape(sc.id) +
                                "\",\"name\":\"" + studio::library::json_escape(sc.name) + "\"}");
    }

    if (action == "apply") {
      std::string id = body_json.get_str("id");
      const studio::library::SpeakerScene* target = nullptr;
      for (const auto& sc : s.scenes) {
        if (sc.id == id) { target = &sc; break; }
      }
      if (!target) return json_error(404, "Speaker scene not found.");

      engine_.set_follow_windows_default(target->follow_windows_default);
      s.follow_windows_default = target->follow_windows_default;
      if (!target->follow_windows_default && !target->primary_device_id.empty()) {
        engine_.set_primary_device(target->primary_device_id);
        s.primary_device_id = target->primary_device_id;
      }

      auto current_eps = engine_.get_endpoint_configs();
      for (const auto& saved_ep : target->endpoints) {
        studio::audio::OutputEndpointConfig cfg;
        cfg.id = saved_ep.id;
        cfg.name = saved_ep.name;
        bool exists_now = false;
        for (const auto& cur : current_eps) {
          if (cur.id == saved_ep.id) {
            cfg = cur;
            exists_now = true;
            break;
          }
        }
        if (!exists_now) continue;
        cfg.enabled = saved_ep.enabled;
        cfg.bluetooth_latency_ms = saved_ep.bluetooth_latency_ms;
        cfg.bt_latency_source = (saved_ep.bluetooth_latency_ms > 0.0) ? "user" : "none";
        cfg.user_offset_ms = saved_ep.user_offset_ms;
        cfg.dsp.volume = saved_ep.volume;
        cfg.dsp.muted = saved_ep.muted;
        cfg.dsp.channel_mode = static_cast<studio::audio::ChannelMode>(std::clamp(saved_ep.channel_mode, 0, 3));
        cfg.dsp.clarity = static_cast<studio::audio::ClarityPreset>(std::clamp(saved_ep.clarity_preset, 0, 2));
        cfg.dsp.bypass = saved_ep.bypass;
        cfg.dsp.soft_limiter = saved_ep.soft_limiter;
        engine_.upsert_endpoint_config(cfg);
      }

      s.endpoints = target->endpoints;
      library_.update_settings(s);
      if (bridge_.refresh_audio_endpoints) bridge_.refresh_audio_endpoints();
      return json_resp(200, "{\"ok\":true,\"applied_scene\":\"" + studio::library::json_escape(target->name) + "\"}");
    }

    if (action == "delete") {
      std::string id = body_json.get_str("id");
      auto it = std::remove_if(s.scenes.begin(), s.scenes.end(),
                               [&id](const studio::library::SpeakerScene& sc) { return sc.id == id; });
      if (it == s.scenes.end()) return json_error(404, "Speaker scene not found.");
      s.scenes.erase(it, s.scenes.end());
      library_.update_settings(s);
      return json_resp(200, "{\"ok\":true}");
    }

    return json_error(400, "Unsupported scene action.");
  }

  if (req.method == "POST" && req.path == "/api/routing/test-tone") {
    engine_.trigger_sync_test_tone();
    return json_resp(200, "{\"ok\":true}");
  }

  if (req.method == "GET" && req.path == "/api/routing/calibrate/status") {
    auto cal = engine_.get_calibration_status();
    std::ostringstream os;
    os << "{\"ok\":true,\"calibration\":";
    append_calibration_json(os, cal);
    os << "}";
    return json_resp(200, os.str());
  }

  if (req.method == "POST" && req.path == "/api/routing/calibrate") {
    std::string action = body_json.get_str("action");
    if (action.empty()) action = "start";
    if (action == "cancel") {
      engine_.cancel_calibration();
      return json_resp(200, "{\"ok\":true,\"state\":\"cancelled\",\"note\":\"Acoustic calibration cancelled and routing restored.\"}");
    }
    auto persist_all_offsets = [&]() {
      auto s = library_.get_settings();
      for (const auto& cfg : engine_.get_endpoint_configs()) {
        bool sfound = false;
        for (auto& sep : s.endpoints) {
          if (sep.id == cfg.id) {
            sep.user_offset_ms = cfg.user_offset_ms;
            sfound = true;
            break;
          }
        }
        if (!sfound) {
          studio::library::EndpointSavedConfig sep;
          sep.id = cfg.id; sep.name = cfg.name; sep.enabled = cfg.enabled;
          sep.is_bluetooth = cfg.is_bluetooth;
          sep.bluetooth_latency_ms = cfg.bluetooth_latency_ms;
          sep.user_offset_ms = cfg.user_offset_ms;
          sep.volume = cfg.dsp.volume; sep.muted = cfg.dsp.muted;
          sep.bypass = cfg.dsp.bypass;
          sep.clarity_preset = static_cast<int>(cfg.dsp.clarity);
          sep.channel_mode = static_cast<int>(cfg.dsp.channel_mode);
          s.endpoints.push_back(std::move(sep));
        }
        if (cfg.is_bluetooth && (cfg.bluetooth_latency_ms != 0.0 || cfg.user_offset_ms != 0.0)) {
          studio::library::remember_bt_latency(s, cfg.container_id, cfg.aep_id, cfg.name,
                                               cfg.bluetooth_latency_ms, cfg.user_offset_ms);
        }
      }
      library_.update_settings(s);
    };
    if (action == "apply") {
      std::string err;
      if (!engine_.apply_calibration(&err)) {
        return json_error(400, err.empty() ? "No valid calibration ready to apply." : err);
      }
      persist_all_offsets();
      if (bridge_.refresh_audio_endpoints) bridge_.refresh_audio_endpoints();
      auto cal = engine_.get_calibration_status();
      std::ostringstream os;
      os << "{\"ok\":true,\"applied_endpoint_id\":\""
         << studio::library::json_escape(cal.recommended_delay_endpoint_id)
         << "\",\"applied_offset_ms\":" << cal.recommended_delay_ms
         << ",\"relative_delay_ms\":" << cal.delay_ms
         << ",\"can_undo\":" << (cal.can_undo ? "true" : "false") << "}";
      return json_resp(200, os.str());
    }
    if (action == "undo") {
      std::string err;
      if (!engine_.undo_calibration(&err)) {
        return json_error(400, err.empty() ? "Nothing to undo." : err);
      }
      persist_all_offsets();
      if (bridge_.refresh_audio_endpoints) bridge_.refresh_audio_endpoints();
      return json_resp(200, "{\"ok\":true,\"note\":\"Restored previous routing offsets.\"}");
    }

    // Default: start two-step Reference-vs-Target mic acoustic calibration
    std::string ref_id = body_json.get_str("reference_endpoint_id");
    std::string target_id = body_json.get_str("target_endpoint_id");
    auto existing = engine_.get_endpoint_configs();
    if (target_id.empty()) {
      for (const auto& e : existing) {
        if (e.enabled && !e.is_primary) { target_id = e.id; break; }
      }
      if (target_id.empty() && existing.size() >= 2) target_id = existing.back().id;
    }
    if (ref_id.empty()) {
      for (const auto& e : existing) {
        if (e.is_primary && e.id != target_id) { ref_id = e.id; break; }
      }
      if (ref_id.empty()) {
        for (const auto& e : existing) {
          if (e.id != target_id) { ref_id = e.id; break; }
        }
      }
    }
    std::string mic_id = body_json.get_str("mic_device_id");
    std::string err;
    if (!engine_.start_calibration(ref_id, target_id, mic_id, &err)) {
      return json_error(400, err.empty() ? "Could not start calibration." : err);
    }
    return json_resp(200, "{\"ok\":true,\"state\":\"preparing_mic\",\"note\":\"Opening microphone before emitting isolated Reference & Target probes...\"}");
  }

  // 4. Transport Load & Control (Single Authoritative Clock)
  if (req.method == "POST" && req.path == "/api/transport/load") {
    std::string id = body_json.get_str("track_id");
    if (!studio::library::is_safe_id(id)) return json_error(400, "Invalid track_id.");
    studio::library::TrackEntry t;
    if (!library_.get_track(id, t)) return json_error(404, "Track not found in library.");
    if (!t.media_available || t.original_path.empty()) {
      return json_error(400, "Track has no local audio file available for Studio Transport playback.");
    }
    if (!engine_.load_track(t.id, t.title, t.original_path, t.instrumental_path)) {
      return json_error(400, "Failed to decode audio track.");
    }
    engine_.set_mode(studio::audio::EngineMode::StudioTransport);
    engine_.transport_play();
    library_.record_playback(t.id, t.title, t.artist);

    active_track_id_ = t.id;
    active_pref_key_ = ytl::track_preference_key(ytl::TrackInfo{t.title, t.artist, t.album, t.duration_s, t.title});
    int off_ms = library_.get_track_offset_ms(active_pref_key_);
    ytl::Lyrics parsed;
    if (!t.lrc_text.empty()) {
      ytl::parse_local_lyrics(t.lrc_text, parsed);
    } else if (!t.plain_lyrics.empty()) {
      ytl::parse_local_lyrics(t.plain_lyrics, parsed);
    }
    fallback_lyrics_ = parsed;
    fallback_ctx_.track_title = t.title;
    fallback_ctx_.track_artist = t.artist;
    fallback_ctx_.lyrics_synced = parsed.synced;
    fallback_ctx_.lyrics_state = parsed.lines.empty() ? "not_found" : "ready";
    fallback_ctx_.lyrics_source = parsed.lines.empty() ? "none" : (parsed.synced ? "studio_lrc" : "studio_plain");
    if (bridge_.set_studio_track) {
      bridge_.set_studio_track(t.id, t.title, t.artist, parsed, off_ms);
    }
    if (bridge_.refresh_audio_endpoints) bridge_.refresh_audio_endpoints();
    return json_resp(200, "{\"ok\":true}");
  }

  if (req.method == "POST" && req.path == "/api/transport/control") {
    if (const auto* v = body_json.find("playing")) {
      if (v->b) engine_.transport_play();
      else engine_.transport_pause();
    }
    if (const auto* v = body_json.find("seek_ms")) engine_.transport_seek_ms(v->num);
    if (const auto* v = body_json.find("speed")) engine_.set_playback_speed(v->num);
    if (const auto* v = body_json.find("pitch")) engine_.set_pitch_semitones(static_cast<int>(v->num));
    if (const auto* v = body_json.find("vocal_mix")) {
      float mix = static_cast<float>(std::clamp(v->num, 0.0, 1.0));
      auto mode = (mix <= 0.05f) ? studio::audio::VocalMixMode::Original
                                : studio::audio::VocalMixMode::InstrumentalMix;
      engine_.set_vocal_mix(mode, 1.0f - mix);
    }
    if (const auto* v = body_json.find("master_volume")) {
      bool muted = engine_.get_diagnostics().master_muted;
      if (const auto* m = body_json.find("master_muted")) muted = m->b;
      float clamped = static_cast<float>(std::clamp(v->num, 0.0, 1.5));
      engine_.set_master_volume(clamped, muted);
      auto s = library_.get_settings();
      s.master_volume = clamped;
      library_.update_settings(s);
    } else if (const auto* m = body_json.find("master_muted")) {
      engine_.set_master_volume(engine_.get_diagnostics().master_volume, m->b);
    }
    return json_resp(200, "{\"ok\":true}");
  }

  // 5. Karaoke Mic, Recording, Vocal Reduction
  if (req.method == "POST" && req.path == "/api/karaoke/mic") {
    bool en = engine_.get_diagnostics().mic_enabled;
    if (const auto* v = body_json.find("enabled")) en = v->b;
    engine_.set_mic_enabled(en);
    float gain = static_cast<float>(body_json.get_num("gain", 1.0));
    float reverb_mix = static_cast<float>(body_json.get_num("reverb_mix", 0.25));
    float gate = static_cast<float>(body_json.get_num("gate", 0.01));
    int fx = static_cast<int>(body_json.get_num("fx_mode", 1));
    engine_.set_mic_params(static_cast<studio::audio::MicFxMode>(std::clamp(fx, 0, 5)),
                           gain, reverb_mix, gate);
    return json_resp(200, "{\"ok\":true}");
  }

  if (req.method == "POST" && req.path == "/api/karaoke/record") {
    std::string action = body_json.get_str("action");
    if (action == "start") {
      std::string fname = "recording_" + std::to_string(
          std::chrono::duration_cast<std::chrono::seconds>(
              std::chrono::system_clock::now().time_since_epoch()).count()) + ".wav";
      std::string dst;
      if (!studio::library::resolve_safe_child_path(library_.recordings_dir(), fname, dst)) {
        return json_error(500, "Failed to resolve recordings path.");
      }
      std::string err;
      if (!engine_.start_recording(dst, &err)) {
        return json_error(500, err.empty() ? "Failed to open recording WAV file." : err);
      }
      return json_resp(200, "{\"ok\":true,\"path\":\"" + studio::library::json_escape(dst) + "\"}");
    } else {
      engine_.stop_recording();
      return json_resp(200, "{\"ok\":true}");
    }
  }

  if (req.method == "POST" && req.path == "/api/karaoke/process") {
    std::string id = body_json.get_str("track_id");
    if (!studio::library::is_safe_id(id)) return json_error(400, "Invalid track_id.");

    // Strict concurrency cap (prevents CPU/RAM exhaustion)
    int cur = active_jobs_.fetch_add(1);
    if (cur >= kMaxConcurrentJobs) {
      active_jobs_.fetch_sub(1);
      return json_error(429, "Vocal processing queue is busy (max 2 concurrent jobs).");
    }
    struct Guard { std::atomic<int>& a; ~Guard() { a.fetch_sub(1); } } guard{active_jobs_};

    studio::library::TrackEntry t;
    if (!library_.get_track(id, t)) return json_error(404, "Track not found.");
    if (!t.media_available || t.original_path.empty()) {
      return json_error(400, "Track has no local audio file to process.");
    }

    std::string inst_path;
    if (!studio::library::resolve_safe_child_path(library_.media_dir(), id + "_instrumental.wav", inst_path)) {
      return json_error(400, "Invalid instrumental path.");
    }

    auto res = studio::karaoke::process_centre_vocal_reduction_builtin(t.original_path, inst_path);
    if (!res.ok) {
      t.karaoke_status = "failed";
      t.karaoke_error = res.error;
      t.instrumental_path.clear();  // NEVER silently copy original audio!
      library_.upsert_track(t);
      return json_error(500, "Centre-vocal reduction failed: " + res.error);
    }

    t.instrumental_path = res.output_path;
    t.karaoke_status = "ready";
    t.karaoke_method = "Centre-Vocal Reduction (Linkwitz-Riley 150 Hz + Mid-Side)";
    t.karaoke_error.clear();
    library_.upsert_track(t);
    return json_resp(200, "{\"ok\":true,\"method\":\"" + studio::library::json_escape(t.karaoke_method) +
                              "\",\"instrumental_path\":\"" + studio::library::json_escape(t.instrumental_path) + "\"}");
  }

  // 6. Library, Import, Lyrics, Queue
  if (req.method == "GET" && req.path == "/api/library") {
    std::string q = query_param(req.query, "q");
    std::string genre = query_param(req.query, "genre");
    auto tracks = library_.list_tracks(q);
    auto catalog = library_.get_catalog(genre);
    auto queue = library_.get_queue();
    auto sh = library_.get_search_history();
    auto ph = library_.get_playback_history();

    auto write_list = [](std::ostringstream& os, const std::vector<studio::library::TrackEntry>& list) {
      os << "[";
      for (size_t i = 0; i < list.size(); ++i) {
        const auto& t = list[i];
        if (i > 0) os << ",";
        os << "{"
           << "\"id\":\"" << studio::library::json_escape(t.id) << "\","
           << "\"title\":\"" << studio::library::json_escape(t.title) << "\","
           << "\"artist\":\"" << studio::library::json_escape(t.artist) << "\","
           << "\"genre\":\"" << studio::library::json_escape(t.genre) << "\","
           << "\"duration_s\":" << t.duration_s << ","
           << "\"durationString\":\"" << studio::library::json_escape(t.duration_str) << "\","
           << "\"source_type\":\"" << studio::library::json_escape(t.source_type) << "\","
           << "\"karaoke_status\":\"" << studio::library::json_escape(t.karaoke_status) << "\","
           << "\"karaoke_method\":\"" << studio::library::json_escape(t.karaoke_method) << "\","
           << "\"karaoke_error\":\"" << studio::library::json_escape(t.karaoke_error) << "\","
           << "\"lyrics_status\":\"" << studio::library::json_escape(t.lyrics_status) << "\","
           << "\"lyrics_source\":\"" << studio::library::json_escape(t.lyrics_source) << "\","
           << "\"media_available\":" << (t.media_available ? "true" : "false") << ","
           << "\"sync_offset_ms\":" << t.sync_offset_ms << ","
           << "\"external_url\":\"" << studio::library::json_escape(t.external_url) << "\""
           << "}";
      }
      os << "]";
    };

    std::ostringstream os;
    os << "{\"ok\":true,\"tracks\":";
    write_list(os, tracks);
    os << ",\"catalog\":";
    write_list(os, catalog);
    os << ",\"queue\":";
    write_list(os, queue);
    os << ",\"playback_history\":";
    write_list(os, ph);
    os << ",\"search_history\":[";
    for (size_t i = 0; i < sh.size(); ++i) {
      if (i > 0) os << ",";
      os << "\"" << studio::library::json_escape(sh[i]) << "\"";
    }
    os << "]}";
    return json_resp(200, os.str());
  }

  if (req.method == "POST" && req.path == "/api/library/pick-file") {
#ifdef _WIN32
    std::vector<wchar_t> file_buf(32768, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = nullptr;
    ofn.lpstrFilter = L"Audio Files (*.wav;*.mp3;*.flac)\0*.wav;*.mp3;*.flac\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf.data();
    ofn.nMaxFile = static_cast<DWORD>(file_buf.size());
    ofn.lpstrTitle = L"Import Audio Track(s) into LIN4CRE Audio Studio";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
      std::vector<std::string> paths;
      const wchar_t* p = file_buf.data();
      std::wstring first(p);
      p += first.size() + 1;
      if (*p == L'\0') {
        paths.push_back(ytl::wide_to_utf8(first));
      } else {
        fs::path dir(first);
        while (*p != L'\0') {
          std::wstring name(p);
          paths.push_back(ytl::wide_to_utf8((dir / name).wstring()));
          p += name.size() + 1;
        }
      }
      std::ostringstream os;
      os << "{\"ok\":true,\"cancelled\":false,\"file_path\":\""
         << studio::library::json_escape(paths.empty() ? std::string() : paths.front())
         << "\",\"file_paths\":[";
      for (size_t i = 0; i < paths.size(); ++i) {
        if (i > 0) os << ",";
        os << "\"" << studio::library::json_escape(paths[i]) << "\"";
      }
      os << "]}";
      return json_resp(200, os.str());
    }
    return json_resp(200, "{\"ok\":true,\"cancelled\":true,\"file_path\":\"\",\"file_paths\":[]}");
#else
    return json_error(503, "Native file picker requires Windows desktop. Enter the audio file path directly.");
#endif
  }

  if (req.method == "POST" && req.path == "/api/library/pick-folder") {
#ifdef _WIN32
    HRESULT hr_init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool did_init = SUCCEEDED(hr_init);
    std::string chosen_utf8;
    bool cancelled = true;
    IFileOpenDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg));
    if (SUCCEEDED(hr) && dlg) {
      DWORD opts = 0;
      if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
      }
      dlg->SetTitle(L"Select Music Folder to Import");
      if (SUCCEEDED(dlg->Show(nullptr))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
          PWSTR wpath = nullptr;
          if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &wpath)) && wpath) {
            chosen_utf8 = ytl::wide_to_utf8(wpath);
            cancelled = chosen_utf8.empty();
            CoTaskMemFree(wpath);
          }
          item->Release();
        }
      }
      dlg->Release();
    }
    if (did_init) CoUninitialize();
    if (!SUCCEEDED(hr)) {
      return json_error(500, "Could not open native Windows folder picker.");
    }
    return json_resp(200, "{\"ok\":true,\"cancelled\":" + std::string(cancelled ? "true" : "false") +
                              ",\"folder_path\":\"" + studio::library::json_escape(chosen_utf8) + "\"}");
#else
    return json_error(503, "Native folder picker requires Windows desktop. Enter the folder path directly.");
#endif
  }

  auto serialize_folder_result = [](const studio::library::FolderImportResult& res) {
    std::ostringstream os;
    os << "{\"ok\":true,\"is_folder\":true"
       << ",\"folder_path\":\"" << studio::library::json_escape(res.folder_path) << "\""
       << ",\"scanned_files\":" << res.scanned_files
       << ",\"imported_count\":" << res.imported_count
       << ",\"skipped_existing\":" << res.skipped_existing
       << ",\"failed_count\":" << res.failed_count
       << ",\"errors\":[";
    for (size_t i = 0; i < res.errors.size(); ++i) {
      if (i > 0) os << ",";
      os << "\"" << studio::library::json_escape(res.errors[i]) << "\"";
    }
    os << "]}";
    return os.str();
  };

  if (req.method == "POST" && req.path == "/api/library/import-folder") {
    std::string folder = body_json.get_str("folder_path");
    if (folder.empty()) folder = body_json.get_str("file_path");
    if (folder.empty()) folder = body_json.get_str("path");
    bool recursive = true;
    if (const auto* r = body_json.find("recursive")) recursive = r->b;
    studio::library::FolderImportResult res;
    std::string err;
    if (!library_.import_local_folder(folder, recursive, res, &err)) {
      return json_error(400, err);
    }
    return json_resp(200, serialize_folder_result(res));
  }

  if (req.method == "POST" && req.path == "/api/library/import") {
    // Support batch multi-file array (`file_paths`) from multi-select file picker
    if (const auto* arr = body_json.find("file_paths"); arr && arr->is_array() && !arr->arr.empty()) {
      int imported = 0;
      int failed = 0;
      std::string last_title;
      std::string last_err;
      for (auto rit = arr->arr.rbegin(); rit != arr->arr.rend(); ++rit) {
        if (!rit->is_string()) continue;
        std::string p = rit->str;
        std::string ext = ytl::to_lower_ascii(fs::path(p).extension().string());
        if (ext != ".wav" && ext != ".mp3" && ext != ".flac") {
          ++failed;
          last_err = "Unsupported format: " + p;
          continue;
        }
        studio::library::TrackEntry out;
        std::string err;
        if (library_.import_local_audio(p, "", "", out, &err)) {
          ++imported;
          last_title = out.title;
        } else {
          ++failed;
          last_err = err;
        }
      }
      if (imported == 0) {
        return json_error(400, last_err.empty() ? "No valid audio files imported." : last_err);
      }
      std::ostringstream os;
      os << "{\"ok\":true,\"is_batch\":true,\"imported_count\":" << imported
         << ",\"failed_count\":" << failed
         << ",\"title\":\"" << studio::library::json_escape(last_title) << "\"}";
      return json_resp(200, os.str());
    }

    std::string path = body_json.get_str("file_path");
    std::error_code dec;
#ifdef _WIN32
    fs::path check_p(ytl::utf8_to_wide(path));
#else
    fs::path check_p(path);
#endif
    if (!path.empty() && fs::exists(check_p, dec) && fs::is_directory(check_p, dec)) {
      bool recursive = true;
      if (const auto* r = body_json.find("recursive")) recursive = r->b;
      studio::library::FolderImportResult res;
      std::string err;
      if (!library_.import_local_folder(path, recursive, res, &err)) {
        return json_error(400, err);
      }
      return json_resp(200, serialize_folder_result(res));
    }

    std::string ext = ytl::to_lower_ascii(fs::path(path).extension().string());
    if (ext != ".wav" && ext != ".mp3" && ext != ".flac") {
      return json_error(400, "Unsupported file format. Supported local audio formats: .wav, .mp3, .flac (or enter a folder path).");
    }
    std::string title = body_json.get_str("title");
    std::string artist = body_json.get_str("artist");
    studio::library::TrackEntry out;
    std::string err;
    if (!library_.import_local_audio(path, title, artist, out, &err)) {
      return json_error(400, err);
    }
    return json_resp(200, "{\"ok\":true,\"id\":\"" + studio::library::json_escape(out.id) +
                              "\",\"title\":\"" + studio::library::json_escape(out.title) + "\"}");
  }

  if (req.method == "POST" && req.path == "/api/library/lyrics") {
    std::string id = body_json.get_str("track_id");
    std::string text = body_json.get_str("lyrics");
    bool synced = false;
    if (const auto* s = body_json.find("synced")) synced = s->b;
    std::string source = body_json.get_str("source", "manual");
    if (!library_.save_track_lyrics(id, text, synced, source, false)) {
      return json_error(404, "Track not found or invalid ID.");
    }
    if (id == active_track_id_) {
      ytl::Lyrics parsed;
      ytl::parse_local_lyrics(text, parsed);
      fallback_lyrics_ = parsed;
      fallback_ctx_.lyrics_synced = parsed.synced;
      fallback_ctx_.lyrics_state = parsed.lines.empty() ? "not_found" : "ready";
      fallback_ctx_.lyrics_source = source;
      if (bridge_.set_studio_track) {
        studio::library::TrackEntry t;
        if (library_.get_track(id, t)) {
          bridge_.set_studio_track(t.id, t.title, t.artist, parsed, library_.get_track_offset_ms(active_pref_key_));
        }
      }
    }
    return json_resp(200, "{\"ok\":true}");
  }

  if (req.method == "GET" && req.path == "/api/lyrics/current") {
    auto diag = engine_.get_diagnostics();
    auto settings = library_.get_settings();
    ytl::Lyrics lyr = bridge_.get_active_lyrics ? bridge_.get_active_lyrics() : fallback_lyrics_;
    auto ctx = bridge_.get_context ? bridge_.get_context() : fallback_ctx_;
    int track_off = bridge_.get_active_offset_ms ? bridge_.get_active_offset_ms()
                                                 : library_.get_track_offset_ms(active_pref_key_);
    int64_t pos_ms = bridge_.get_effective_pos_ms
                         ? bridge_.get_effective_pos_ms()
                         : (static_cast<int64_t>(diag.transport_pos_ms) + settings.global_sync_offset_ms + track_off);
    int active_idx = -1;
    if (lyr.synced && !lyr.lines.empty()) {
      for (int i = 0; i < static_cast<int>(lyr.lines.size()); ++i) {
        if (lyr.lines[static_cast<size_t>(i)].t_ms <= pos_ms) active_idx = i;
        else break;
      }
    }
    std::ostringstream os;
    os << "{\"ok\":true,"
       << "\"track_id\":\"" << studio::library::json_escape(active_track_id_) << "\","
       << "\"track_title\":\"" << studio::library::json_escape(ctx.track_title) << "\","
       << "\"track_artist\":\"" << studio::library::json_escape(ctx.track_artist) << "\","
       << "\"synced\":" << (lyr.synced ? "true" : "false") << ","
       << "\"pos_ms\":" << pos_ms << ","
       << "\"track_offset_ms\":" << track_off << ","
       << "\"active_index\":" << active_idx << ","
       << "\"lines\":[";
    for (size_t i = 0; i < lyr.lines.size(); ++i) {
      if (i > 0) os << ",";
      os << "{\"t_ms\":" << lyr.lines[i].t_ms << ",\"text\":\""
         << studio::library::json_escape(lyr.lines[i].text) << "\"}";
    }
    os << "]}";
    return json_resp(200, os.str());
  }

  if (req.method == "POST" && req.path == "/api/lyrics/offset") {
    int delta = static_cast<int>(body_json.get_num("delta_ms", 0.0));
    int next_off = 0;
    if (bridge_.adjust_active_offset_ms) {
      next_off = bridge_.adjust_active_offset_ms(delta);
    } else {
      int cur = active_pref_key_.empty() ? 0 : library_.get_track_offset_ms(active_pref_key_);
      next_off = std::clamp(cur + delta, -60000, 60000);
      if (!active_pref_key_.empty()) {
        library_.set_track_offset_ms(active_pref_key_, next_off);
      }
      if (bridge_.set_studio_track && !active_track_id_.empty()) {
        studio::library::TrackEntry t;
        if (library_.get_track(active_track_id_, t)) {
          ytl::Lyrics lyr = bridge_.get_active_lyrics ? bridge_.get_active_lyrics() : fallback_lyrics_;
          bridge_.set_studio_track(t.id, t.title, t.artist, lyr, next_off);
        }
      }
    }
    return json_resp(200, "{\"ok\":true,\"track_offset_ms\":" + std::to_string(next_off) + "}");
  }

  if (req.method == "GET" && req.path == "/api/diagnostics/report") {
    studio::copilot::LyricsContextInfo lyr = bridge_.get_context ? bridge_.get_context() : fallback_ctx_;
    auto resp = studio::copilot::analyze_deterministic("summary", engine_.get_diagnostics(), lyr);
    const char* user_env = std::getenv("USERNAME");
    if (!user_env) user_env = std::getenv("USER");
    std::string scrubbed = ytl::redact_report(resp.diagnostic_summary,
                                              library_.data_dir(),
                                              user_env ? user_env : "");
    return json_resp(200, "{\"ok\":true,\"report\":\"" + studio::library::json_escape(scrubbed) + "\"}");
  }

  if (req.method == "DELETE" && ytl::starts_with(req.path, "/api/library/")) {
    std::string id = url_decode(req.path.substr(13));
    if (!studio::library::is_safe_id(id)) {
      return json_error(400, "Invalid track ID.");
    }
    if (!library_.delete_track(id, false)) {
      return json_error(404, "Track not found.");
    }
    return json_resp(200, "{\"ok\":true}");
  }

  if (req.method == "POST" && req.path == "/api/queue") {
    std::string action = body_json.get_str("action", "add");
    if (action == "clear") {
      library_.clear_queue();
      return json_resp(200, "{\"ok\":true}");
    }
    if (action == "next") {
      studio::library::TrackEntry next;
      if (!library_.pop_next_from_queue(next)) return json_error(404, "Queue is empty.");
      if (next.media_available && !next.original_path.empty()) {
        if (!engine_.load_track(next.id, next.title, next.original_path, next.instrumental_path)) {
          return json_error(400, "Failed to decode queued track.");
        }
        engine_.set_mode(studio::audio::EngineMode::StudioTransport);
        engine_.transport_play();
      }
      return json_resp(200, "{\"ok\":true,\"title\":\"" + studio::library::json_escape(next.title) + "\"}");
    }
    std::string id = body_json.get_str("track_id");
    studio::library::TrackEntry t;
    if (!library_.get_track(id, t)) return json_error(404, "Track not found.");
    library_.enqueue(t);
    return json_resp(200, "{\"ok\":true}");
  }

  // 7. Lyrics Lookup (LRCLIB compliant) & Desktop Overlay Control
  if (req.method == "POST" && req.path == "/api/lyrics/lookup") {
    std::string title = body_json.get_str("title");
    std::string artist = body_json.get_str("artist");
    double dur = body_json.get_num("duration_s", 0.0);
    if (title.empty()) return json_error(400, "Title is required.");
    library_.record_search(artist.empty() ? title : (artist + " - " + title));

#ifdef _WIN32
    int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch()).count();
    {
      std::lock_guard<std::mutex> lock(rl_mu_);
      if (!lrclib_rl_.allow_request(now_ms)) {
        return json_error(429, "LRCLIB client rate limiter active; please retry shortly.");
      }
      lrclib_rl_.record_request(now_ms);
    }
    std::string q = "/api/search?track_name=" + url_encode_utf8(title);
    if (!artist.empty()) q += "&artist_name=" + url_encode_utf8(artist);
    int st = 0;
    std::string ra;
    std::string raw = winhttp_get_lrclib("lrclib.net", q, &st, &ra);
    if (st == 429 || st == 503) {
      std::lock_guard<std::mutex> lock(rl_mu_);
      lrclib_rl_.record_rate_limit(now_ms, ytl::parse_retry_after_seconds(ra));
      return json_error(st, "LRCLIB requested backoff.");
    }
    if (st != 200 || raw.empty()) {
      return json_error(404, "No LRCLIB match returned (HTTP " + std::to_string(st) + ").");
    }
    ytl::Lyrics best;
    ytl::TrackInfo want{title, artist, "", dur, title};
    if (!ytl::parse_lrclib_payload(raw, want, best)) {
      return json_error(404, "No confident matching lyrics found on LRCLIB.");
    }
    std::ostringstream os;
    os << "{\"ok\":true,\"source\":\"lrclib\",\"synced\":" << (best.synced ? "true" : "false")
       << ",\"lines\":[";
    for (size_t i = 0; i < best.lines.size(); ++i) {
      if (i > 0) os << ",";
      os << "{\"t_ms\":" << best.lines[i].t_ms << ",\"text\":\""
         << studio::library::json_escape(best.lines[i].text) << "\"}";
    }
    os << "]}";
    return json_resp(200, os.str());
#else
    (void)dur;
    return json_error(503, "Online LRCLIB WinHTTP client runs on Windows target.");
#endif
  }

  if (req.method == "POST" && req.path == "/api/lyrics/desktop") {
    auto s = library_.get_settings();
    if (!body_json.get_str("mode").empty()) s.desktop_mode = body_json.get_str("mode");
    if (!body_json.get_str("monitors").empty()) s.desktop_monitors = body_json.get_str("monitors");
    if (!body_json.get_str("media_follow_mode").empty()) s.media_follow_mode = body_json.get_str("media_follow_mode");
    if (const auto* v = body_json.find("font_scale")) s.font_scale = std::clamp(v->num, 0.5, 2.5);
    if (const auto* v = body_json.find("theme_index")) s.theme_index = static_cast<int>(v->num);
    if (const auto* v = body_json.find("global_sync_offset_ms")) s.global_sync_offset_ms = static_cast<int>(v->num);
    library_.update_settings(s);
    if (bridge_.apply_settings) bridge_.apply_settings(s);
    if (body_json.find("retry_attach") && bridge_.retry_desktop_attach) {
      bridge_.retry_desktop_attach();
    }
    return json_resp(200, "{\"ok\":true}");
  }

  // 8. Copilot & Settings
  if (req.method == "GET" && req.path == "/api/copilot/status") {
    auto s = library_.get_settings();
    auto disc = studio::copilot::probe_local_ai(s);
    std::ostringstream os;
    os << "{\"ok\":true,"
       << "\"backend\":\"" << studio::library::json_escape(s.copilot_backend) << "\","
       << "\"endpoint\":\"" << studio::library::json_escape(s.copilot_endpoint) << "\","
       << "\"model\":\"" << studio::library::json_escape(s.copilot_model) << "\","
       << "\"ollama_reachable\":" << (disc.ollama_reachable ? "true" : "false") << ","
       << "\"ollama_endpoint\":\"" << studio::library::json_escape(disc.ollama_endpoint) << "\","
       << "\"llama_cpp_reachable\":" << (disc.llama_cpp_reachable ? "true" : "false") << ","
       << "\"llama_cpp_endpoint\":\"" << studio::library::json_escape(disc.llama_cpp_endpoint) << "\","
       << "\"recommended_lightweight\":\"" << studio::library::json_escape(disc.recommended_lightweight_model) << "\","
       << "\"recommended_alt\":\"" << studio::library::json_escape(disc.recommended_alt_model) << "\","
       << "\"whisper_configured\":" << (disc.whisper_configured ? "true" : "false") << ","
       << "\"whisper_exe_path\":\"" << studio::library::json_escape(s.whisper_exe_path) << "\","
       << "\"whisper_model_path\":\"" << studio::library::json_escape(s.whisper_model_path) << "\","
#ifdef _WIN32
       << "\"whisper_supported\":true,"
#else
       << "\"whisper_supported\":false,"
#endif
       << "\"speech_available\":" << (disc.speech_available ? "true" : "false") << ","
       << "\"installed_models\":[";
    for (size_t i = 0; i < disc.installed_models.size(); ++i) {
      if (i > 0) os << ",";
      os << "\"" << studio::library::json_escape(disc.installed_models[i]) << "\"";
    }
    os << "],\"llama_cpp_models\":[";
    for (size_t i = 0; i < disc.llama_cpp_models.size(); ++i) {
      if (i > 0) os << ",";
      os << "\"" << studio::library::json_escape(disc.llama_cpp_models[i]) << "\"";
    }
    os << "]}";
    return json_resp(200, os.str());
  }

  if (req.method == "POST" && req.path == "/api/copilot/ask") {
    std::string q = body_json.get_str("question");
    if (q.empty()) return json_error(400, "Question is required.");
    studio::copilot::LyricsContextInfo lyr;
    if (bridge_.get_context) lyr = bridge_.get_context();
    auto settings = library_.get_settings();
    auto resp = studio::copilot::ask_copilot(q, engine_.get_diagnostics(), lyr, settings);
#ifdef _WIN32
    if (settings.copilot_speech_enabled) {
      studio::copilot::speak_text_windows(resp.answer, true);
    }
#endif
    std::ostringstream os;
    os << "{\"ok\":true,"
       << "\"used_local_llm\":" << (resp.used_local_llm ? "true" : "false") << ","
       << "\"model_used\":\"" << studio::library::json_escape(resp.model_used) << "\","
       << "\"answer\":\"" << studio::library::json_escape(resp.answer) << "\","
       << "\"diagnostic_summary\":\"" << studio::library::json_escape(resp.diagnostic_summary) << "\","
       << "\"suggested_actions\":[";
    for (size_t i = 0; i < resp.suggested_actions.size(); ++i) {
      const auto& a = resp.suggested_actions[i];
      if (i > 0) os << ",";
      os << "{\"id\":\"" << studio::library::json_escape(a.id) << "\","
         << "\"label\":\"" << studio::library::json_escape(a.label) << "\","
         << "\"description\":\"" << studio::library::json_escape(a.description) << "\","
         << "\"requires_confirmation\":" << (a.requires_confirmation ? "true" : "false") << "}";
    }
    os << "]}";
    return json_resp(200, os.str());
  }

  if (req.method == "POST" && req.path == "/api/copilot/apply") {
    studio::copilot::SuggestedRepairAction act;
    act.id = body_json.get_str("action_id");
    std::string msg;
    bool ok = studio::copilot::apply_safe_repair_action(act, engine_, library_, msg);
    if (act.id == "fix_hfp_guard" && ok && bridge_.refresh_audio_endpoints) {
      bridge_.refresh_audio_endpoints();
    }
    if (act.id == "reattach_desktop_lyrics" && bridge_.retry_desktop_attach) {
      bridge_.retry_desktop_attach();
      ok = true;
      msg = "Triggered Desktop Lyrics wallpaper attachment retry.";
    }
    if (!ok) return json_error(400, msg);
    return json_resp(200, "{\"ok\":true,\"message\":\"" + studio::library::json_escape(msg) + "\"}");
  }

  if (req.method == "POST" && req.path == "/api/whisper/transcribe") {
#ifndef _WIN32
    return json_error(503, "Local whisper.cpp transcription is unavailable on Linux (requires Windows runtime).");
#else
    std::string id = body_json.get_str("track_id");
    if (id.empty()) id = active_track_id_;
    if (!studio::library::is_safe_id(id)) return json_error(400, "Invalid or missing track_id.");
    auto s = library_.get_settings();
    if (s.whisper_exe_path.empty() || s.whisper_model_path.empty()) {
      return json_error(400, "Whisper executable path and GGML model path must be configured in Settings first.");
    }
    studio::library::TrackEntry t;
    if (!library_.get_track(id, t)) return json_error(404, "Track not found.");
    if (!t.media_available || t.original_path.empty()) {
      return json_error(400, "Track has no local audio file to transcribe.");
    }

    int cur = active_jobs_.fetch_add(1);
    if (cur >= kMaxConcurrentJobs) {
      active_jobs_.fetch_sub(1);
      return json_error(429, "Transcription/processing queue is busy (max 2 concurrent jobs).");
    }
    struct Guard { std::atomic<int>& a; ~Guard() { a.fetch_sub(1); } } guard{active_jobs_};

    std::string wav_path = t.original_path;
    bool temp_wav = false;
    if (ytl::to_lower_ascii(fs::path(wav_path).extension().string()) != ".wav") {
      std::vector<float> stereo;
      std::string dec_err;
      if (!studio::audio::decode_audio_file(t.original_path, 16000, stereo, &dec_err)) {
        return json_error(400, dec_err.empty() ? "Failed to decode audio for Whisper." : dec_err);
      }
      std::string tmp_dst;
      if (!studio::library::resolve_safe_child_path(library_.media_dir(), id + "_whisper_tmp.wav", tmp_dst)) {
        return json_error(500, "Invalid temp path.");
      }
      drwav_data_format wfmt{};
      wfmt.container = drwav_container_riff;
      wfmt.format = DR_WAVE_FORMAT_PCM;
      wfmt.channels = 1;
      wfmt.sampleRate = 16000;
      wfmt.bitsPerSample = 16;
      drwav wav{};
      if (!drwav_init_file_write(&wav, tmp_dst.c_str(), &wfmt, nullptr)) {
        return json_error(500, "Failed to write temporary 16kHz WAV for Whisper.");
      }
      std::vector<int16_t> pcm16(stereo.size() / 2);
      for (size_t i = 0; i < pcm16.size(); ++i) {
        float m = std::clamp(0.5f * (stereo[i * 2] + stereo[i * 2 + 1]), -1.0f, 1.0f);
        pcm16[i] = static_cast<int16_t>(std::llround(m * 32767.0f));
      }
      drwav_write_pcm_frames(&wav, pcm16.size(), pcm16.data());
      drwav_uninit(&wav);
      wav_path = tmp_dst;
      temp_wav = true;
    }

    std::string out_lrc;
    std::string err;
    bool ok = studio::copilot::transcribe_local_audio_whisper(
        s.whisper_exe_path, s.whisper_model_path, wav_path, out_lrc, err);
    if (temp_wav) {
      std::error_code ec;
      fs::remove(wav_path, ec);
    }
    if (!ok) {
      return json_error(400, err.empty() ? "Whisper transcription failed." : err);
    }

    library_.save_track_lyrics(t.id, out_lrc, true, "whisper_local_unverified", true);
    return json_resp(200, "{\"ok\":true,\"requires_review\":true,\"lyrics_status\":\"ai_unverified\",\"lyrics\":\"" +
                              studio::library::json_escape(out_lrc) + "\"}");
#endif
  }

  if (req.method == "POST" && req.path == "/api/settings") {
    auto s = library_.get_settings();
    if (!body_json.get_str("ui_theme").empty()) s.ui_theme = body_json.get_str("ui_theme");
    if (const auto* v = body_json.find("follow_windows_default")) {
      s.follow_windows_default = v->b;
      engine_.set_follow_windows_default(v->b);
      if (bridge_.refresh_audio_endpoints) bridge_.refresh_audio_endpoints();
    }
    if (const auto* v = body_json.find("hfp_auto_guard")) s.hfp_auto_guard = v->b;
    if (const auto* v = body_json.find("copilot_enabled")) s.copilot_enabled = v->b;
    if (body_json.find("copilot_backend")) {
      std::string bk = body_json.get_str("copilot_backend");
      if (bk != "ollama" && bk != "llama_cpp" && bk != "diagnostic_only") {
        return json_error(400, "copilot_backend must be 'diagnostic_only', 'ollama', or 'llama_cpp'.");
      }
      s.copilot_backend = bk;
    }
    if (body_json.find("copilot_endpoint")) {
      std::string ep_url = ytl::trim(body_json.get_str("copilot_endpoint"));
      if (!ep_url.empty()) {
        uint16_t def_port = (s.copilot_backend == "llama_cpp") ? 8080 : 11434;
        auto parsed = studio::copilot::parse_local_endpoint(ep_url, def_port);
        if (!parsed.valid) return json_error(400, parsed.error);
        s.copilot_endpoint = parsed.normalized_url;
      } else {
        s.copilot_endpoint.clear();
      }
    }
    if (body_json.find("copilot_model")) s.copilot_model = ytl::trim(body_json.get_str("copilot_model"));
    if (body_json.find("whisper_exe_path")) s.whisper_exe_path = ytl::trim(body_json.get_str("whisper_exe_path"));
    if (body_json.find("whisper_model_path")) s.whisper_model_path = ytl::trim(body_json.get_str("whisper_model_path"));
    if (const auto* v = body_json.find("copilot_use_gpu")) s.copilot_use_gpu = v->b;
    if (const auto* v = body_json.find("copilot_speech_enabled")) s.copilot_speech_enabled = v->b;
    if (const auto* v = body_json.find("global_bypass_dsp")) s.global_bypass_dsp = v->b;
    if (const auto* v = body_json.find("auto_check_updates")) s.auto_check_updates = v->b;
    if (const auto* v = body_json.find("auto_install_updates")) s.auto_install_updates = v->b;
    if (const auto* v = body_json.find("include_prerelease_updates")) s.include_prerelease_updates = v->b;
    library_.update_settings(s);
    if (bridge_.apply_settings) bridge_.apply_settings(s);
    return json_resp(200, "{\"ok\":true}");
  }

  if (req.method == "GET" && req.path == "/api/updates") {
    std::string st = bridge_.get_update_status_json
                         ? bridge_.get_update_status_json()
                         : "{\"current_version\":\"1.0.0-dev\",\"current_channel\":\"development\",\"state\":\"idle\",\"update_available\":false,\"busy\":false,\"support_url\":\"https://www.paypal.me/dlinacre16\",\"site_url\":\"https://lin4cre-audio-studio.vercel.app\"}";
    return json_resp(200, "{\"ok\":true,\"update\":" + st + "}");
  }

  if (req.method == "POST" && req.path == "/api/updates/check") {
    bool started = bridge_.trigger_update_check ? bridge_.trigger_update_check() : false;
    std::string st = bridge_.get_update_status_json ? bridge_.get_update_status_json() : "{}";
    return json_resp(200, "{\"ok\":true,\"started\":" + std::string(started ? "true" : "false") + ",\"update\":" + st + "}");
  }

  if (req.method == "POST" && req.path == "/api/updates/install") {
    bool started = bridge_.trigger_update_install ? bridge_.trigger_update_install() : false;
    std::string st = bridge_.get_update_status_json ? bridge_.get_update_status_json() : "{}";
    if (!started) {
      return json_resp(409, "{\"ok\":false,\"error\":\"No verified update ready or updater is busy.\",\"update\":" + st + "}");
    }
    return json_resp(200, "{\"ok\":true,\"started\":true,\"update\":" + st + "}");
  }

  if (req.method == "POST" && req.path == "/api/updates/cancel") {
    if (bridge_.trigger_update_cancel) bridge_.trigger_update_cancel();
    std::string st = bridge_.get_update_status_json ? bridge_.get_update_status_json() : "{}";
    return json_resp(200, "{\"ok\":true,\"update\":" + st + "}");
  }

  return json_error(404, "Unknown API route: " + req.path);
}

}  // namespace studio::server
