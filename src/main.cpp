#include <utility>

#include <algorithm>
#include <atomic>
#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <boost/beast/websocket.hpp>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <csignal>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "GameServer.hpp"
#include "RateLimiter.hpp"
#include "Utils.hpp"
#include "Validation.hpp"

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;

namespace
{
  constexpr std::size_t maxWsOutboxMessages = 128;
  constexpr std::size_t maxWsOutboxBytes = 1024 * 1024;
  constexpr std::uint64_t maxHttpRequestBodyBytes = 8 * 1024;
  constexpr std::uint32_t maxHttpRequestHeaderBytes = 16 * 1024;
  constexpr std::uintmax_t maxStaticFileBytes = 2 * 1024 * 1024;
  constexpr std::uintmax_t maxDotEnvBytes = 64 * 1024;
  constexpr std::size_t maxDotEnvLines = 512;
  constexpr std::size_t maxDotEnvLineBytes = 4 * 1024;
  constexpr std::chrono::seconds httpSessionTimeout{30};
  constexpr double httpRateLimitBurst = 180.0;
  constexpr double httpRateLimitRefillPerSecond = 12.0;
  struct AppConfig
  {
    std::set<std::string> allowedOrigins;
    bool allowMissingOrigin{false};
    bool wsCompression{true};
  };

  arena::HttpRateLimiter gHttpRateLimiter;
  // Path prefix for the client's scripts and styles, e.g. "/v/0123456789abcdef".
  // Set once before the server starts to accept connections.
  std::string gAssetPrefix;
  std::atomic<std::uint64_t> gHttpResponsesTotal{0};
  std::atomic<std::uint64_t> gHttpDynamicRequestsTotal{0};
  std::atomic<std::uint64_t> gHttpRateLimitRejectionsTotal{0};
  std::atomic<std::uint64_t> gHttpResponses1xx{0};
  std::atomic<std::uint64_t> gHttpResponses2xx{0};
  std::atomic<std::uint64_t> gHttpResponses3xx{0};
  std::atomic<std::uint64_t> gHttpResponses4xx{0};
  std::atomic<std::uint64_t> gHttpResponses5xx{0};

  std::string trim(std::string value)
  {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
      value.erase(value.begin());
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r'))
      value.pop_back();
    return value;
  }

  std::string originFromUrl(const std::string &url)
  {
    const auto schemeEnd = url.find("://");
    if (schemeEnd == std::string::npos)
      return {};

    const auto authorityStart = schemeEnd + 3;
    auto authorityEnd = url.find_first_of("/?#", authorityStart);
    if (authorityEnd == std::string::npos)
      authorityEnd = url.size();

    if (authorityEnd <= authorityStart)
      return {};

    return url.substr(0, authorityEnd);
  }

  std::set<std::string> parseOriginList(const std::string &value)
  {
    std::set<std::string> origins;
    std::size_t start = 0;
    while (start < value.size())
    {
      const auto comma = value.find(',', start);
      const auto end = comma == std::string::npos ? value.size() : comma;
      std::string item = trim(value.substr(start, end - start));
      if (!item.empty())
      {
        if (const std::string origin = originFromUrl(item); !origin.empty())
          item = origin;
        origins.insert(std::move(item));
      }
      if (comma == std::string::npos)
        break;
      start = comma + 1;
    }
    return origins;
  }

  std::vector<std::string> parseCsvList(const std::string &value)
  {
    std::vector<std::string> items;
    std::size_t start = 0;
    while (start < value.size())
    {
      const auto comma = value.find(',', start);
      const auto end = comma == std::string::npos ? value.size() : comma;
      std::string item = trim(value.substr(start, end - start));
      if (!item.empty())
      {
        items.push_back(std::move(item));
      }
      if (comma == std::string::npos)
        break;
      start = comma + 1;
    }
    return items;
  }

  int hexValue(char c)
  {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'a' && c <= 'f')
      return 10 + c - 'a';
    if (c >= 'A' && c <= 'F')
      return 10 + c - 'A';
    return -1;
  }

  std::string urlDecode(std::string_view value)
  {
    std::string out;
    out.reserve(value.size());
    for (std::size_t i = 0; i < value.size(); ++i)
    {
      if (value[i] == '+')
      {
        out.push_back(' ');
      }
      else if (value[i] == '%' && i + 2 < value.size())
      {
        const int hi = hexValue(value[i + 1]);
        const int lo = hexValue(value[i + 2]);
        if (hi >= 0 && lo >= 0)
        {
          out.push_back(static_cast<char>((hi << 4) | lo));
          i += 2;
        }
      }
      else
      {
        out.push_back(static_cast<char>(value[i]));
      }
    }
    return out;
  }

  std::string queryParam(const std::string &query, const std::string &key)
  {
    std::size_t start = 0;
    while (start < query.size())
    {
      const auto amp = query.find('&', start);
      const auto end = amp == std::string::npos ? query.size() : amp;
      const auto eq = query.find('=', start);
      const std::size_t nameEnd = eq == std::string::npos || eq > end ? end : eq;
      if (urlDecode(std::string_view(query).substr(start, nameEnd - start)) == key)
      {
        if (eq == std::string::npos || eq > end)
          return {};
        return urlDecode(std::string_view(query).substr(eq + 1, end - eq - 1));
      }
      if (amp == std::string::npos)
        break;
      start = amp + 1;
    }
    return {};
  }

  std::unordered_map<std::string, std::string> readDotEnv(const std::filesystem::path &path)
  {
    std::unordered_map<std::string, std::string> values;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec))
      return values;
    const auto size = std::filesystem::file_size(path, ec);
    if (!ec && size > maxDotEnvBytes)
      throw std::runtime_error(".env exceeds maximum supported size");

    std::ifstream in(path);
    std::string line;
    std::size_t lineCount = 0;
    while (std::getline(in, line))
    {
      ++lineCount;
      if (lineCount > maxDotEnvLines)
        throw std::runtime_error(".env has too many lines");
      if (line.size() > maxDotEnvLineBytes)
        throw std::runtime_error(".env line exceeds maximum supported size");
      line = trim(line);
      if (line.empty() || line.front() == '#')
        continue;
      const auto pos = line.find('=');
      if (pos == std::string::npos)
        continue;
      values[trim(line.substr(0, pos))] = trim(line.substr(pos + 1));
    }
    return values;
  }

  std::string envString(const std::unordered_map<std::string, std::string> &fileEnv,
                        const char *key,
                        const std::string &fallback)
  {
    if (const char *fromEnv = std::getenv(key); fromEnv)
      return fromEnv;
    auto it = fileEnv.find(key);
    return it == fileEnv.end() || it->second.empty() ? fallback : it->second;
  }

  int envInt(const std::unordered_map<std::string, std::string> &fileEnv,
             const char *key,
             int fallback)
  {
    try
    {
      return std::stoi(envString(fileEnv, key, std::to_string(fallback)));
    }
    catch (...)
    {
      return fallback;
    }
  }

  double envDouble(const std::unordered_map<std::string, std::string> &fileEnv,
                   const char *key,
                   double fallback)
  {
    try
    {
      return std::stod(envString(fileEnv, key, std::to_string(fallback)));
    }
    catch (...)
    {
      return fallback;
    }
  }

  bool envBool(const std::unordered_map<std::string, std::string> &fileEnv,
               const char *key,
               bool fallback)
  {
    std::string value = envString(fileEnv, key, fallback ? "true" : "false");
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c)
                   { return static_cast<char>(std::tolower(c)); });
    return value == "1" || value == "true" || value == "yes" || value == "on";
  }

  std::string mimeType(const std::filesystem::path &path)
  {
    const auto ext = path.extension().string();
    if (ext == ".html")
      return "text/html; charset=utf-8";
    if (ext == ".css")
      return "text/css; charset=utf-8";
    if (ext == ".js")
      return "application/javascript; charset=utf-8";
    if (ext == ".json")
      return "application/json; charset=utf-8";
    if (ext == ".txt")
      return "text/plain; charset=utf-8";
    if (ext == ".xml")
      return "application/xml; charset=utf-8";
    if (ext == ".png")
      return "image/png";
    if (ext == ".svg")
      return "image/svg+xml";
    if (ext == ".woff2")
      return "font/woff2";
    if (ext == ".webmanifest")
      return "application/manifest+json; charset=utf-8";
    return "application/octet-stream";
  }

  bool readFile(const std::filesystem::path &path, std::string &out)
  {
    std::ifstream in(path, std::ios::binary);
    if (!in)
      return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
  }

  bool pathInside(const std::filesystem::path &root, const std::filesystem::path &path)
  {
    std::error_code ec;
    const auto canonicalRoot = std::filesystem::weakly_canonical(root, ec);
    if (ec)
      return false;
    const auto canonicalPath = std::filesystem::weakly_canonical(path, ec);
    if (ec)
      return false;

    const auto mismatch = std::mismatch(canonicalRoot.begin(), canonicalRoot.end(), canonicalPath.begin(), canonicalPath.end());
    return mismatch.first == canonicalRoot.end();
  }

  // FNV-1a over names and contents of everything a page links to by version.
  std::string assetPrefix(const std::filesystem::path &publicRoot)
  {
    std::vector<std::filesystem::path> files{publicRoot / "styles.css"};
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator(publicRoot / "js", ec))
    {
      files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    std::uint64_t hash = 14695981039346656037ULL;
    for (const auto &file : files)
    {
      std::string content;
      readFile(file, content);
      for (const unsigned char byte : file.filename().string() + '\n' + content)
      {
        hash = (hash ^ byte) * 1099511628211ULL;
      }
    }
    std::ostringstream prefix;
    prefix << "/v/" << std::hex << std::setw(16) << std::setfill('0') << hash;
    return prefix.str();
  }

  bool safeTarget(std::string_view target)
  {
    return !target.empty() &&
           target.front() == '/' &&
           (target.size() == 1 || target[1] != '/') &&
           target.find("..") == std::string_view::npos &&
           target.find('\\') == std::string_view::npos &&
           target.find('%') == std::string_view::npos;
  }

  std::string pathOnly(std::string_view target)
  {
    const auto queryPos = target.find('?');
    if (queryPos == std::string_view::npos)
      return std::string(target);
    return std::string(target.substr(0, queryPos));
  }

  void recordHttpResponse(http::status status)
  {
    ++gHttpResponsesTotal;
    const auto code = static_cast<unsigned>(status);
    if (code < 200)
      ++gHttpResponses1xx;
    else if (code < 300)
      ++gHttpResponses2xx;
    else if (code < 400)
      ++gHttpResponses3xx;
    else if (code < 500)
      ++gHttpResponses4xx;
    else
      ++gHttpResponses5xx;
  }

  void appendMetric(std::ostringstream &out, const char *name, const char *help, const char *type, std::uint64_t value)
  {
    out << "# HELP " << name << ' ' << help << '\n';
    out << "# TYPE " << name << ' ' << type << '\n';
    out << name << ' ' << value << '\n';
  }

  std::string httpMetricsText()
  {
    std::ostringstream out;
    appendMetric(out, "vix_arena_http_responses_total", "Total HTTP responses returned by the embedded server.", "counter", gHttpResponsesTotal.load());
    appendMetric(out, "vix_arena_http_dynamic_requests_total", "Total dynamic HTTP endpoint requests subject to rate limiting.", "counter", gHttpDynamicRequestsTotal.load());
    appendMetric(out, "vix_arena_http_rate_limit_rejections_total", "Total dynamic HTTP requests rejected by rate limiting.", "counter", gHttpRateLimitRejectionsTotal.load());
    appendMetric(out, "vix_arena_http_responses_1xx_total", "Total 1xx HTTP responses.", "counter", gHttpResponses1xx.load());
    appendMetric(out, "vix_arena_http_responses_2xx_total", "Total 2xx HTTP responses.", "counter", gHttpResponses2xx.load());
    appendMetric(out, "vix_arena_http_responses_3xx_total", "Total 3xx HTTP responses.", "counter", gHttpResponses3xx.load());
    appendMetric(out, "vix_arena_http_responses_4xx_total", "Total 4xx HTTP responses.", "counter", gHttpResponses4xx.load());
    appendMetric(out, "vix_arena_http_responses_5xx_total", "Total 5xx HTTP responses.", "counter", gHttpResponses5xx.load());
    return out.str();
  }

  bool rateLimitedTarget(const std::string &target)
  {
    return target == "/health" ||
           target == "/ready" ||
           target == "/metrics" ||
           target.rfind("/api/", 0) == 0;
  }

  bool safeAuthorityForCsp(std::string_view value)
  {
    return !value.empty() && value.size() <= 253 &&
           std::all_of(value.begin(), value.end(), [](unsigned char c)
                       {
                         return std::isalnum(c) ||
                                c == '.' ||
                                c == '-' ||
                                c == ':' ||
                                c == '[' ||
                                c == ']'; });
  }

  template <class Body, class Allocator>
  std::string cspConnectSrc(const http::request<Body, http::basic_fields<Allocator>> &req)
  {
    const auto hostIt = req.find(http::field::host);
    if (hostIt == req.end())
    {
      return "'self'";
    }

    std::string host = trim(std::string(hostIt->value()));
    if (!safeAuthorityForCsp(host))
    {
      return "'self'";
    }

    return "'self' ws://" + host + " wss://" + host;
  }

  std::string firstForwardedAddress(std::string value)
  {
    if (const auto comma = value.find(','); comma != std::string::npos)
    {
      value.resize(comma);
    }
    value = trim(std::move(value));
    if (value.size() > 96)
    {
      value.resize(96);
    }

    beast::error_code ec;
    const auto address = asio::ip::make_address(value, ec);
    return ec ? std::string{} : address.to_string();
  }

  template <class Body, class Allocator>
  std::string forwardedClientAddress(const http::request<Body, http::basic_fields<Allocator>> &req, bool trustForwardedHeaders)
  {
    if (!trustForwardedHeaders)
    {
      return {};
    }
    if (const auto it = req.find("X-Real-IP"); it != req.end())
    {
      if (std::string value = firstForwardedAddress(std::string(it->value())); !value.empty())
        return value;
    }
    if (const auto it = req.find("CF-Connecting-IP"); it != req.end())
    {
      if (std::string value = firstForwardedAddress(std::string(it->value())); !value.empty())
        return value;
    }
    if (const auto it = req.find("X-Forwarded-For"); it != req.end())
    {
      if (std::string value = firstForwardedAddress(std::string(it->value())); !value.empty())
        return value;
    }
    return {};
  }

  template <class Body, class Allocator>
  http::response<http::string_body> makeResponse(
      const http::request<Body, http::basic_fields<Allocator>> &req,
      http::status status,
      std::string body,
      std::string contentType)
  {
    recordHttpResponse(status);
    http::response<http::string_body> res{status, req.version()};
    res.set(http::field::server, "VixArena");
    res.set(http::field::content_type, contentType);
    res.set(http::field::cache_control, "no-store");
    res.set("X-Content-Type-Options", "nosniff");
    res.set(http::field::x_frame_options, "DENY");
    res.set("Referrer-Policy", "no-referrer");
    res.set("Permissions-Policy", "camera=(), microphone=(), geolocation=(), payment=(), usb=(), fullscreen=(self)");
    const std::string contentSecurityPolicy =
        "default-src 'self'; "
        "connect-src " +
        cspConnectSrc(req) +
        "; script-src 'self'; "
        "style-src 'self'; "
        "img-src 'self' data:; "
        "worker-src 'self'; "
        "manifest-src 'self'; "
        "object-src 'none'; "
        "base-uri 'none'; "
        "form-action 'none'; "
        "frame-ancestors 'none'";
    res.set("Content-Security-Policy", contentSecurityPolicy);
    res.set("Cross-Origin-Opener-Policy", "same-origin");
    res.set("Cross-Origin-Resource-Policy", "same-origin");
    res.keep_alive(req.keep_alive());
    res.body() = std::move(body);
    res.prepare_payload();
    return res;
  }

  template <class Body, class Allocator>
  bool originAllowed(const http::request<Body, http::basic_fields<Allocator>> &req, const AppConfig &config)
  {
    const auto originIt = req.find(http::field::origin);
    if (originIt == req.end())
      return config.allowMissingOrigin;

    const std::string origin = std::string(originIt->value());
    return config.allowedOrigins.contains(origin);
  }

  void logJson(std::string level, std::string event, nlohmann::json fields = nlohmann::json::object())
  {
    fields["level"] = std::move(level);
    fields["event"] = std::move(event);
    fields["timestamp"] = arena::isoTimestampUtc();
    std::cout << fields.dump() << std::endl;
  }

  class WebSocketSession : public std::enable_shared_from_this<WebSocketSession>
  {
  public:
    WebSocketSession(tcp::socket socket, arena::GameServer &game, bool enableCompression)
        : ws_(std::move(socket)),
          game_(game),
          client_(std::make_shared<arena::ClientConnection>())
    {
      if (enableCompression)
      {
        websocket::permessage_deflate pmd;
        pmd.server_enable = true;
        pmd.compLevel = 3;
        // Snapshots are about 1 KiB, so a 4 KiB window keeps the ratio while
        // cutting per-connection zlib state to a fraction of the default.
        pmd.server_max_window_bits = 12;
        pmd.client_max_window_bits = 12;
        pmd.memLevel = 4;
        ws_.set_option(pmd);
      }
      beast::error_code ec;
      const auto endpoint = ws_.next_layer().remote_endpoint(ec);
      if (!ec)
      {
        client_->remoteAddress = endpoint.address().to_string();
        trustForwardedHeaders_ = endpoint.address().is_loopback();
      }
    }

    ~WebSocketSession()
    {
      closeClient();
    }

    template <class Body, class Allocator>
    void run(http::request<Body, http::basic_fields<Allocator>> req)
    {
      if (std::string forwarded = forwardedClientAddress(req, trustForwardedHeaders_); !forwarded.empty())
      {
        client_->remoteAddress = std::move(forwarded);
      }
      ws_.set_option(websocket::stream_base::timeout::suggested(beast::role_type::server));
      ws_.read_message_max(arena::maxWsPayloadBytes);
      ws_.set_option(websocket::stream_base::decorator(
          [](websocket::response_type &res)
          { res.set(http::field::server, "VixArena"); }));

      auto self = shared_from_this();
      client_->send = [weak = weak_from_this()](const std::string &message)
      {
        if (auto s = weak.lock())
          s->send(message);
      };
      client_->close = [weak = weak_from_this()](const std::string &reason)
      {
        if (auto s = weak.lock())
          s->close(reason);
      };

      ws_.async_accept(req, [self](beast::error_code ec)
                       { self->onAccept(ec); });
    }

  private:
    void onAccept(beast::error_code ec)
    {
      if (ec)
        return;
      if (!game_.onOpen(client_))
      {
        close("connection limit");
        return;
      }
      read();
    }

    void read()
    {
      auto self = shared_from_this();
      ws_.async_read(buffer_, [self](beast::error_code ec, std::size_t)
                     { self->onRead(ec); });
    }

    void onRead(beast::error_code ec)
    {
      if (ec)
      {
        closeClient();
        return;
      }

      const std::string payload = beast::buffers_to_string(buffer_.data());
      buffer_.consume(buffer_.size());
      game_.onMessage(client_.get(), payload);
      read();
    }

    void send(const std::string &message)
    {
      auto self = shared_from_this();
      asio::post(ws_.get_executor(), [self, message]
                 {
                   if (self->closing_)
                     return;
                   if (self->outbox_.size() >= maxWsOutboxMessages ||
                       self->outboxBytes_ + message.size() > maxWsOutboxBytes)
                   {
                     self->startClose("slow consumer");
                     return;
                   }
                   const bool writing = !self->outbox_.empty();
                   self->outbox_.push_back(message);
                   self->outboxBytes_ += message.size();
                   if (!writing)
                     self->write();
                 });
    }

    void write()
    {
      auto self = shared_from_this();
      ws_.text(true);
      ws_.async_write(asio::buffer(outbox_.front()), [self](beast::error_code ec, std::size_t)
                      { self->onWrite(ec); });
    }

    void onWrite(beast::error_code ec)
    {
      if (ec)
      {
        closeClient();
        return;
      }
      outboxBytes_ -= std::min(outboxBytes_, outbox_.front().size());
      outbox_.pop_front();
      if (closing_)
      {
        sendCloseFrame();
        return;
      }
      if (!outbox_.empty())
        write();
    }

    void closeClient()
    {
      bool expected = true;
      if (client_->open.compare_exchange_strong(expected, false))
        game_.onClose(client_.get());
    }

    // Must run on the stream's executor. Defers the close frame while a
    // write is in flight; async_close may overlap only the pending read.
    void startClose(const std::string &reason)
    {
      closeClient();
      if (closing_)
        return;
      closing_ = true;
      closeReason_.reason = reason.size() > 120 ? reason.substr(0, 120) : reason;
      if (outbox_.empty())
        sendCloseFrame();
    }

    void sendCloseFrame()
    {
      auto self = shared_from_this();
      ws_.async_close(closeReason_, [self](beast::error_code) {});
    }

    void close(const std::string &reason)
    {
      auto self = shared_from_this();
      asio::post(ws_.get_executor(), [self, reason]
                 { self->startClose(reason); });
    }

    websocket::stream<tcp::socket> ws_;
    beast::flat_buffer buffer_;
    arena::GameServer &game_;
    std::shared_ptr<arena::ClientConnection> client_;
    std::deque<std::string> outbox_;
    std::size_t outboxBytes_{0};
    bool trustForwardedHeaders_{false};
    bool closing_{false};
    websocket::close_reason closeReason_{websocket::close_code::policy_error};
  };

  class HttpSession : public std::enable_shared_from_this<HttpSession>
  {
  public:
    HttpSession(tcp::socket socket, arena::GameServer &game, std::filesystem::path root, const AppConfig &config)
        : stream_(std::move(socket)), game_(game), root_(std::move(root)), config_(config)
    {
    }

    void run()
    {
      read();
    }

  private:
    void read()
    {
      req_ = {};
      auto parser = std::make_shared<http::request_parser<http::string_body>>();
      parser->body_limit(maxHttpRequestBodyBytes);
      parser->header_limit(maxHttpRequestHeaderBytes);
      auto self = shared_from_this();
      stream_.expires_after(httpSessionTimeout);
      http::async_read(stream_, buffer_, *parser, [self, parser](beast::error_code ec, std::size_t)
                       {
                         if (!ec)
                         {
                           self->req_ = parser->release();
                         }
                         self->onRead(ec);
                       });
    }

    void onRead(beast::error_code ec)
    {
      if (ec == http::error::end_of_stream)
        return close();
      if (ec)
        return;

      const auto requestTarget = req_.target();
      const std::string targetPath = pathOnly(std::string_view(requestTarget.data(), requestTarget.size()));
      if (websocket::is_upgrade(req_) && targetPath == "/ws")
      {
        if (!originAllowed(req_, config_))
        {
          const std::string body = "forbidden websocket origin";
          http::response<http::string_body> res = makeResponse(req_, http::status::forbidden, body, "text/plain; charset=utf-8");
          res.keep_alive(false);
          writeResponse(std::move(res));
          return;
        }
        stream_.expires_never();
        std::make_shared<WebSocketSession>(stream_.release_socket(), game_, config_.wsCompression)->run(std::move(req_));
        return;
      }

      handleRequest();
    }

    void handleRequest()
    {
      http::response<http::string_body> res;
      const auto requestTarget = req_.target();
      std::string target(requestTarget.data(), requestTarget.size());
      std::string query;
      if (target.size() > 2048)
      {
        writeResponse(makeResponse(req_, http::status::uri_too_long, "uri too long", "text/plain; charset=utf-8"));
        return;
      }
      if (const auto queryPos = target.find('?'); queryPos != std::string::npos)
      {
        query = target.substr(queryPos + 1);
        target.resize(queryPos);
      }
      const std::string rawRoomFilter = queryParam(query, "room");
      const std::string roomFilter = rawRoomFilter.empty() ? "" : arena::sanitizeRoomCode(rawRoomFilter);

      if (rateLimitedTarget(target))
      {
        ++gHttpDynamicRequestsTotal;
        beast::error_code endpointEc;
        const auto endpoint = stream_.socket().remote_endpoint(endpointEc);
        const bool trustForwardedHeaders = !endpointEc && endpoint.address().is_loopback();
        std::string clientAddress = forwardedClientAddress(req_, trustForwardedHeaders);
        if (clientAddress.empty() && !endpointEc)
        {
          clientAddress = endpoint.address().to_string();
        }
        if (!gHttpRateLimiter.allow(arena::clientAddressKey(clientAddress)))
        {
          ++gHttpRateLimitRejectionsTotal;
          res = makeResponse(req_, http::status::too_many_requests, "rate limit", "text/plain; charset=utf-8");
          res.set(http::field::retry_after, "1");
          writeResponse(std::move(res));
          return;
        }
      }

      if (req_.method() != http::verb::get && req_.method() != http::verb::head)
      {
        res = makeResponse(req_, http::status::method_not_allowed, "method not allowed", "text/plain; charset=utf-8");
      }
      else if (target == "/health")
      {
        res = makeResponse(req_, http::status::ok, game_.healthJson().dump(), "application/json; charset=utf-8");
      }
      else if (target == "/ready")
      {
        const nlohmann::json ready = game_.readyJson();
        res = makeResponse(req_, ready.value("ready", false) ? http::status::ok : http::status::service_unavailable, ready.dump(), "application/json; charset=utf-8");
      }
      else if (target == "/api/state")
      {
        res = makeResponse(req_, http::status::ok, game_.stateJson(roomFilter).dump(), "application/json; charset=utf-8");
      }
      else if (target == "/api/stats")
      {
        res = makeResponse(req_, http::status::ok, game_.statsJson(roomFilter).dump(), "application/json; charset=utf-8");
      }
      else if (target == "/api/rooms")
      {
        res = makeResponse(req_, http::status::ok, game_.roomsJson().dump(), "application/json; charset=utf-8");
      }
      else if (target == "/api/leaderboard")
      {
        const std::string period = queryParam(query, "period");
        const int days = period == "day" ? 1 : period == "week" ? 7 : 0;
        if (days == 0 && !period.empty() && period != "all")
        {
          res = makeResponse(req_, http::status::bad_request, R"({"error":"period must be day, week or all"})", "application/json; charset=utf-8");
        }
        else
        {
          res = makeResponse(req_, http::status::ok, game_.leaderboardJson(roomFilter, days).dump(), "application/json; charset=utf-8");
        }
      }
      else if (target == "/api/daily")
      {
        res = makeResponse(req_, http::status::ok, game_.dailyJson(queryParam(query, "score")).dump(), "application/json; charset=utf-8");
      }
      else if (target == "/api/challenge")
      {
        const auto challenge = game_.challengeJson(queryParam(query, "id"));
        res = makeResponse(req_, challenge ? http::status::ok : http::status::not_found, challenge ? challenge->dump() : R"({"error":"challenge not found"})", "application/json; charset=utf-8");
      }
      else if (target == "/api/matches")
      {
        res = makeResponse(req_, http::status::ok, game_.matchesJson(roomFilter).dump(), "application/json; charset=utf-8");
      }
      else if (target == "/metrics")
      {
        std::string metrics = game_.metricsText();
        metrics += httpMetricsText();
        res = makeResponse(req_, http::status::ok, std::move(metrics), "text/plain; version=0.0.4; charset=utf-8");
      }
      else
      {
        serveFile(target, res);
      }

      writeResponse(std::move(res));
    }

    void writeResponse(http::response<http::string_body> res)
    {
      auto self = shared_from_this();
      stream_.expires_after(httpSessionTimeout);
      if (req_.method() == http::verb::head)
      {
        auto sp = std::make_shared<http::response<http::empty_body>>();
        sp->base() = res.base();
        sp->content_length(res.body().size());
        http::async_write(stream_, *sp, [self, sp](beast::error_code ec, std::size_t)
                          { self->onWrite(ec, sp->need_eof()); });
        return;
      }
      auto sp = std::make_shared<http::response<http::string_body>>(std::move(res));
      http::async_write(stream_, *sp, [self, sp](beast::error_code ec, std::size_t)
                        { self->onWrite(ec, sp->need_eof()); });
    }

    // Proxies that recompress a response weaken its validator to W/"...", and
    // clients may send several; compare weakly as RFC 9110 requires here.
    static bool etagMatches(std::string_view header, const std::string &etag)
    {
      return header == "*" || header.find(etag) != std::string_view::npos;
    }

    // Maps "/v/VERSION/js/main.js" to "/js/main.js". Returns whether VERSION is
    // the current one; other versions get the current file without long caching.
    static bool stripAssetPrefix(std::string &target)
    {
      const auto rest = target.starts_with("/v/") ? target.find('/', 3) : std::string::npos;
      if (rest == std::string::npos || (target.compare(rest, 4, "/js/") != 0 && target.compare(rest, std::string::npos, "/styles.css") != 0))
      {
        return false;
      }
      const bool current = target.compare(0, rest, gAssetPrefix) == 0;
      target.erase(0, rest);
      return current;
    }

    static void linkVersionedAssets(std::string &html)
    {
      for (const std::string_view link : {"\"/js/", "\"/styles.css\""})
      {
        for (auto at = html.find(link); at != std::string::npos; at = html.find(link, at + gAssetPrefix.size() + link.size()))
        {
          html.insert(at + 1, gAssetPrefix);
        }
      }
    }

    static std::string staticFileEtag(const std::filesystem::path &path, std::uintmax_t size, std::string_view version)
    {
      std::error_code ec;
      const auto mtime = std::filesystem::last_write_time(path, ec);
      if (ec)
      {
        return {};
      }
      const auto stamp = static_cast<std::uint64_t>(mtime.time_since_epoch().count());
      std::ostringstream tag;
      tag << "\"" << std::hex << stamp << "-" << size << version << "\"";
      return tag.str();
    }

    void serveFile(std::string target, http::response<http::string_body> &res)
    {
      const bool immutable = stripAssetPrefix(target);
      if (!safeTarget(target))
      {
        res = makeResponse(req_, http::status::bad_request, "bad request", "text/plain; charset=utf-8");
        return;
      }

      const std::filesystem::path publicRoot = root_ / "public";
      std::filesystem::path path = publicRoot;
      if (target == "/")
      {
        path /= "index.html";
      }
      else if (target == "/docs")
      {
        path /= "docs.html";
      }
      else if (target == "/stats")
      {
        path /= "stats.html";
      }
      else if (target == "/ro")
      {
        path /= "ro.html";
      }
      else
      {
        const std::filesystem::path relative = std::filesystem::path(target.substr(1)).lexically_normal();
        if (relative.empty() || relative.is_absolute())
        {
          res = makeResponse(req_, http::status::bad_request, "bad request", "text/plain; charset=utf-8");
          return;
        }
        path /= relative;
      }

      std::error_code ec;
      if (!std::filesystem::exists(path, ec))
      {
        const auto accept = req_.find(http::field::accept);
        std::string page;
        if (accept != req_.end() && accept->value().find("text/html") != std::string_view::npos && readFile(publicRoot / "404.html", page))
        {
          linkVersionedAssets(page);
          res = makeResponse(req_, http::status::not_found, std::move(page), "text/html; charset=utf-8");
          return;
        }
        res = makeResponse(req_, http::status::not_found, "not found", "text/plain; charset=utf-8");
        return;
      }
      if (!pathInside(publicRoot, path))
      {
        res = makeResponse(req_, http::status::bad_request, "bad request", "text/plain; charset=utf-8");
        return;
      }
      const auto size = std::filesystem::file_size(path, ec);
      if (ec)
      {
        res = makeResponse(req_, http::status::not_found, "not found", "text/plain; charset=utf-8");
        return;
      }
      if (size > maxStaticFileBytes)
      {
        res = makeResponse(req_, http::status::payload_too_large, "payload too large", "text/plain; charset=utf-8");
        return;
      }

      // Pages always revalidate and link to scripts and styles by content
      // version, so these can be cached for good and a deploy never mixes two
      // releases. The offline page must work with the plain, precached address.
      const auto extension = path.extension();
      const bool media = extension == ".woff2" || extension == ".png" || extension == ".svg";
      const bool page = extension == ".html" && path.filename() != "offline.html";
      const std::string cacheControl = immutable ? "public, max-age=31536000, immutable" : media ? "public, max-age=86400" : "no-cache";
      const std::string etag = staticFileEtag(path, size, page ? gAssetPrefix : "");
      if (!etag.empty())
      {
        if (const auto match = req_.find(http::field::if_none_match); match != req_.end() && etagMatches(match->value(), etag))
        {
          res = makeResponse(req_, http::status::not_modified, "", mimeType(path));
          res.set(http::field::etag, etag);
          res.set(http::field::cache_control, cacheControl);
          return;
        }
      }

      std::string body;
      if (!readFile(path, body))
      {
        res = makeResponse(req_, http::status::not_found, "not found", "text/plain; charset=utf-8");
        return;
      }
      if (page)
      {
        linkVersionedAssets(body);
      }

      res = makeResponse(req_, http::status::ok, std::move(body), mimeType(path));
      if (!etag.empty())
      {
        res.set(http::field::etag, etag);
      }
      res.set(http::field::cache_control, cacheControl);
    }

    void onWrite(beast::error_code ec, bool closeAfter)
    {
      if (ec)
        return;
      if (closeAfter)
        return close();
      read();
    }

    void close()
    {
      beast::error_code ec;
      stream_.socket().shutdown(tcp::socket::shutdown_send, ec);
    }

    beast::tcp_stream stream_;
    beast::flat_buffer buffer_;
    arena::GameServer &game_;
    std::filesystem::path root_;
    const AppConfig &config_;
    http::request<http::string_body> req_;
  };

  class Listener : public std::enable_shared_from_this<Listener>
  {
  public:
    Listener(asio::io_context &ioc, tcp::endpoint endpoint, arena::GameServer &game, std::filesystem::path root, const AppConfig &config)
        : ioc_(ioc), acceptor_(ioc), game_(game), root_(std::move(root)), config_(config)
    {
      beast::error_code ec;
      acceptor_.open(endpoint.protocol(), ec);
      if (ec)
        throw beast::system_error(ec);
      acceptor_.set_option(asio::socket_base::reuse_address(true), ec);
      if (ec)
        throw beast::system_error(ec);
      acceptor_.bind(endpoint, ec);
      if (ec)
        throw beast::system_error(ec);
      acceptor_.listen(asio::socket_base::max_listen_connections, ec);
      if (ec)
        throw beast::system_error(ec);
    }

    void run()
    {
      accept();
    }

  private:
    void accept()
    {
      auto self = shared_from_this();
      acceptor_.async_accept(asio::make_strand(ioc_), [self](beast::error_code ec, tcp::socket socket)
                             { self->onAccept(ec, std::move(socket)); });
    }

    void onAccept(beast::error_code ec, tcp::socket socket)
    {
      if (!ec)
        std::make_shared<HttpSession>(std::move(socket), game_, root_, config_)->run();
      accept();
    }

    asio::io_context &ioc_;
    tcp::acceptor acceptor_;
    arena::GameServer &game_;
    std::filesystem::path root_;
    const AppConfig &config_;
  };
}

// One failing handler must not take the whole service down with it.
void runNetworkThread(asio::io_context &ioc)
{
  while (true)
  {
    try
    {
      ioc.run();
      return;
    }
    catch (const std::exception &e)
    {
      logJson("error", "network_handler_failed", {{"error", e.what()}});
    }
  }
}

int runServer(bool migrateOnly)
{
  const std::filesystem::path root = std::filesystem::current_path();
  gAssetPrefix = assetPrefix(root / "public");
  const auto fileEnv = readDotEnv(root / ".env");
  const std::string appHost = envString(fileEnv, "APP_HOST", "127.0.0.1");
  const int appPort = envInt(fileEnv, "APP_PORT", 18080);
  const std::string publicUrl = envString(fileEnv, "PUBLIC_URL", "");
  const std::string databaseUrl = envString(fileEnv, "DATABASE_URL", "");
  const std::filesystem::path dataDir = envString(fileEnv, "DATA_DIR", (root / "data").string());
  if (migrateOnly)
  {
    if (databaseUrl.empty())
    {
      throw std::runtime_error("DATABASE_URL is required for --migrate-only");
    }
    arena::PersistenceStore persistence(databaseUrl, root / "migrations", 50, true);
    const arena::PersistenceStatus status = persistence.status();
    if (!status.enabled)
    {
      throw std::runtime_error("database migration failed; see preceding persistence error");
    }
    logJson("info", "database_migration_complete", {{"schemaVersion", status.schemaVersion}});
    return 0;
  }
  arena::GameServer::Limits gameLimits;
  gameLimits.maxConnections = static_cast<std::size_t>(std::clamp(envInt(fileEnv, "MAX_CONNECTIONS", 2048), 1, 65536));
  gameLimits.maxPlayersPerRoom = static_cast<std::size_t>(std::max(1, envInt(fileEnv, "MAX_PLAYERS_PER_ROOM", static_cast<int>(gameLimits.maxPlayersPerRoom))));
  gameLimits.maxActiveRooms = static_cast<std::size_t>(std::max(1, envInt(fileEnv, "MAX_ACTIVE_ROOMS", static_cast<int>(gameLimits.maxActiveRooms))));
  gameLimits.maxConnectionsPerIp = static_cast<std::size_t>(std::max(1, envInt(fileEnv, "MAX_CONNECTIONS_PER_IP", static_cast<int>(gameLimits.maxConnectionsPerIp))));
  gameLimits.maxRoomsPerIp = static_cast<std::size_t>(std::max(1, envInt(fileEnv, "MAX_ROOMS_PER_IP", static_cast<int>(gameLimits.maxRoomsPerIp))));
  gameLimits.unjoinedTimeoutSeconds = std::max(5, envInt(fileEnv, "UNJOINED_TIMEOUT_SECONDS", gameLimits.unjoinedTimeoutSeconds));
  gameLimits.roundSeconds = std::clamp(envInt(fileEnv, "ROUND_SECONDS", gameLimits.roundSeconds), 5, 3600);
  gameLimits.intermissionSeconds = std::clamp(envInt(fileEnv, "INTERMISSION_SECONDS", gameLimits.intermissionSeconds), 2, 120);
  gameLimits.weeklyEvent = envString(fileEnv, "WEEKLY_EVENT", "auto");
  if (gameLimits.weeklyEvent != "auto" && gameLimits.weeklyEvent != "off" && !arena::eventFromId(gameLimits.weeklyEvent))
  {
    throw std::runtime_error("WEEKLY_EVENT must be auto, off, ice, gold or turbo");
  }
  gameLimits.stalePlayerSeconds = std::max(1, envInt(fileEnv, "STALE_PLAYER_SECONDS", gameLimits.stalePlayerSeconds));
  gameLimits.resumeGraceSeconds = std::max(0, envInt(fileEnv, "RESUME_GRACE_SECONDS", gameLimits.resumeGraceSeconds));
  gameLimits.wsMessageBurst = std::max(1.0, envDouble(fileEnv, "WS_MESSAGE_BURST", gameLimits.wsMessageBurst));
  gameLimits.wsMessageRefillPerSecond = std::max(0.1, envDouble(fileEnv, "WS_MESSAGE_REFILL_PER_SECOND", gameLimits.wsMessageRefillPerSecond));
  gameLimits.maxInvalidMessagesPerConnection = static_cast<std::uint32_t>(std::max(1, envInt(fileEnv, "MAX_INVALID_MESSAGES_PER_CONNECTION", static_cast<int>(gameLimits.maxInvalidMessagesPerConnection))));
  gameLimits.benchmarkSourceIps = parseCsvList(envString(fileEnv, "BENCHMARK_SOURCE_IPS", ""));
  for (std::string &ip : gameLimits.benchmarkSourceIps)
    ip = arena::clientAddressKey(ip);
  gameLimits.benchmarkMaxPlayersPerRoom = static_cast<std::size_t>(std::max(1, envInt(fileEnv, "BENCHMARK_MAX_PLAYERS_PER_ROOM", static_cast<int>(gameLimits.benchmarkMaxPlayersPerRoom))));
  gameLimits.benchmarkMaxConnectionsPerIp = static_cast<std::size_t>(std::max(1, envInt(fileEnv, "BENCHMARK_MAX_CONNECTIONS_PER_IP", static_cast<int>(gameLimits.benchmarkMaxConnectionsPerIp))));
  gameLimits.benchmarkWsMessageBurst = std::max(gameLimits.wsMessageBurst, envDouble(fileEnv, "BENCHMARK_WS_MESSAGE_BURST", gameLimits.benchmarkWsMessageBurst));
  gameLimits.benchmarkWsMessageRefillPerSecond = std::max(gameLimits.wsMessageRefillPerSecond, envDouble(fileEnv, "BENCHMARK_WS_MESSAGE_REFILL_PER_SECOND", gameLimits.benchmarkWsMessageRefillPerSecond));
  gameLimits.runDatabaseMigrations = envBool(fileEnv, "RUN_DATABASE_MIGRATIONS", true);
  const double httpRateBurst = std::max(1.0, envDouble(fileEnv, "HTTP_RATE_LIMIT_BURST", httpRateLimitBurst));
  const double httpRateRefillPerSecond = std::max(0.1, envDouble(fileEnv, "HTTP_RATE_LIMIT_REFILL_PER_SECOND", httpRateLimitRefillPerSecond));
  const double benchmarkHttpRateBurst = std::max(httpRateBurst, envDouble(fileEnv, "BENCHMARK_HTTP_RATE_LIMIT_BURST", 5000.0));
  const double benchmarkHttpRateRefillPerSecond = std::max(httpRateRefillPerSecond, envDouble(fileEnv, "BENCHMARK_HTTP_RATE_LIMIT_REFILL_PER_SECOND", 1000.0));
  gHttpRateLimiter.configure(httpRateBurst, httpRateRefillPerSecond, gameLimits.benchmarkSourceIps, benchmarkHttpRateBurst, benchmarkHttpRateRefillPerSecond);
  AppConfig config;
  config.allowMissingOrigin = envBool(fileEnv, "ALLOW_MISSING_ORIGIN", false);
  config.wsCompression = envBool(fileEnv, "WS_COMPRESSION", true);
  config.allowedOrigins = parseOriginList(envString(fileEnv, "ALLOWED_ORIGINS", ""));
  if (const std::string publicOrigin = originFromUrl(publicUrl); !publicOrigin.empty())
    config.allowedOrigins.insert(publicOrigin);
  config.allowedOrigins.insert("http://127.0.0.1:" + std::to_string(appPort));
  config.allowedOrigins.insert("http://localhost:" + std::to_string(appPort));

  arena::GameServer game(dataDir, databaseUrl, root / "migrations", gameLimits);
  game.start();

  asio::io_context ioc{static_cast<int>(std::max(2u, std::thread::hardware_concurrency()))};
  const auto address = asio::ip::make_address(appHost);
  std::make_shared<Listener>(ioc, tcp::endpoint{address, static_cast<unsigned short>(appPort)}, game, root, config)->run();

  asio::signal_set signals(ioc, SIGINT, SIGTERM);
  signals.async_wait([&](const beast::error_code &ec, int signal)
                     {
                       if (!ec)
                       {
                         logJson("info", "shutdown_requested", {{"signal", signal}});
                         game.stop();
                         ioc.stop();
                       }
                     });

  logJson("info", "server_started", {
                                       {"host", appHost},
                                       {"port", appPort},
                                       {"websocketPath", "/ws"},
                                       {"publicUrl", publicUrl},
                                       {"dataDir", dataDir.string()},
                                       {"postgresConfigured", !databaseUrl.empty()},
                                       {"databaseMigrationsOnStart", gameLimits.runDatabaseMigrations},
                                       {"allowedOrigins", config.allowedOrigins},
                                       {"allowMissingOrigin", config.allowMissingOrigin},
                                       {"wsCompression", config.wsCompression},
                                       {"maxPlayersPerRoom", gameLimits.maxPlayersPerRoom},
                                       {"maxActiveRooms", gameLimits.maxActiveRooms},
                                       {"maxConnectionsPerIp", gameLimits.maxConnectionsPerIp},
                                       {"wsMessageBurst", gameLimits.wsMessageBurst},
                                       {"wsMessageRefillPerSecond", gameLimits.wsMessageRefillPerSecond},
                                       {"benchmarkSourceIps", gameLimits.benchmarkSourceIps.size()},
                                       {"benchmarkMaxPlayersPerRoom", gameLimits.benchmarkMaxPlayersPerRoom},
                                       {"benchmarkMaxConnectionsPerIp", gameLimits.benchmarkMaxConnectionsPerIp},
                                       {"benchmarkWsMessageBurst", gameLimits.benchmarkWsMessageBurst},
                                       {"benchmarkWsMessageRefillPerSecond", gameLimits.benchmarkWsMessageRefillPerSecond},
                                       {"httpRateLimitBurst", httpRateBurst},
                                       {"httpRateLimitRefillPerSecond", httpRateRefillPerSecond},
                                       {"benchmarkHttpRateLimitBurst", benchmarkHttpRateBurst},
                                       {"benchmarkHttpRateLimitRefillPerSecond", benchmarkHttpRateRefillPerSecond},
                                   });

  std::vector<std::thread> threads;
  const unsigned count = std::max(1u, std::thread::hardware_concurrency());
  threads.reserve(count);
  for (unsigned i = 0; i < count; ++i)
    threads.emplace_back([&ioc] { runNetworkThread(ioc); });
  for (auto &thread : threads)
    thread.join();

  game.stop();
  logJson("info", "server_stopped");
  return 0;
}

int main(int argc, char **argv)
{
  try
  {
    bool migrateOnly = false;
    if (argc == 2 && std::string_view(argv[1]) == "--migrate-only")
    {
      migrateOnly = true;
    }
    else if (argc != 1)
    {
      std::cerr << "usage: vix-arena [--migrate-only]\n";
      return 2;
    }
    // libpq has no connect timeout by default; an explicit setting still wins.
    setenv("PGCONNECT_TIMEOUT", "5", 0);
    return runServer(migrateOnly);
  }
  catch (const std::exception &e)
  {
    std::cerr << nlohmann::json({{"level", "fatal"}, {"event", "startup_failed"}, {"timestamp", arena::isoTimestampUtc()}, {"error", e.what()}}).dump() << '\n';
    return 1;
  }
}
