// espapi - small HTTPS JSON config server for OpenWrt (ESP32 config API)
//
// C++17, OpenSSL 1.1/3.x, POSIX. Single static binary.
// Listens on 0.0.0.0/[::]:8443 (TLS only), one request per connection.
//
// Auth: per-device tokens in /etc/espapi/tokens, format "name:role:token"
//       role: ro (GET) or rw (GET+PUT)
// Header: X-Api-Key: <token>   or   Authorization: Bearer <token>
//
// API:
//   GET  /api/v1/config        -> config JSON (+ETag)
//   PUT  /api/v1/config        -> replace config (application/json, rw only)
//   GET  /api/v1/health        -> status
//   GET  /api/v1/whoami        -> token name/role
//   GET  /api/v1/water/state   -> water station telemetry (cached)
//   GET  /api/v1/water/history -> water station history (1h/24h/7d)
//   POST /api/v1/water/command -> pump/watering/pressure commands
//   GET  /                     -> web UI (static)
//   GET  /espapi-ca.crt        -> CA certificate for clients

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <fcntl.h>
#include <signal.h>
#include <syslog.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <ctime>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

constexpr int         kPort        = 8443;
constexpr size_t      kMaxHeader   = 8192;
constexpr size_t      kMaxBody     = 16384;
constexpr int         kMaxConns    = 32;
constexpr int         kMaxConnsPerIp = 8;
constexpr int         kHandshakeS  = 5;
constexpr int         kAuthFails   = 10;
constexpr int         kAuthWindow  = 900;   // seconds
constexpr int         kBlockTime   = 900;   // seconds
constexpr int         kSessionTtl  = 12 * 3600;
constexpr int         kSessionIdle = 2 * 3600;
constexpr size_t      kMaxSessions = 64;
constexpr const char* kDataDir     = "/etc/espapi/data";
constexpr const char* kConfigPath  = "/etc/espapi/data/config.json";
constexpr const char* kTokensPath  = "/etc/espapi/data/tokens";
constexpr const char* kSeenPath    = "/etc/espapi/data/last_seen";
constexpr const char* kRelaysPath  = "/etc/espapi/data/relays";
constexpr const char* kSettingsPath = "/etc/espapi/data/settings";
constexpr const char* kWwwRoot     = "/etc/espapi/www";
constexpr const char* kCertPath    = "/etc/espapi/tls/cert.pem";
constexpr const char* kKeyPath     = "/etc/espapi/tls/key.pem";
// отдельный порт с сертификатом Let's Encrypt (для браузеров по домену);
// 8443 остаётся с локальным CA — его использует ESP32
constexpr int         kLePort      = 8444;
constexpr const char* kLeCertPath  = "/etc/espapi/tls/le-cert.pem";
constexpr const char* kLeKeyPath   = "/etc/espapi/tls/le-key.pem";

std::atomic<bool> g_stop{false};
std::atomic<int>  g_active{0};
SSL_CTX*          g_ctx = nullptr;
SSL_CTX*          g_ctx_le = nullptr;

// ограничение одновременных соединений с одного адреса (защита от DoS)
std::mutex g_ipconn_mtx;
std::unordered_map<std::string, int> g_ipconn;

struct IpConnGuard {
    std::string ip;
    bool ok = false;
    explicit IpConnGuard(const std::string& value) : ip(value) {
        std::lock_guard<std::mutex> lk(g_ipconn_mtx);
        int& n = g_ipconn[ip];
        if (n < kMaxConnsPerIp) {
            ++n;
            ok = true;
        }
    }
    ~IpConnGuard() {
        if (!ok) return;
        std::lock_guard<std::mutex> lk(g_ipconn_mtx);
        auto it = g_ipconn.find(ip);
        if (it != g_ipconn.end() && --it->second <= 0) g_ipconn.erase(it);
    }
    IpConnGuard(const IpConnGuard&) = delete;
    IpConnGuard& operator=(const IpConnGuard&) = delete;
};

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------
std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) ++a;
    while (b > a && std::isspace((unsigned char)s[b - 1])) --b;
    return s.substr(a, b - a);
}

bool read_file(const std::string& path, std::string& out, size_t limit = 1u << 20) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    char buf[4096];
    size_t total = 0;
    while (f) {
        f.read(buf, sizeof(buf));
        std::streamsize n = f.gcount();
        if (n <= 0) break;
        total += (size_t)n;
        if (total > limit) return false;
        ss.write(buf, n);
    }
    out = ss.str();
    return true;
}

bool sha256_hex(const std::string& data, std::string& out) {
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) return false;
    bool ok = EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) == 1 &&
              EVP_DigestUpdate(ctx, data.data(), data.size()) == 1 &&
              EVP_DigestFinal_ex(ctx, md, &len) == 1;
    EVP_MD_CTX_free(ctx);
    if (!ok) return false;
    static const char* hx = "0123456789abcdef";
    out.clear();
    for (unsigned int i = 0; i < len; ++i) {
        out.push_back(hx[md[i] >> 4]);
        out.push_back(hx[md[i] & 15]);
    }
    return true;
}

std::atomic<unsigned> g_tmp_seq{0};

bool atomic_write(const std::string& path, const std::string& data, mode_t mode, bool backup) {
    if (backup) {
        std::string old;
        if (read_file(path, old)) {
            std::string bak = path + ".bak";
            int bfd = ::open((bak + ".tmp").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (bfd >= 0) {
                size_t off = 0;
                while (off < old.size()) {
                    ssize_t w = ::write(bfd, old.data() + off, old.size() - off);
                    if (w <= 0) break;
                    off += (size_t)w;
                }
                ::fsync(bfd);
                ::close(bfd);
                ::rename((bak + ".tmp").c_str(), bak.c_str());
            }
        }
    }
    std::string tmp = path + ".tmp." + std::to_string((long)getpid()) + "." +
                      std::to_string(g_tmp_seq.fetch_add(1));
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL, mode);
    if (fd < 0) return false;
    size_t off = 0;
    while (off < data.size()) {
        ssize_t w = ::write(fd, data.data() + off, data.size() - off);
        if (w <= 0) {
            ::close(fd);
            ::unlink(tmp.c_str());
            return false;
        }
        off += (size_t)w;
    }
    if (::fsync(fd) != 0) {
        ::close(fd);
        ::unlink(tmp.c_str());
        return false;
    }
    ::close(fd);
    ::chmod(tmp.c_str(), mode);
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

std::string json_escape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    std::snprintf(b, sizeof(b), "\\u%04x", c);
                    o += b;
                } else {
                    o += (char)c;
                }
        }
    }
    return o;
}

bool ct_equal(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char d = 0;
    for (size_t i = 0; i < a.size(); ++i) d |= (unsigned char)(a[i] ^ b[i]);
    return d == 0;
}

// ---------------------------------------------------------------------------
// minimal strict JSON validator (root must be an object)
// ---------------------------------------------------------------------------
class JsonCheck {
public:
    explicit JsonCheck(const std::string& s) : s_(s) {}
    bool object_root() {
        skip();
        if (pos_ >= s_.size() || s_[pos_] != '{') return false;
        if (!value(0)) return false;
        skip();
        return pos_ == s_.size();
    }
private:
    const std::string& s_;
    size_t pos_ = 0;

    void skip() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' ||
                                    s_[pos_] == '\r' || s_[pos_] == '\n'))
            ++pos_;
    }
    bool lit(const char* w) {
        size_t n = std::strlen(w);
        if (s_.compare(pos_, n, w) != 0) return false;
        pos_ += n;
        return true;
    }
    bool string() {
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        while (pos_ < s_.size()) {
            unsigned char c = (unsigned char)s_[pos_++];
            if (c == '"') return true;
            if (c < 0x20) return false;
            if (c == '\\') {
                if (pos_ >= s_.size()) return false;
                char e = s_[pos_++];
                if (e == 'u') {
                    if (pos_ + 4 > s_.size()) return false;
                    for (int i = 0; i < 4; ++i)
                        if (!std::isxdigit((unsigned char)s_[pos_ + i])) return false;
                    pos_ += 4;
                } else if (!std::strchr("\"\\/bfnrt", e)) {
                    return false;
                }
            }
        }
        return false;
    }
    bool number() {
        size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) return false;
        if (s_[pos_] == '0') {
            ++pos_;
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < s_.size() && std::isdigit((unsigned char)s_[pos_])) ++pos_;
        } else {
            return false;
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            if (pos_ >= s_.size() || !std::isdigit((unsigned char)s_[pos_])) return false;
            while (pos_ < s_.size() && std::isdigit((unsigned char)s_[pos_])) ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || !std::isdigit((unsigned char)s_[pos_])) return false;
            while (pos_ < s_.size() && std::isdigit((unsigned char)s_[pos_])) ++pos_;
        }
        return pos_ > start;
    }
    bool value(int depth) {
        if (depth > 32) return false;
        skip();
        if (pos_ >= s_.size()) return false;
        char c = s_[pos_];
        if (c == '{') {
            ++pos_;
            skip();
            if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
            for (;;) {
                skip();
                if (!string()) return false;
                skip();
                if (pos_ >= s_.size() || s_[pos_] != ':') return false;
                ++pos_;
                if (!value(depth + 1)) return false;
                skip();
                if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
                if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
                return false;
            }
        }
        if (c == '[') {
            ++pos_;
            skip();
            if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
            for (;;) {
                if (!value(depth + 1)) return false;
                skip();
                if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
                if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
                return false;
            }
        }
        if (c == '"') return string();
        if (c == 't') return lit("true");
        if (c == 'f') return lit("false");
        if (c == 'n') return lit("null");
        return number();
    }
};

// ---------------------------------------------------------------------------
// tokens (one-time / persistent) + sessions
// ---------------------------------------------------------------------------
struct Identity {
    std::string name;
    std::string role;
    std::string perms;
};

struct TokenRec {
    std::string name;
    std::string role;
    std::string secret;
    std::string perms;
    bool        once = false;
    int64_t     expires = 0;      // unix time, 0 = бессрочный
    std::string device;           // id устройства, к которому привязан ключ
    bool        bind = false;     // требовать X-Device-Id (ключи из веб-интерфейса)
    bool        blocked = false;  // заблокирован (например, вход с другого устройства)
    std::string block_reason;
    int64_t     blocked_at = 0;
    std::string blocked_device;
};

constexpr const char* kAllPerms =
    "config_read,config_write,light,devices,wake,water,water_control,relays,settings,telemetry";

bool has_perm(const std::string& perms, const char* want) {
    size_t pos = 0;
    bool admin = false;
    while (pos <= perms.size()) {
        size_t comma = perms.find(',', pos);
        std::string p = perms.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        if (p == want) return true;
        if (p == "admin") admin = true;
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return admin;
}

std::string default_perms_for_role(const std::string& role) {
    if (role == "admin") return "admin";
    if (role == "rw") return kAllPerms;
    return "config_read";
}

// Права хранятся в текстовом файле (tokens) через запятую, поэтому в них
// допустимы только [a-z_,] — иначе через %0A можно дописать чужую строку.
bool valid_perms(const std::string& perms) {
    if (perms.empty() || perms.size() > 256) return false;
    bool prev_comma = true;
    for (char c : perms) {
        if (c == ',') {
            if (prev_comma) return false;
            prev_comma = true;
            continue;
        }
        if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '_') return false;
        prev_comma = false;
    }
    return !prev_comma;
}

std::string normalize_perms(std::string perms) {
    if (perms.empty()) return perms;
    if (has_perm(perms, "admin")) return "admin";
    if (has_perm(perms, "config_write") && !has_perm(perms, "config_read"))
        perms = "config_read," + perms;
    // управление станцией невозможно без доступа к её показаниям
    if (has_perm(perms, "water_control") && !has_perm(perms, "water"))
        perms = "water," + perms;
    if (has_perm(perms, "wake") && !has_perm(perms, "devices"))
        perms = "devices," + perms;
    return perms;
}

std::mutex g_tok_mtx;

class TokenLock {
public:
    TokenLock() {
        std::string p = std::string(kDataDir) + "/.tokens.lock";
        fd_ = ::open(p.c_str(), O_CREAT | O_RDWR, 0600);
        // файл может принадлежать root (создан CLI): flock работает и на O_RDONLY
        if (fd_ < 0) fd_ = ::open(p.c_str(), O_RDONLY);
        if (fd_ >= 0) ::flock(fd_, LOCK_EX);
    }
    ~TokenLock() {
        if (fd_ >= 0) {
            ::flock(fd_, LOCK_UN);
            ::close(fd_);
        }
    }
    TokenLock(const TokenLock&) = delete;
    TokenLock& operator=(const TokenLock&) = delete;
private:
    int fd_ = -1;
};

bool load_tokens(std::vector<TokenRec>& out) {
    out.clear();
    std::ifstream f(kTokensPath);
    if (!f) return true;
    std::string line;
    while (std::getline(f, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> p;
        size_t start = 0;
        for (;;) {
            size_t q = line.find(':', start);
            if (q == std::string::npos) {
                p.push_back(line.substr(start));
                break;
            }
            p.push_back(line.substr(start, q - start));
            start = q + 1;
        }
        if (p.size() < 3) continue;
        TokenRec t;
        t.name = p[0];
        t.role = p[1];
        t.secret = p[2];
        if (p.size() >= 4)
            t.once = (p[3] == "once" || p[3] == "1" || p[3] == "true");
        t.perms = (p.size() >= 5) ? p[4] : default_perms_for_role(t.role);
        t.perms = normalize_perms(t.perms);
        if (p.size() >= 6 && !p[5].empty())
            t.expires = (int64_t)std::strtoll(p[5].c_str(), nullptr, 10);
        if (p.size() >= 7) t.device = p[6];
        if (p.size() >= 8) t.bind = (p[7] == "1" || p[7] == "true");
        if (p.size() >= 9) t.blocked = (p[8] == "1" || p[8] == "true");
        if (p.size() >= 10) t.block_reason = p[9];
        if (p.size() >= 11) t.blocked_at = (int64_t)std::strtoll(p[10].c_str(), nullptr, 10);
        if (p.size() >= 12) t.blocked_device = p[11];
        out.push_back(t);
    }
    return true;
}

bool save_tokens(const std::vector<TokenRec>& list) {
    std::string data;
    for (const auto& t : list) {
        data += t.name + ":" + t.role + ":" + t.secret + ":" +
                (t.once ? "1" : "0") + ":" + t.perms + ":" +
                std::to_string((long long)t.expires) + ":" + t.device + ":" +
                (t.bind ? "1" : "0") + ":" +
                (t.blocked ? "1" : "0") + ":" + t.block_reason + ":" +
                std::to_string((long long)t.blocked_at) + ":" + t.blocked_device + "\n";
    }
    return atomic_write(kTokensPath, data, 0600, false);
}

// Старые ключи с правом tokens становятся администраторами.
void tokens_migrate() {
    std::lock_guard<std::mutex> lk(g_tok_mtx);
    TokenLock lock;
    std::string raw;
    if (!read_file(kTokensPath, raw)) return;

    std::string out;
    bool changed = false;
    size_t start = 0;
    while (start <= raw.size()) {
        size_t nl = raw.find('\n', start);
        std::string line = raw.substr(start, nl == std::string::npos
                                             ? std::string::npos : nl - start);
        std::vector<std::string> p;
        size_t pstart = 0;
        for (;;) {
            size_t q = line.find(':', pstart);
            if (q == std::string::npos) {
                p.push_back(line.substr(pstart));
                break;
            }
            p.push_back(line.substr(pstart, q - pstart));
            pstart = q + 1;
        }
        if (p.size() >= 5) {
            bool admin = (p[1] == "admin") ||
                         has_perm(p[4], "admin") ||
                         has_perm(p[4], "tokens");
            if (admin && (p[1] != "admin" || p[4] != "admin")) {
                p[1] = "admin";
                p[4] = "admin";
                line.clear();
                for (size_t i = 0; i < p.size(); ++i) {
                    if (i) line += ':';
                    line += p[i];
                }
                changed = true;
            }
        }
        out += line;
        if (nl == std::string::npos) break;
        out += '\n';
        start = nl + 1;
    }

    if (changed) {
        atomic_write(std::string(kTokensPath) + ".bak", raw, 0600, false);
        atomic_write(kTokensPath, out, 0600, false);
    }
}

// ---------------------------------------------------------------------------
// "последний вход": имя ключа -> unix time. Живёт в памяти, на диск пишется
// не чаще раза в 30 с, чтобы не изнашивать flash на каждом запросе.
// ---------------------------------------------------------------------------
std::mutex g_seen_mtx;
std::unordered_map<std::string, int64_t> g_seen;
int64_t g_seen_flush = 0;

void seen_flush_locked() {
    std::string data;
    for (const auto& item : g_seen) {
        data += item.first + ":" + std::to_string((long long)item.second) + "\n";
    }
    atomic_write(kSeenPath, data, 0600, false);
    g_seen_flush = (int64_t)::time(nullptr);
}

void seen_load() {
    std::lock_guard<std::mutex> lk(g_seen_mtx);
    std::ifstream f(kSeenPath);
    std::string line;
    while (std::getline(f, line)) {
        line = trim(line);
        size_t c = line.rfind(':');
        if (c == std::string::npos || c == 0) continue;
        g_seen[line.substr(0, c)] = (int64_t)std::strtoll(line.c_str() + c + 1, nullptr, 10);
    }
    g_seen_flush = (int64_t)::time(nullptr);
}

int64_t seen_get(const std::string& name) {
    std::lock_guard<std::mutex> lk(g_seen_mtx);
    auto it = g_seen.find(name);
    return it == g_seen.end() ? 0 : it->second;
}

void seen_touch(const std::string& name) {
    if (name.empty()) return;
    std::lock_guard<std::mutex> lk(g_seen_mtx);
    int64_t now = (int64_t)::time(nullptr);
    g_seen[name] = now;
    if (now - g_seen_flush >= 30) seen_flush_locked();
}

std::string gen_secret() {
    unsigned char buf[32];
    if (RAND_bytes(buf, sizeof(buf)) != 1) return "";
    static const char* hx = "0123456789abcdef";
    std::string s;
    s.reserve(64);
    for (unsigned char c : buf) {
        s.push_back(hx[c >> 4]);
        s.push_back(hx[c & 15]);
    }
    return s;
}

// Look up any token. For one-time tokens this does NOT consume them.
// Истёкшие ключи удаляются. Ключи с bind=1 привязываются к X-Device-Id при
// первом использовании; при попытке войти с другого устройства ключ удаляется.
bool auth_key(const std::string& key, Identity& id, bool& once,
              const std::string& device_id, std::string& reason) {
    reason.clear();
    std::lock_guard<std::mutex> lk(g_tok_mtx);
    TokenLock lock;
    std::vector<TokenRec> list;
    load_tokens(list);
    for (size_t i = 0; i < list.size(); ++i) {
        TokenRec& t = list[i];
        if (!ct_equal(t.secret, key)) continue;

        int64_t now = (int64_t)::time(nullptr);
        if (t.expires > 0 && now > t.expires) {
            std::string victim = t.name;
            list.erase(list.begin() + (long)i);
            save_tokens(list);
            reason = "key_expired";
            syslog(LOG_NOTICE, "token %s expired, removed", victim.c_str());
            return false;
        }

        if (t.blocked) {
            reason = "token_blocked";
            return false;
        }

        if (t.bind) {
            if (device_id.empty()) {
                reason = "device_id_required";
                return false;
            }
            if (t.device.empty()) {
                t.device = device_id;
                save_tokens(list);
                syslog(LOG_NOTICE, "token %s bound to device %s", t.name.c_str(),
                       device_id.c_str());
            } else if (t.device != device_id) {
                t.blocked = true;
                t.block_reason = "device_mismatch";
                t.blocked_at = now;
                t.blocked_device = device_id;
                save_tokens(list);
                reason = "device_mismatch";
                syslog(LOG_WARNING, "token %s blocked: used from another device",
                       t.name.c_str());
                return false;
            }
        }

        id.name = t.name;
        id.role = t.role;
        id.perms = (t.role == "admin") ? "admin" : t.perms;
        once = t.once;
        return true;
    }
    return false;
}

// Atomically consume a one-time token (login).
bool consume_once(const std::string& key, Identity& id) {
    std::lock_guard<std::mutex> lk(g_tok_mtx);
    TokenLock lock;
    std::vector<TokenRec> list;
    load_tokens(list);
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i].once && ct_equal(list[i].secret, key)) {
            id.name = list[i].name;
            id.role = list[i].role;
            id.perms = list[i].perms;
            list.erase(list.begin() + (long)i);
            save_tokens(list);
            return true;
        }
    }
    return false;
}

// Consume a one-time enrollment token and issue a persistent device token.
// The new token has the same name/role; any previous token with that name dies.
bool enroll_key(const std::string& key, Identity& id, std::string& new_secret) {
    std::lock_guard<std::mutex> lk(g_tok_mtx);
    TokenLock lock;
    std::vector<TokenRec> list;
    load_tokens(list);

    size_t idx = list.size();
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i].once && ct_equal(list[i].secret, key)) {
            idx = i;
            break;
        }
    }
    if (idx == list.size()) return false;

    id.name = list[idx].name;
    id.role = list[idx].role;
    id.perms = list[idx].perms;

    std::vector<TokenRec> keep;
    for (size_t i = 0; i < list.size(); ++i) {
        if (i == idx) continue;
        if (list[i].name == id.name) continue;
        keep.push_back(list[i]);
    }

    new_secret = gen_secret();
    if (new_secret.empty()) return false;

    TokenRec t;
    t.name = id.name;
    t.role = id.role;
    t.secret = new_secret;
    t.perms = id.perms;
    t.once = false;
    keep.push_back(t);

    return save_tokens(keep);
}

// ---- token management (persistent keys) ------------------------------------
bool valid_token_name(const std::string& n) {
    if (n.empty() || n.size() > 32) return false;
    for (char c : n) {
        if (!(std::isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.'))
            return false;
    }
    return true;
}

bool create_token(const std::string& name, const std::string& role,
                  std::string& secret, bool once, std::string perms = "",
                  int64_t expires = 0, bool bind = false) {
    if (!valid_token_name(name)) return false;
    if (role != "ro" && role != "rw") return false;
    if (perms.empty()) perms = default_perms_for_role(role);
    if (!valid_perms(perms)) return false;
    perms = normalize_perms(perms);

    std::lock_guard<std::mutex> lk(g_tok_mtx);
    TokenLock lock;
    std::vector<TokenRec> list;
    load_tokens(list);
    for (const auto& t : list)
        if (t.name == name) return false;

    secret = gen_secret();
    if (secret.empty()) return false;

    TokenRec t;
    t.name = name;
    t.role = role;
    t.secret = secret;
    t.perms = perms;
    t.once = once;
    t.expires = expires;
    t.bind = bind;
    list.push_back(t);
    return save_tokens(list);
}

bool revoke_token(const std::string& name) {
    if (name.empty()) return false;
    std::lock_guard<std::mutex> lk(g_tok_mtx);
    TokenLock lock;
    std::vector<TokenRec> list;
    load_tokens(list);
    std::vector<TokenRec> keep;
    bool found = false;
    for (const auto& t : list) {
        if (t.name == name) { found = true; continue; }
        keep.push_back(t);
    }
    if (!found) return false;
    return save_tokens(keep);
}

bool set_token_role(const std::string& name, const std::string& role) {
    if (role != "ro" && role != "rw") return false;
    std::lock_guard<std::mutex> lk(g_tok_mtx);
    TokenLock lock;
    std::vector<TokenRec> list;
    load_tokens(list);
    bool found = false;
    for (auto& t : list) {
        if (t.name == name) {
            t.role = role;
            t.perms = default_perms_for_role(role);
            found = true;
        }
    }
    if (!found) return false;
    return save_tokens(list);
}

bool set_token_bind(const std::string& name, bool bind, const std::string& device) {
    std::lock_guard<std::mutex> lk(g_tok_mtx);
    TokenLock lock;
    std::vector<TokenRec> list;
    load_tokens(list);
    bool found = false;
    for (auto& t : list) {
        if (t.name == name) {
            t.bind = bind;
            if (bind && !device.empty()) t.device = device;
            t.blocked = false;
            t.block_reason.clear();
            t.blocked_at = 0;
            t.blocked_device.clear();
            found = true;
        }
    }
    if (!found) return false;
    return save_tokens(list);
}

bool unblock_token(const std::string& name) {
    std::lock_guard<std::mutex> lk(g_tok_mtx);
    TokenLock lock;
    std::vector<TokenRec> list;
    load_tokens(list);
    bool found = false;
    for (auto& t : list) {
        if (t.name == name) {
            t.blocked = false;
            t.block_reason.clear();
            t.blocked_at = 0;
            t.blocked_device.clear();
            t.device.clear();   // следующий вход привяжет ключ к новому устройству
            found = true;
        }
    }
    if (!found) return false;
    return save_tokens(list);
}

bool token_is_admin(const std::string& name) {
    std::lock_guard<std::mutex> lk(g_tok_mtx);
    TokenLock lock;
    std::vector<TokenRec> list;
    load_tokens(list);
    for (const auto& t : list)
        if (t.name == name) return t.role == "admin";
    return false;
}

bool set_token_perms(const std::string& name, std::string perms) {
    if (!valid_perms(perms)) return false;
    perms = normalize_perms(perms);
    std::string role = "ro";
    if (has_perm(perms, "config_write") || has_perm(perms, "light") ||
        has_perm(perms, "tokens"))
        role = "rw";

    std::lock_guard<std::mutex> lk(g_tok_mtx);
    TokenLock lock;
    std::vector<TokenRec> list;
    load_tokens(list);
    bool found = false;
    for (auto& t : list) {
        if (t.name == name) {
            t.role = role;
            t.perms = perms;
            found = true;
        }
    }
    if (!found) return false;
    return save_tokens(list);
}

bool set_token_name(const std::string& old_name, const std::string& new_name) {
    if (!valid_token_name(new_name) || old_name == new_name) return false;
    std::lock_guard<std::mutex> lk(g_tok_mtx);
    TokenLock lock;
    std::vector<TokenRec> list;
    load_tokens(list);
    for (const auto& t : list) {
        if (t.name == new_name) return false;
    }
    bool found = false;
    for (auto& t : list) {
        if (t.name == old_name) {
            t.name = new_name;
            found = true;
        }
    }
    if (!found) return false;
    if (!save_tokens(list)) return false;
    {
        std::lock_guard<std::mutex> seen_lk(g_seen_mtx);
        auto it = g_seen.find(old_name);
        if (it != g_seen.end()) {
            g_seen[new_name] = it->second;
            g_seen.erase(it);
        }
    }
    return true;
}

bool set_token_ttl(const std::string& name, int64_t ttl_seconds) {
    std::lock_guard<std::mutex> lk(g_tok_mtx);
    TokenLock lock;
    std::vector<TokenRec> list;
    load_tokens(list);
    int64_t expires = ttl_seconds > 0 ? (int64_t)::time(nullptr) + ttl_seconds : 0;
    bool found = false;
    for (auto& t : list) {
        if (t.name == name) {
            t.expires = expires;
            found = true;
        }
    }
    if (!found) return false;
    return save_tokens(list);
}

bool list_tokens_json(std::string& out) {
    std::lock_guard<std::mutex> lk(g_tok_mtx);
    TokenLock lock;
    std::vector<TokenRec> list;
    load_tokens(list);

    // заодно вычищаем истёкшие ключи
    int64_t now = (int64_t)::time(nullptr);
    std::vector<TokenRec> keep;
    keep.reserve(list.size());
    for (const auto& t : list) {
        if (t.expires > 0 && now > t.expires) continue;
        keep.push_back(t);
    }
    if (keep.size() != list.size()) save_tokens(keep);

    out = "{\"ok\":true,\"tokens\":[";
    bool first = true;
    for (const auto& t : keep) {
        if (!first) out += ",";
        first = false;
        std::string ttl = "0";
        if (t.expires > 0) ttl = std::to_string((long long)(t.expires - now));
        out += "{\"name\":\"" + json_escape(t.name) +
               "\",\"role\":\"" + json_escape(t.role) +
               "\",\"perms\":\"" + json_escape(t.perms) +
               "\",\"type\":\"" + (t.once ? "one-time" : "persistent") +
               "\",\"expires\":" + std::to_string((long long)t.expires) +
               ",\"ttl\":" + ttl +
               ",\"bind\":" + (t.bind ? "true" : "false") +
               ",\"blocked\":" + (t.blocked ? "true" : "false") +
               ",\"block_reason\":\"" + json_escape(t.block_reason) + "\"" +
               ",\"blocked_at\":" + std::to_string((long long)t.blocked_at) +
               ",\"blocked_device\":\"" + json_escape(t.blocked_device) + "\"" +
               ",\"last_seen\":" + std::to_string((long long)seen_get(t.name)) +
               ",\"device\":\"" + json_escape(t.device) + "\"}";
    }
    out += "]}";
    return true;
}

// ---- sessions --------------------------------------------------------------
struct Session {
    std::string name;
    std::string role;
    std::string perms;
    time_t created = 0;
    time_t seen = 0;
};

std::mutex g_sess_mtx;
std::unordered_map<std::string, Session> g_sessions;

// In-memory log of ESP32 requests (max 150, never persisted).
struct ReqRec {
    time_t      ts = 0;
    std::string method;
    std::string path;
    std::string user;
    std::string ip;
    int         status = 0;
};
constexpr size_t kMaxReqLog = 150;
std::mutex g_req_mtx;
std::deque<ReqRec> g_reqs;

std::string new_session_id() {
    unsigned char buf[32];
    if (RAND_bytes(buf, sizeof(buf)) != 1) return "";
    static const char* hx = "0123456789abcdef";
    std::string s;
    s.reserve(64);
    for (unsigned char c : buf) {
        s.push_back(hx[c >> 4]);
        s.push_back(hx[c & 15]);
    }
    return s;
}

std::string create_session(const Identity& id) {
    std::lock_guard<std::mutex> lk(g_sess_mtx);
    time_t now = time(nullptr);

    if (g_sessions.size() >= kMaxSessions) {
        for (auto it = g_sessions.begin(); it != g_sessions.end();) {
            if (now - it->second.seen > kSessionIdle ||
                now - it->second.created > kSessionTtl)
                it = g_sessions.erase(it);
            else
                ++it;
        }
    }
    if (g_sessions.size() >= kMaxSessions) {
        auto oldest = g_sessions.begin();
        for (auto it = g_sessions.begin(); it != g_sessions.end(); ++it)
            if (it->second.seen < oldest->second.seen) oldest = it;
        g_sessions.erase(oldest);
    }

    std::string sid = new_session_id();
    if (sid.empty()) return "";
    Session s;
    s.name = id.name;
    s.role = id.role;
    s.perms = id.perms;
    s.created = now;
    s.seen = now;
    g_sessions.emplace(sid, s);
    return sid;
}

bool get_session(const std::string& sid, Identity& id) {
    if (sid.empty()) return false;
    std::lock_guard<std::mutex> lk(g_sess_mtx);
    auto it = g_sessions.find(sid);
    if (it == g_sessions.end()) return false;
    time_t now = time(nullptr);
    if (now - it->second.created > kSessionTtl || now - it->second.seen > kSessionIdle) {
        g_sessions.erase(it);
        return false;
    }
    it->second.seen = now;
    id.name = it->second.name;
    id.role = it->second.role;
    id.perms = it->second.perms;
    return true;
}

void drop_session(const std::string& sid) {
    if (sid.empty()) return;
    std::lock_guard<std::mutex> lk(g_sess_mtx);
    g_sessions.erase(sid);
}


struct FailRec {
    int count = 0;
    time_t first = 0;
    time_t blocked_until = 0;
};

std::mutex g_fail_mtx;
std::unordered_map<std::string, FailRec> g_fails;

bool is_blocked(const std::string& ip, int& retry_after) {
    std::lock_guard<std::mutex> lk(g_fail_mtx);
    auto it = g_fails.find(ip);
    if (it == g_fails.end()) return false;
    time_t now = time(nullptr);
    if (it->second.blocked_until > now) {
        retry_after = (int)(it->second.blocked_until - now);
        return true;
    }
    return false;
}

void note_failure(const std::string& ip) {
    std::lock_guard<std::mutex> lk(g_fail_mtx);
    time_t now = time(nullptr);
    if (g_fails.size() > 4096) {
        for (auto it = g_fails.begin(); it != g_fails.end();) {
            if (it->second.blocked_until < now && now - it->second.first > kAuthWindow)
                it = g_fails.erase(it);
            else
                ++it;
        }
    }
    auto& r = g_fails[ip];
    if (r.first == 0 || now - r.first > kAuthWindow) {
        r.count = 0;
        r.first = now;
    }
    ++r.count;
    if (r.count >= kAuthFails) r.blocked_until = now + kBlockTime;
}

void note_success(const std::string& ip) {
    std::lock_guard<std::mutex> lk(g_fail_mtx);
    g_fails.erase(ip);
}

// ---------------------------------------------------------------------------
// LAN clients: DHCP leases + ARP + iwinfo assoclist (ubus)
// ---------------------------------------------------------------------------
struct DevRow {
    std::string name;
    std::string ip;
    std::string mac;
    std::string band;
    int  signal = 0;
    bool online = false;
    bool wifi = false;
    bool lease = false;
};

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_mac(const std::string& text, uint8_t out[6]) {
    if (text.size() != 17) return false;
    for (int i = 0; i < 6; i++) {
        int hi = hex_digit(text[i * 3]);
        int lo = hex_digit(text[i * 3 + 1]);
        if (hi < 0 || lo < 0) return false;
        if (i < 5) {
            char sep = text[i * 3 + 2];
            if (sep != ':' && sep != '-') return false;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

static bool wol_send(const std::string& mac_text, std::string& error) {
    uint8_t mac[6];
    if (!parse_mac(mac_text, mac)) {
        error = "bad_mac";
        return false;
    }

    uint8_t packet[102];
    memset(packet, 0xFF, 6);
    for (int i = 0; i < 16; i++) {
        memcpy(packet + 6 + i * 6, mac, 6);
    }

    int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        error = "socket_failed";
        return false;
    }

    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));

    bool sent = false;
    ifaddrs* ifs = nullptr;
    if (::getifaddrs(&ifs) == 0) {
        for (ifaddrs* ifa = ifs; ifa != nullptr; ifa = ifa->ifa_next) {
            if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
            if (!(ifa->ifa_flags & IFF_BROADCAST) || (ifa->ifa_flags & IFF_LOOPBACK)) continue;
            if (!ifa->ifa_broadaddr) continue;

            std::string name = ifa->ifa_name ? ifa->ifa_name : "";
            if (name.find("wan") != std::string::npos ||
                name.find("pppoe") != std::string::npos) continue;

            sockaddr_in bcast = *(sockaddr_in*)ifa->ifa_broadaddr;
            bcast.sin_port = htons(9);
            if (::sendto(fd, packet, sizeof(packet), 0,
                         (sockaddr*)&bcast, sizeof(bcast)) >= 0) sent = true;
            bcast.sin_port = htons(7);
            if (::sendto(fd, packet, sizeof(packet), 0,
                         (sockaddr*)&bcast, sizeof(bcast)) >= 0) sent = true;
        }
        ::freeifaddrs(ifs);
    }

    if (!sent) {
        sockaddr_in bcast{};
        bcast.sin_family = AF_INET;
        bcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);
        bcast.sin_port = htons(9);
        if (::sendto(fd, packet, sizeof(packet), 0,
                     (sockaddr*)&bcast, sizeof(bcast)) >= 0) sent = true;
        bcast.sin_port = htons(7);
        if (::sendto(fd, packet, sizeof(packet), 0,
                     (sockaddr*)&bcast, sizeof(bcast)) >= 0) sent = true;
    }

    ::close(fd);
    if (!sent) {
        error = "send_failed";
        return false;
    }
    return true;
}

bool devices_json(std::string& out) {
    std::map<std::string, DevRow> rows;
    time_t now = time(nullptr);

    // DHCP leases: expiry mac ip hostname clientid
    std::string leases;
    if (read_file("/tmp/dhcp.leases", leases, 65536)) {
        std::istringstream iss(leases);
        std::string line;
        while (std::getline(iss, line)) {
            std::istringstream ls(line);
            long long exp = 0;
            std::string mac, ip, name, cid;
            if (!(ls >> exp >> mac >> ip >> name)) continue;
            mac = lower(mac);
            if (mac.size() != 17) continue;
            DevRow& r = rows[mac];
            r.mac = mac;
            if (r.ip.empty()) r.ip = ip;
            if (name != "*" && !name.empty()) r.name = name;
            r.lease = (exp == 0 || exp > (long long)now);
        }
    }

    // ARP: IP HWtype Flags HWaddress Mask Device
    std::string arp;
    if (read_file("/proc/net/arp", arp, 65536)) {
        std::istringstream iss(arp);
        std::string line;
        std::getline(iss, line); // header
        while (std::getline(iss, line)) {
            std::istringstream ls(line);
            std::string ip, type, flags, mac, mask, dev;
            if (!(ls >> ip >> type >> flags >> mac >> mask >> dev)) continue;
            mac = lower(mac);
            if (mac.size() != 17 || mac == "00:00:00:00:00:00") continue;
            long fl = std::strtol(flags.c_str(), nullptr, 0);
            DevRow& r = rows[mac];
            r.mac = mac;
            if (r.ip.empty()) r.ip = ip;
            if (fl & 0x2) r.online = true;
        }
    }

    // Wi-Fi associated stations cached by the root helper (espapi-wifi):
    // each line: MAC SIGNAL BAND
    std::string wifi;
    if (read_file("/tmp/espapi-wifi", wifi, 65536)) {
        std::istringstream ws(wifi);
        std::string mac, band;
        int sig;
        while (ws >> mac >> sig >> band) {
            mac = lower(mac);
            if (mac.size() != 17) continue;
            DevRow& r = rows[mac];
            r.mac = mac;
            r.wifi = true;
            r.online = true;
            r.band = band;
            r.signal = sig;
        }
    }

    std::vector<DevRow> list;
    for (auto& kv : rows) {
        DevRow& r = kv.second;
        if (r.ip == "192.0.2.1") continue;
        if (!r.ip.empty() && r.ip.rfind("192.0.2.", 0) != 0) continue;
        list.push_back(r);
    }
    std::sort(list.begin(), list.end(), [](const DevRow& a, const DevRow& b) {
        if (a.ip.empty() != b.ip.empty()) return !a.ip.empty();
        if (a.ip != b.ip) {
            struct in_addr ia{}, ib{};
            inet_pton(AF_INET, a.ip.c_str(), &ia);
            inet_pton(AF_INET, b.ip.c_str(), &ib);
            return ntohl(ia.s_addr) < ntohl(ib.s_addr);
        }
        return a.mac < b.mac;
    });

    out = "{\"ok\":true,\"total\":" + std::to_string(list.size()) + ",\"devices\":[";
    bool first = true;
    for (const auto& r : list) {
        if (!first) out += ",";
        first = false;
        out += "{\"name\":\"" + json_escape(r.name) +
               "\",\"ip\":\"" + json_escape(r.ip) +
               "\",\"mac\":\"" + json_escape(r.mac) +
               "\",\"online\":" + (r.online ? "true" : "false") +
               ",\"wifi\":" + (r.wifi ? "true" : "false") +
               ",\"band\":\"" + json_escape(r.band) +
               "\",\"signal\":" + std::to_string(r.signal) +
               ",\"lease\":" + (r.lease ? "true" : "false") + "}";
    }
    out += "]}";
    return true;
}

// ---------------------------------------------------------------------------
// connection handling
// ---------------------------------------------------------------------------
struct HttpRequest {
    std::string method;
    std::string target;
    std::string path;
    std::string query;
    std::string version;
    std::unordered_map<std::string, std::string> headers;
    std::string body;
};

std::string cookie_value(const HttpRequest& req, const std::string& name) {
    auto it = req.headers.find("cookie");
    if (it == req.headers.end()) return "";
    const std::string& h = it->second;
    size_t pos = 0;
    while (pos < h.size()) {
        size_t end = h.find(';', pos);
        std::string part = h.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        size_t eq = part.find('=');
        if (eq != std::string::npos) {
            std::string k = trim(part.substr(0, eq));
            if (k == name) return trim(part.substr(eq + 1));
        }
        if (end == std::string::npos) break;
        pos = end + 1;
    }
    return "";
}

std::string url_decode(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '+') { o += ' '; continue; }
        if (c == '%' && i + 2 < s.size() &&
            std::isxdigit((unsigned char)s[i + 1]) && std::isxdigit((unsigned char)s[i + 2])) {
            auto hex = [](char h) -> int {
                if (h >= '0' && h <= '9') return h - '0';
                if (h >= 'a' && h <= 'f') return h - 'a' + 10;
                return h - 'A' + 10;
            };
            o += (char)((hex(s[i + 1]) << 4) | hex(s[i + 2]));
            i += 2;
            continue;
        }
        o += c;
    }
    return o;
}

std::string query_param(const std::string& q, const std::string& key) {
    size_t pos = 0;
    while (pos < q.size()) {
        size_t amp = q.find('&', pos);
        std::string part = q.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        size_t eq = part.find('=');
        if (eq != std::string::npos) {
            if (part.substr(0, eq) == key)
                return url_decode(part.substr(eq + 1));
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return "";
}

// ---------------------------------------------------------------------------
// lamp at 192.0.2.176: commands via HTTP, state via WebSocket :81
// ---------------------------------------------------------------------------
constexpr const char* kLightHost = "192.0.2.176";
constexpr int         kLightHttpPort = 80;
constexpr int         kLightWsPort = 81;

std::string b64_encode(const unsigned char* data, size_t len) {
    std::string out;
    out.resize(4 * ((len + 2) / 3) + 4);
    int n = EVP_EncodeBlock((unsigned char*)out.data(), data, (int)len);
    out.resize(n > 0 ? (size_t)n : 0);
    return out;
}

std::string sha1_b64(const std::string& data) {
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) return "";
    EVP_DigestInit_ex(ctx, EVP_sha1(), nullptr);
    EVP_DigestUpdate(ctx, data.data(), data.size());
    EVP_DigestFinal_ex(ctx, md, &len);
    EVP_MD_CTX_free(ctx);
    return b64_encode(md, len);
}

int connect_tcp_timeout(const char* host, int port, int timeout_ms) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &a.sin_addr) != 1) {
        ::close(fd);
        return -1;
    }

    int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int r = ::connect(fd, (sockaddr*)&a, sizeof(a));
    if (r < 0 && errno != EINPROGRESS) {
        ::close(fd);
        return -1;
    }
    if (r < 0) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        timeval tv{};
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        r = ::select(fd + 1, nullptr, &wfds, nullptr, &tv);
        if (r <= 0) {
            ::close(fd);
            return -1;
        }
        int err = 0;
        socklen_t el = sizeof(err);
        ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el);
        if (err) {
            ::close(fd);
            return -1;
        }
    }
    ::fcntl(fd, F_SETFL, flags);

    timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return fd;
}

bool fd_send_all(int fd, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = ::send(fd, data.data() + off, data.size() - off, 0);
        if (n <= 0) return false;
        off += (size_t)n;
    }
    return true;
}

bool fd_recv_exact(int fd, unsigned char* buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = ::recv(fd, buf + off, len - off, 0);
        if (n <= 0) return false;
        off += (size_t)n;
    }
    return true;
}

bool light_http_cmd(const std::string& path) {
    int fd = connect_tcp_timeout(kLightHost, kLightHttpPort, 4000);
    if (fd < 0) return false;
    std::string req = "GET " + path + " HTTP/1.0\r\nHost: " + kLightHost +
                      "\r\nConnection: close\r\n\r\n";
    bool ok = fd_send_all(fd, req);
    std::string resp;
    if (ok) {
        char buf[512];
        for (;;) {
            ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            resp.append(buf, (size_t)n);
            if (resp.size() > 8192) break;
        }
    }
    ::close(fd);
    if (!ok) return false;
    if (resp.find(" 200 ") == std::string::npos && resp.find(" 200\r") == std::string::npos)
        return false;
    return resp.find("OK") != std::string::npos;
}

bool read_ws_text_frame(int fd, std::string& payload) {
    for (int attempt = 0; attempt < 4; ++attempt) {
        unsigned char h[2];
        if (!fd_recv_exact(fd, h, 2)) return false;
        int opcode = h[0] & 0x0f;
        bool masked = (h[1] & 0x80) != 0;
        uint64_t len = h[1] & 0x7f;

        if (len == 126) {
            unsigned char b[2];
            if (!fd_recv_exact(fd, b, 2)) return false;
            len = ((uint64_t)b[0] << 8) | b[1];
        } else if (len == 127) {
            unsigned char b[8];
            if (!fd_recv_exact(fd, b, 8)) return false;
            len = 0;
            for (int i = 0; i < 8; ++i) len = (len << 8) | b[i];
        }
        if (len > 8192) return false;

        unsigned char mask[4] = {0, 0, 0, 0};
        if (masked && !fd_recv_exact(fd, mask, 4)) return false;

        std::string data;
        data.resize((size_t)len);
        if (len && !fd_recv_exact(fd, (unsigned char*)data.data(), (size_t)len))
            return false;
        if (masked) {
            for (size_t i = 0; i < data.size(); ++i) data[i] ^= (char)mask[i % 4];
        }

        if (opcode == 0x1) { // text
            payload = data;
            return true;
        }
        if (opcode == 0x8) return false; // close
        // ping/pong/continuation: read next frame
    }
    return false;
}

bool light_state_raw(std::string& payload) {
    int fd = connect_tcp_timeout(kLightHost, kLightWsPort, 4000);
    if (fd < 0) return false;

    unsigned char rnd[16];
    if (RAND_bytes(rnd, sizeof(rnd)) != 1) { ::close(fd); return false; }
    std::string key = b64_encode(rnd, sizeof(rnd));

    std::string req = "GET / HTTP/1.1\r\nHost: " + std::string(kLightHost) + ":" +
                      std::to_string(kLightWsPort) + "\r\n" +
                      "Upgrade: websocket\r\nConnection: Upgrade\r\n" +
                      "Sec-WebSocket-Key: " + key + "\r\n" +
                      "Sec-WebSocket-Version: 13\r\n\r\n";
    bool ok = fd_send_all(fd, req);
    std::string head;
    if (ok) {
        char buf[512];
        while (head.find("\r\n\r\n") == std::string::npos && head.size() < 4096) {
            ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0) { ok = false; break; }
            head.append(buf, (size_t)n);
        }
    }
    if (ok) {
        if (head.find(" 101 ") == std::string::npos) ok = false;
        std::string expect = sha1_b64(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
        std::string head_lower = lower(head);
        size_t pos = head_lower.find("sec-websocket-accept:");
        if (expect.empty() || pos == std::string::npos) {
            ok = false;
        } else {
            size_t start = pos + 21;
            while (start < head.size() && (head[start] == ' ' || head[start] == '\t')) ++start;
            size_t end = head.find("\r\n", start);
            std::string got = trim(head.substr(start, end == std::string::npos ? std::string::npos : end - start));
            if (got != expect) ok = false;
        }
    }

    if (ok) ok = read_ws_text_frame(fd, payload);
    ::close(fd);
    return ok;
}

// ---------------------------------------------------------------------------
// water station at 192.0.2.172:81
//
// The ESP8266 is a plain ws:// *server*: it broadcasts telemetry every 200 ms
// and answers nothing on its own (only pings us).  We hold one long-lived
// connection, answer pings, cache the last frame and keep our own history,
// because the device stores only ~5 minutes (1500 x 200 ms, uptime clock).
// ---------------------------------------------------------------------------
constexpr const char* kWaterHost = "192.0.2.172";
constexpr int         kWaterPort = 81;

constexpr size_t kWaterRawSize  = 360;   // 10 s  x 1 h
constexpr size_t kWaterMinSize  = 1440;  // 1 min x 24 h
constexpr size_t kWaterHourSize = 168;   // 1 h   x 7 d
constexpr size_t kWaterLogSize  = 60;

struct WaterPoint {
    int64_t ts = 0;
    float   p = 0, c1 = 0, c2 = 0, temp = 0;
    uint8_t e = 0, s = 0;
    /* Для 24h/7d: давление min/max и пики тока в buckets. */
    float   p_min = 0, p_max = 0;
    float   c1_min = 0, c1_max = 0;
    float   c2_min = 0, c2_max = 0;
};

struct WaterRuntime {
    std::mutex mtx;
    bool     link = false;
    int64_t  link_since = 0;
    int64_t  last_frame = 0;
    uint32_t reconnects = 0;
    bool     have = false;

    float    p = 0, c1 = 0, c2 = 0, temp = 0;
    uint8_t  e = 0, s = 0;
    bool     online = false;
    int      p1c = 0, p1a = 0, p2c = 0, p2a = 0;
    uint32_t t1 = 0, t2 = 0, tmax = 0;
    float    pon = 0, poff = 0;
    bool     have_settings = false;

    std::deque<WaterPoint>  fast;   // 200 ms, 5 минут — как история на ESP8266
    std::deque<WaterPoint>  raw, mins, hours;
    std::deque<WaterPoint>  hist_raw;  // разбираемая история устройства (uptime)
    bool                    hist_collecting = false;
    std::deque<std::string> logs;
    std::deque<std::string> outbox;

    int64_t raw_ts = 0, min_bucket = 0, hour_bucket = 0;
    double  sum_p = 0, sum_c1 = 0, sum_c2 = 0, sum_t = 0;
    int     cnt = 0;
    double  h_sum_p = 0, h_sum_c1 = 0, h_sum_c2 = 0, h_sum_t = 0;
    int     h_cnt = 0;
    uint8_t h_e = 0, h_s = 0;

    /* min/max внутри текущей минуты и часа */
    float p_min = 0, p_max = 0;
    float c1_min = 0, c1_max = 0;
    float c2_min = 0, c2_max = 0;
    float h_p_min = 0, h_p_max = 0;
    float h_c1_min = 0, h_c1_max = 0;
    float h_c2_min = 0, h_c2_max = 0;
};

WaterRuntime g_water;

bool json_find(const std::string& j, const char* key, size_t& pos) {
    std::string pat = std::string("\"") + key + "\":";
    size_t p = j.find(pat);
    if (p == std::string::npos) return false;
    pos = p + pat.size();
    return true;
}

bool json_num(const std::string& j, const char* key, double& out) {
    size_t pos = 0;
    if (!json_find(j, key, pos)) return false;
    while (pos < j.size() && (j[pos] == ' ' || j[pos] == '\t')) ++pos;
    char* end = nullptr;
    double v = std::strtod(j.c_str() + pos, &end);
    if (!end || end == j.c_str() + pos) return false;
    out = v;
    return true;
}

bool json_bool(const std::string& j, const char* key, bool& out) {
    size_t pos = 0;
    if (!json_find(j, key, pos)) return false;
    while (pos < j.size() && (j[pos] == ' ' || j[pos] == '\t')) ++pos;
    if (j.compare(pos, 4, "true") == 0) { out = true; return true; }
    if (j.compare(pos, 5, "false") == 0) { out = false; return true; }
    return false;
}

bool json_str(const std::string& j, const char* key, std::string& out) {
    size_t pos = 0;
    if (!json_find(j, key, pos)) return false;
    while (pos < j.size() && (j[pos] == ' ' || j[pos] == '\t')) ++pos;
    if (pos >= j.size() || j[pos] != '"') return false;
    ++pos;
    out.clear();
    while (pos < j.size()) {
        char c = j[pos++];
        if (c == '\\' && pos < j.size()) {
            char n = j[pos++];
            if (n == 'n') out += '\n';
            else if (n == 't') out += '\t';
            else out += n;
            continue;
        }
        if (c == '"') return true;
        out += c;
    }
    return false;
}

void water_push(std::deque<WaterPoint>& q, const WaterPoint& pt, size_t cap) {
    q.push_back(pt);
    while (q.size() > cap) q.pop_front();
}

struct WaterConn {
    int         fd = -1;
    std::string rx;
    std::string err;
};

bool wc_recv(WaterConn& c, void* dst, size_t n) {
    unsigned char* d = (unsigned char*)dst;
    size_t off = 0;
    if (!c.rx.empty()) {
        size_t take = std::min(n, c.rx.size());
        std::memcpy(d, c.rx.data(), take);
        c.rx.erase(0, take);
        off = take;
    }
    while (off < n) {
        ssize_t r = ::recv(c.fd, (char*)d + off, n - off, 0);
        if (r <= 0) return false;
        off += (size_t)r;
    }
    return true;
}

bool water_send_frame(WaterConn& c, uint8_t op, const std::string& payload) {
    std::string f;
    f.push_back((char)(0x80 | (op & 0x0f)));
    size_t n = payload.size();
    if (n < 126) {
        f.push_back((char)(0x80 | n));
    } else if (n < 65536) {
        f.push_back((char)(0x80 | 126));
        f.push_back((char)((n >> 8) & 0xff));
        f.push_back((char)(n & 0xff));
    } else {
        f.push_back((char)(0x80 | 127));
        for (int i = 7; i >= 0; --i) f.push_back((char)((uint64_t)n >> (i * 8)));
    }
    unsigned char mask[4] = {0x11, 0x22, 0x33, 0x44};
    RAND_bytes(mask, sizeof(mask));
    f.append((const char*)mask, 4);
    size_t off = f.size();
    f.resize(off + n);
    for (size_t i = 0; i < n; ++i) f[off + i] = (char)(payload[i] ^ mask[i % 4]);
    return fd_send_all(c.fd, f);
}

bool water_read_frame(WaterConn& c, uint8_t& op, std::string& payload) {
    unsigned char h[2];
    if (!wc_recv(c, h, 2)) return false;
    op = h[0] & 0x0f;
    bool masked = (h[1] & 0x80) != 0;
    uint64_t len = h[1] & 0x7f;
    if (len == 126) {
        unsigned char b[2];
        if (!wc_recv(c, b, 2)) return false;
        len = ((uint64_t)b[0] << 8) | b[1];
    } else if (len == 127) {
        unsigned char b[8];
        if (!wc_recv(c, b, 8)) return false;
        len = 0;
        for (int i = 0; i < 8; ++i) len = (len << 8) | b[i];
    }
    if (len > 32768) return false;
    unsigned char mask[4] = {0, 0, 0, 0};
    if (masked && !wc_recv(c, mask, 4)) return false;
    payload.assign((size_t)len, '\0');
    if (len && !wc_recv(c, payload.data(), (size_t)len)) return false;
    if (masked) {
        for (size_t i = 0; i < payload.size(); ++i) payload[i] ^= (char)mask[i % 4];
    }
    return true;
}

bool water_handshake(WaterConn& c) {
    unsigned char rnd[16];
    if (RAND_bytes(rnd, sizeof(rnd)) != 1) return false;
    std::string key = b64_encode(rnd, sizeof(rnd));
    std::string req = "GET / HTTP/1.1\r\nHost: " + std::string(kWaterHost) + ":" +
                      std::to_string(kWaterPort) + "\r\n" +
                      "Upgrade: websocket\r\nConnection: Upgrade\r\n" +
                      "Sec-WebSocket-Key: " + key + "\r\n" +
                      "Sec-WebSocket-Version: 13\r\n\r\n";
    if (!fd_send_all(c.fd, req)) {
        c.err = std::string("send: ") + std::strerror(errno);
        return false;
    }

    std::string head;
    char buf[512];
    while (head.find("\r\n\r\n") == std::string::npos && head.size() < 4096) {
        ssize_t n = ::recv(c.fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            c.err = std::string("recv: ") + std::strerror(errno);
            return false;
        }
        head.append(buf, (size_t)n);
    }
    size_t end = head.find("\r\n\r\n");
    if (end == std::string::npos) {
        c.err = "no header end";
        return false;
    }
    c.rx = head.substr(end + 4);   // frames that arrived with the handshake
    head.resize(end);
    if (head.find(" 101 ") == std::string::npos) {
        size_t nl = head.find("\r\n");
        c.err = "status: " + head.substr(0, nl == std::string::npos ? 80 : nl);
        return false;
    }

    std::string expect = sha1_b64(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    if (expect.empty()) {
        c.err = "sha1 failed";
        return false;
    }
    std::string h = lower(head);
    size_t pos = h.find("sec-websocket-accept:");
    if (pos == std::string::npos) {
        c.err = "no accept header";
        return false;
    }
    size_t st = pos + 21;
    while (st < h.size() && (h[st] == ' ' || h[st] == '\t')) ++st;
    size_t en = h.find("\r\n", st);
    // значения берём из исходного заголовка: lower() только для поиска ключа
    std::string got = trim(head.substr(st, en == std::string::npos ? std::string::npos : en - st));
    if (got != expect) {
        c.err = "accept mismatch: " + got + " vs " + expect;
        return false;
    }
    return true;
}

// История станции: {"type":"history","data":[{t,p,c1,c2,temp,e,s},...]}
// ESP присылает её порциями по 50 точек сразу после подключения.
// Время в точках — uptime устройства, поэтому сдвиг считаем по последней точке,
// когда придёт первый live-кадр (тогда серия истории уже завершена).
void water_handle_history(const std::string& msg) {
    size_t pos = msg.find("\"data\":[");
    if (pos == std::string::npos) return;
    pos += 8;

    std::vector<WaterPoint> chunk;
    while (pos < msg.size()) {
        size_t open = msg.find('{', pos);
        if (open == std::string::npos) break;
        size_t close = msg.find('}', open);
        if (close == std::string::npos) break;
        std::string obj = msg.substr(open, close - open + 1);
        pos = close + 1;

        double t = 0, p = 0, c1 = 0, c2 = 0, temp = 0, e = 0, s = 0;
        if (!json_num(obj, "t", t)) continue;
        json_num(obj, "p", p);
        json_num(obj, "c1", c1);
        json_num(obj, "c2", c2);
        json_num(obj, "temp", temp);
        json_num(obj, "e", e);
        json_num(obj, "s", s);
        float ac1 = (float)std::fabs(c1);
        float ac2 = (float)std::fabs(c2);
        chunk.push_back(WaterPoint{(int64_t)t, (float)p, ac1, ac2, (float)temp,
                                   (uint8_t)e, (uint8_t)s,
                                   (float)p, (float)p, ac1, ac1, ac2, ac2});
    }
    if (chunk.empty()) return;

    std::lock_guard<std::mutex> lk(g_water.mtx);
    if (!g_water.hist_collecting) {
        g_water.hist_collecting = true;
        g_water.hist_raw.clear();
    }
    for (const auto& pt : chunk) g_water.hist_raw.push_back(pt);
    while (g_water.hist_raw.size() > 1600) g_water.hist_raw.pop_front();
}

void water_finish_history_locked(int64_t now) {
    if (!g_water.hist_collecting) return;
    g_water.hist_collecting = false;
    if (!g_water.hist_raw.empty()) {
        int64_t last_t = g_water.hist_raw.back().ts;
        int64_t offset = now - last_t;
        g_water.fast.clear();
        for (const auto& pt : g_water.hist_raw) {
            WaterPoint q = pt;
            q.ts = pt.ts + offset;
            g_water.fast.push_back(q);
        }
        while (g_water.fast.size() > 1500) g_water.fast.pop_front();
    }
    g_water.hist_raw.clear();
}

// ---------------------------------------------------------------------------
// Потребление воды: считаем по циклам насоса (ток > 1 A) и калибровке
// C = литры / (1/(P_to+1) - 1/(P_from+1)).
// ---------------------------------------------------------------------------
double water_caliber_factor();

struct UsagePoint {
    int64_t ts = 0;
    double  liters = 0;
    int     cycles = 0;
};

std::mutex g_usage_mtx;
std::deque<UsagePoint> g_usage_min;
std::deque<UsagePoint> g_usage_hour;
double g_usage_min_acc = 0, g_usage_hour_acc = 0;
int g_usage_min_cycles = 0, g_usage_hour_cycles = 0;
int64_t g_usage_min_bucket = 0, g_usage_hour_bucket = 0;
bool g_usage_pump = false;
double g_usage_p_start = 0;
double g_usage_last = 0;
int64_t g_usage_last_ts = 0;
int g_usage_cycles = 0;
double g_usage_total = 0;
double g_usage_flow = 0;
double g_usage_flow_p = 0;
int64_t g_usage_flow_ts = 0;

constexpr size_t kUsageMinSize = 120;    // 2 ч по минутам (для графика 1 ч)
constexpr size_t kUsageHourSize = 168;   // 7 дней по часам
constexpr const char* kUsagePath = "/etc/espapi/data/usage";
int64_t g_usage_last_save = 0;

void usage_push(std::deque<UsagePoint>& q, const UsagePoint& point, size_t cap) {
    q.push_back(point);
    while (q.size() > cap) q.pop_front();
}

void usage_add_locked(double liters, int64_t now) {
    g_usage_total += liters;
    g_usage_cycles++;
    g_usage_last = liters;
    g_usage_last_ts = now;
    g_usage_min_acc += liters;
    g_usage_hour_acc += liters;
    g_usage_min_cycles++;
    g_usage_hour_cycles++;
}

bool usage_save_locked() {
    std::string out = "v1\n";
    char line[160];
    std::snprintf(line, sizeof(line), "T|%.3f|%d|%.3f|%lld\n",
                  g_usage_total, g_usage_cycles, g_usage_last,
                  (long long)g_usage_last_ts);
    out += line;
    std::snprintf(line, sizeof(line), "H|%lld|%.3f|%d\n",
                  (long long)g_usage_hour_bucket, g_usage_hour_acc,
                  g_usage_hour_cycles);
    out += line;
    std::snprintf(line, sizeof(line), "M|%lld|%.3f|%d\n",
                  (long long)g_usage_min_bucket, g_usage_min_acc,
                  g_usage_min_cycles);
    out += line;
    for (const auto& p : g_usage_hour) {
        std::snprintf(line, sizeof(line), "h|%lld|%.3f|%d\n",
                      (long long)p.ts, p.liters, p.cycles);
        out += line;
    }
    for (const auto& p : g_usage_min) {
        std::snprintf(line, sizeof(line), "m|%lld|%.3f|%d\n",
                      (long long)p.ts, p.liters, p.cycles);
        out += line;
    }
    return atomic_write(kUsagePath, out, 0600, false);
}

void usage_load() {
    std::lock_guard<std::mutex> lk(g_usage_mtx);
    std::ifstream f(kUsagePath);
    if (!f) return;
    std::string line;
    std::getline(f, line);
    if (line != "v1") return;

    int64_t now = (int64_t)time(nullptr);
    int64_t hour_now = now / 3600;
    int64_t min_now = now / 60;
    while (std::getline(f, line)) {
        std::vector<std::string> p;
        size_t start = 0;
        for (;;) {
            size_t q = line.find('|', start);
            if (q == std::string::npos) {
                p.push_back(line.substr(start));
                break;
            }
            p.push_back(line.substr(start, q - start));
            start = q + 1;
        }
        if (p.size() < 4) continue;
        if (p[0] == "T" && p.size() >= 5) {
            g_usage_total = std::atof(p[1].c_str());
            g_usage_cycles = std::atoi(p[2].c_str());
            g_usage_last = std::atof(p[3].c_str());
            g_usage_last_ts = std::atoll(p[4].c_str());
        } else if (p[0] == "H") {
            int64_t bucket = std::atoll(p[1].c_str());
            if (bucket == hour_now) {
                g_usage_hour_bucket = bucket;
                g_usage_hour_acc = std::atof(p[2].c_str());
                g_usage_hour_cycles = std::atoi(p[3].c_str());
            }
        } else if (p[0] == "M") {
            int64_t bucket = std::atoll(p[1].c_str());
            if (bucket == min_now) {
                g_usage_min_bucket = bucket;
                g_usage_min_acc = std::atof(p[2].c_str());
                g_usage_min_cycles = std::atoi(p[3].c_str());
            }
        } else if (p[0] == "h") {
            int64_t ts = std::atoll(p[1].c_str());
            if (ts > 0 && ts <= now && ts / 3600 < hour_now &&
                ts >= now - 8 * 86400) {
                usage_push(g_usage_hour,
                           UsagePoint{ts, std::atof(p[2].c_str()), std::atoi(p[3].c_str())},
                           kUsageHourSize);
            }
        } else if (p[0] == "m") {
            int64_t ts = std::atoll(p[1].c_str());
            if (ts > 0 && ts <= now && ts / 60 < min_now &&
                ts >= now - 3 * 3600) {
                usage_push(g_usage_min,
                           UsagePoint{ts, std::atof(p[2].c_str()), std::atoi(p[3].c_str())},
                           kUsageMinSize);
            }
        }
    }
    g_usage_last_save = now;
}

void usage_update(double pressure, double current, int64_t now) {
    std::lock_guard<std::mutex> lk(g_usage_mtx);
    bool pump = current > 1.0;

    if (pump && !g_usage_pump) {
        g_usage_p_start = pressure;
        g_usage_pump = true;
    } else if (!pump && g_usage_pump) {
        g_usage_pump = false;
        double c = water_caliber_factor();
        double liters = c * (1.0 / (g_usage_p_start + 1.0) - 1.0 / (pressure + 1.0));
        if (liters > 0.01 && liters < 20.0) usage_add_locked(liters, now);
    }

    if (g_usage_flow_ts == 0) {
        g_usage_flow_p = pressure;
        g_usage_flow_ts = now;
    } else if (now - g_usage_flow_ts >= 5) {
        double dt = (double)(now - g_usage_flow_ts);
        double dp = pressure - g_usage_flow_p;
        if (!pump && dp < 0 && dt > 0) {
            double c = water_caliber_factor();
            g_usage_flow = c / ((pressure + 1.0) * (pressure + 1.0)) * (-dp / dt) * 60.0;
        } else {
            g_usage_flow = 0;
        }
        g_usage_flow_p = pressure;
        g_usage_flow_ts = now;
    }

    int64_t mb = now / 60;
    if (g_usage_min_bucket == 0) g_usage_min_bucket = mb;
    if (mb != g_usage_min_bucket) {
        usage_push(g_usage_min,
                   UsagePoint{g_usage_min_bucket * 60, g_usage_min_acc, g_usage_min_cycles},
                   kUsageMinSize);
        g_usage_min_acc = 0;
        g_usage_min_cycles = 0;
        g_usage_min_bucket = mb;
    }

    int64_t hb = now / 3600;
    if (g_usage_hour_bucket == 0) g_usage_hour_bucket = hb;
    if (hb != g_usage_hour_bucket) {
        usage_push(g_usage_hour,
                   UsagePoint{g_usage_hour_bucket * 3600, g_usage_hour_acc, g_usage_hour_cycles},
                   kUsageHourSize);
        g_usage_hour_acc = 0;
        g_usage_hour_cycles = 0;
        g_usage_hour_bucket = hb;
        g_usage_last_save = 0;   // сразу сохранить завершённый час
    }

    if (now - g_usage_last_save >= 300) {
        g_usage_last_save = now;
        if (!usage_save_locked())
            syslog(LOG_WARNING, "usage: save failed (total=%.2f cycles=%d)",
                   g_usage_total, g_usage_cycles);
    }
}

void usage_json(const std::string& range, std::string& out) {
    std::lock_guard<std::mutex> lk(g_usage_mtx);
    const std::deque<UsagePoint>* src = &g_usage_min;
    size_t limit = 60;
    int64_t bucket_sec = g_usage_min_bucket * 60;
    double partial = g_usage_min_acc;
    int partial_cycles = g_usage_min_cycles;
    if (range == "24h" || range == "7d") {
        src = &g_usage_hour;
        limit = range == "24h" ? 24 : 168;
        bucket_sec = g_usage_hour_bucket * 3600;
        partial = g_usage_hour_acc;
        partial_cycles = g_usage_hour_cycles;
    }

    size_t n = src->size();
    size_t start = n > limit ? n - limit : 0;

    double total = partial;
    int cycles = partial_cycles;
    for (size_t i = start; i < n; ++i) {
        total += (*src)[i].liters;
        cycles += (*src)[i].cycles;
    }

    char head[256];
    std::snprintf(head, sizeof(head),
                  "{\"ok\":true,\"range\":\"%s\",\"total\":%.2f,\"cycles\":%d,"
                  "\"flow\":%.2f,\"last\":%.2f,\"points\":[",
                  range.c_str(), total, cycles, g_usage_flow, g_usage_last);
    out = head;
    bool first = true;
    for (size_t i = start; i < n; ++i) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%s{\"t\":%lld,\"l\":%.2f,\"c\":%d}",
                      first ? "" : ",",
                      (long long)(*src)[i].ts, (*src)[i].liters, (*src)[i].cycles);
        out += buf;
        first = false;
    }
    if (bucket_sec != 0 && (n > start || partial > 0 || partial_cycles > 0)) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%s{\"t\":%lld,\"l\":%.2f,\"c\":%d}",
                      first ? "" : ",", (long long)bucket_sec, partial, partial_cycles);
        out += buf;
    }
    out += "]}";
}

void usage_state_json(std::string& out) {
    std::lock_guard<std::mutex> lk(g_usage_mtx);
    double day = g_usage_hour_acc;
    int day_cycles = g_usage_hour_cycles;
    size_t hn = g_usage_hour.size();
    size_t day_start = hn > 24 ? hn - 24 : 0;
    for (size_t i = day_start; i < hn; ++i) {
        day += g_usage_hour[i].liters;
        day_cycles += g_usage_hour[i].cycles;
    }

    double hour = g_usage_min_acc;
    int hour_cycles = g_usage_min_cycles;
    size_t n = g_usage_min.size();
    size_t hour_start = n > 60 ? n - 60 : 0;
    for (size_t i = hour_start; i < n; ++i) {
        hour += g_usage_min[i].liters;
        hour_cycles += g_usage_min[i].cycles;
    }

    char buf[320];
    std::snprintf(buf, sizeof(buf),
                  "{\"day\":%.2f,\"day_cycles\":%d,\"hour\":%.2f,\"hour_cycles\":%d,"
                  "\"flow\":%.2f,\"last\":%.2f,\"cycles\":%d,\"total\":%.1f}",
                  day, day_cycles, hour, hour_cycles, g_usage_flow, g_usage_last,
                  g_usage_cycles, g_usage_total);
    out = buf;
}

// ---------------------------------------------------------------------------
// Телеметрия ESP32: последнее напряжение батареи (делитель на ESP32).
// ---------------------------------------------------------------------------
struct BatteryState {
    std::string name;
    int mv = 0;
    int pct = 0;
    int rssi = 0;
    int64_t ts = 0;
    bool have = false;
};

std::mutex g_batt_mtx;
BatteryState g_batt;
constexpr const char* kBatteryPath = "/etc/espapi/data/battery";

void battery_save_locked() {
    if (!g_batt.have) return;
    char buf[320];
    std::snprintf(buf, sizeof(buf), "%s|%d|%d|%d|%lld\n",
                  g_batt.name.c_str(), g_batt.mv, g_batt.pct, g_batt.rssi,
                  (long long)g_batt.ts);
    atomic_write(kBatteryPath, buf, 0600, false);
}

void battery_load() {
    std::lock_guard<std::mutex> lk(g_batt_mtx);
    std::ifstream f(kBatteryPath);
    if (!f) return;
    std::string line;
    if (!std::getline(f, line)) return;
    std::vector<std::string> p;
    size_t start = 0;
    for (;;) {
        size_t q = line.find('|', start);
        if (q == std::string::npos) {
            p.push_back(line.substr(start));
            break;
        }
        p.push_back(line.substr(start, q - start));
        start = q + 1;
    }
    if (p.size() < 5) return;
    g_batt.name = p[0].substr(0, 40);
    g_batt.mv = std::atoi(p[1].c_str());
    g_batt.pct = std::atoi(p[2].c_str());
    g_batt.rssi = std::atoi(p[3].c_str());
    g_batt.ts = std::atoll(p[4].c_str());
    g_batt.have = g_batt.mv > 0 && g_batt.ts > 0;
}

void battery_json(std::string& out) {
    std::lock_guard<std::mutex> lk(g_batt_mtx);
    int64_t now = (int64_t)time(nullptr);
    int64_t age = g_batt.have ? now - g_batt.ts : -1;
    bool online = g_batt.have && age >= 0 && age <= 900;
    char buf[384];
    std::snprintf(buf, sizeof(buf),
                  "{\"ok\":true,\"present\":%s,\"name\":\"%s\",\"mv\":%d,"
                  "\"pct\":%d,\"rssi\":%d,\"ts\":%lld,\"age\":%lld,\"online\":%s}",
                  g_batt.have ? "true" : "false", json_escape(g_batt.name).c_str(),
                  g_batt.mv, g_batt.pct, g_batt.rssi,
                  (long long)g_batt.ts, (long long)age, online ? "true" : "false");
    out = buf;
}

void water_handle_message(const std::string& msg) {
    std::string type;
    if (!json_str(msg, "type", type)) return;
    int64_t now = (int64_t)::time(nullptr);

    if (type == "log") {
        std::string cat, text;
        json_str(msg, "category", cat);
        json_str(msg, "message", text);
        if (text.size() > 300) text.resize(300);
        std::string rec = "{\"c\":\"" + json_escape(cat) + "\",\"m\":\"" +
                          json_escape(text) + "\",\"t\":" + std::to_string((long long)now) + "}";
        std::lock_guard<std::mutex> lk(g_water.mtx);
        g_water.logs.push_back(rec);
        while (g_water.logs.size() > kWaterLogSize) g_water.logs.pop_front();
        return;
    }

    if (type == "history") {
        water_handle_history(msg);
        return;
    }

    if (type != "telemetry") return;

    double p = 0, c1 = 0, c2 = 0, temp = 0, e = 0, s = 0;
    double p1c = 0, p1a = 0, p2c = 0, p2a = 0, t1 = 0, t2 = 0, tmax = 0, pon = 0, poff = 0;
    bool online = false;

    json_num(msg, "p", p);
    json_num(msg, "c1", c1);
    json_num(msg, "c2", c2);
    json_num(msg, "temp", temp);
    json_num(msg, "e", e);
    json_num(msg, "status", s);
    json_num(msg, "p1c", p1c);
    json_num(msg, "p1a", p1a);
    json_num(msg, "p2c", p2c);
    json_num(msg, "p2a", p2a);
    json_num(msg, "t1", t1);
    json_num(msg, "t2", t2);
    json_num(msg, "tmax", tmax);
    json_num(msg, "pon", pon);
    json_num(msg, "poff", poff);
    json_bool(msg, "online", online);

    std::lock_guard<std::mutex> lk(g_water.mtx);
    water_finish_history_locked(now);
    g_water.have = true;
    g_water.last_frame = now;
    g_water.p = (float)p;
    g_water.c1 = (float)c1;
    g_water.c2 = (float)c2;
    g_water.temp = (float)temp;
    g_water.e = (uint8_t)e;
    g_water.s = (uint8_t)s;
    g_water.online = online;
    g_water.p1c = (int)p1c;
    g_water.p1a = (int)p1a;
    g_water.p2c = (int)p2c;
    g_water.p2a = (int)p2a;
    g_water.t1 = (uint32_t)t1;
    g_water.t2 = (uint32_t)t2;
    g_water.tmax = (uint32_t)tmax;
    if (pon > 0 || poff > 0) {
        g_water.pon = (float)pon;
        g_water.poff = (float)poff;
        g_water.have_settings = true;
    }

    usage_update(p, std::fabs(c1), now);

    float ac1 = (float)std::fabs(c1);
    float ac2 = (float)std::fabs(c2);

    water_push(g_water.fast,
               WaterPoint{now, (float)p, ac1, ac2, (float)temp, (uint8_t)e, (uint8_t)s,
                          (float)p, (float)p, ac1, ac1, ac2, ac2},
               1500);

    if (g_water.raw_ts == 0 || now - g_water.raw_ts >= 10) {
        water_push(g_water.raw, WaterPoint{now, (float)p, ac1, ac2, (float)temp,
                                           (uint8_t)e, (uint8_t)s,
                                           (float)p, (float)p, ac1, ac1, ac2, ac2},
                   kWaterRawSize);
        g_water.raw_ts = now;
    }

    if (g_water.cnt == 0) {
        g_water.p_min = g_water.p_max = (float)p;
        g_water.c1_min = g_water.c1_max = ac1;
        g_water.c2_min = g_water.c2_max = ac2;
    } else {
        if (p < g_water.p_min) g_water.p_min = (float)p;
        if (p > g_water.p_max) g_water.p_max = (float)p;
        if (ac1 < g_water.c1_min) g_water.c1_min = ac1;
        if (ac1 > g_water.c1_max) g_water.c1_max = ac1;
        if (ac2 < g_water.c2_min) g_water.c2_min = ac2;
        if (ac2 > g_water.c2_max) g_water.c2_max = ac2;
    }

    g_water.sum_p += p;
    g_water.sum_c1 += ac1;
    g_water.sum_c2 += ac2;
    g_water.sum_t += temp;
    g_water.cnt++;

    int64_t mb = now / 60;
    if (g_water.min_bucket == 0) g_water.min_bucket = mb;
    if (mb != g_water.min_bucket) {
        if (g_water.cnt > 0) {
            double n = (double)g_water.cnt;
            WaterPoint pt{(int64_t)g_water.min_bucket * 60,
                          (float)(g_water.sum_p / n), (float)(g_water.sum_c1 / n),
                          (float)(g_water.sum_c2 / n), (float)(g_water.sum_t / n),
                          (uint8_t)e, (uint8_t)s,
                          g_water.p_min, g_water.p_max,
                          g_water.c1_min, g_water.c1_max,
                          g_water.c2_min, g_water.c2_max};
            water_push(g_water.mins, pt, kWaterMinSize);

            if (g_water.h_cnt == 0) {
                g_water.h_p_min = pt.p_min;
                g_water.h_p_max = pt.p_max;
                g_water.h_c1_min = pt.c1_min;
                g_water.h_c1_max = pt.c1_max;
                g_water.h_c2_min = pt.c2_min;
                g_water.h_c2_max = pt.c2_max;
            } else {
                if (pt.p_min < g_water.h_p_min) g_water.h_p_min = pt.p_min;
                if (pt.p_max > g_water.h_p_max) g_water.h_p_max = pt.p_max;
                if (pt.c1_min < g_water.h_c1_min) g_water.h_c1_min = pt.c1_min;
                if (pt.c1_max > g_water.h_c1_max) g_water.h_c1_max = pt.c1_max;
                if (pt.c2_min < g_water.h_c2_min) g_water.h_c2_min = pt.c2_min;
                if (pt.c2_max > g_water.h_c2_max) g_water.h_c2_max = pt.c2_max;
            }

            g_water.h_sum_p += pt.p;
            g_water.h_sum_c1 += pt.c1;
            g_water.h_sum_c2 += pt.c2;
            g_water.h_sum_t += pt.temp;
            g_water.h_e = pt.e;
            g_water.h_s = pt.s;
            g_water.h_cnt++;
        }
        g_water.min_bucket = mb;
        g_water.sum_p = g_water.sum_c1 = g_water.sum_c2 = g_water.sum_t = 0;
        g_water.cnt = 0;
    }

    int64_t hb = now / 3600;
    if (g_water.hour_bucket == 0) g_water.hour_bucket = hb;
    if (hb != g_water.hour_bucket) {
        if (g_water.h_cnt > 0) {
            double n = (double)g_water.h_cnt;
            WaterPoint pt{(int64_t)g_water.hour_bucket * 3600,
                          (float)(g_water.h_sum_p / n), (float)(g_water.h_sum_c1 / n),
                          (float)(g_water.h_sum_c2 / n), (float)(g_water.h_sum_t / n),
                          g_water.h_e, g_water.h_s,
                          g_water.h_p_min, g_water.h_p_max,
                          g_water.h_c1_min, g_water.h_c1_max,
                          g_water.h_c2_min, g_water.h_c2_max};
            water_push(g_water.hours, pt, kWaterHourSize);
        }
        g_water.hour_bucket = hb;
        g_water.h_sum_p = g_water.h_sum_c1 = g_water.h_sum_c2 = g_water.h_sum_t = 0;
        g_water.h_cnt = 0;
    }
}

int64_t mono_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

void water_sleep(int seconds) {
    for (int i = 0; i < seconds * 10 && !g_stop.load(); ++i) {
        ::usleep(100000);
    }
}

void water_thread() {
    syslog(LOG_INFO, "water: poller thread started");
    int backoff = 1;
    int64_t last_warn = 0;
    while (!g_stop.load()) {
        WaterConn c;
        c.fd = connect_tcp_timeout(kWaterHost, kWaterPort, 3000);
        if (c.fd < 0) {
            if ((int64_t)::time(nullptr) - last_warn > 300) {
                last_warn = (int64_t)::time(nullptr);
                syslog(LOG_WARNING, "water: connect %s:%d failed: %s", kWaterHost, kWaterPort,
                       std::strerror(errno));
            }
            water_sleep(backoff);
            backoff = std::min(30, backoff * 2);
            continue;
        }
        if (!water_handshake(c)) {
            if ((int64_t)::time(nullptr) - last_warn > 300) {
                last_warn = (int64_t)::time(nullptr);
                syslog(LOG_WARNING, "water: handshake with %s:%d failed (%s)", kWaterHost,
                       kWaterPort, c.err.c_str());
            }
            ::close(c.fd);
            water_sleep(backoff);
            backoff = std::min(30, backoff * 2);
            continue;
        }

        timeval tv{};
        tv.tv_sec = 2;
        ::setsockopt(c.fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(c.fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        {
            std::lock_guard<std::mutex> lk(g_water.mtx);
            g_water.link = true;
            g_water.link_since = (int64_t)::time(nullptr);
            g_water.reconnects++;
            // история придёт заново с этого подключения
            g_water.hist_collecting = false;
            g_water.hist_raw.clear();
        }
        backoff = 1;
        int64_t last_rx = mono_ms();

        bool alive = true;
        while (alive && !g_stop.load()) {
            for (;;) {
                std::string cmd;
                {
                    std::lock_guard<std::mutex> lk(g_water.mtx);
                    if (g_water.outbox.empty()) break;
                    cmd = g_water.outbox.front();
                    g_water.outbox.pop_front();
                }
                if (!water_send_frame(c, 0x1, cmd)) { alive = false; break; }
            }
            if (!alive) break;

            pollfd pfd{c.fd, POLLIN, 0};
            int pr = ::poll(&pfd, 1, 300);
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (pr == 0) {
                if (mono_ms() - last_rx > 25000) break;
                continue;
            }
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) break;
            if (!(pfd.revents & POLLIN)) continue;

            uint8_t op = 0;
            std::string payload;
            if (!water_read_frame(c, op, payload)) break;
            last_rx = mono_ms();
            if (op == 0x9) {
                if (!water_send_frame(c, 0xA, payload)) break;
            } else if (op == 0x8) {
                break;
            } else if (op == 0x1) {
                water_handle_message(payload);
            }
        }

        {
            std::lock_guard<std::mutex> lk(g_water.mtx);
            g_water.link = false;
        }
        ::close(c.fd);
        if (!g_stop.load()) water_sleep(backoff);
        backoff = std::min(30, backoff * 2);
    }
}

void water_state_json(std::string& out, bool can_control) {
    std::lock_guard<std::mutex> lk(g_water.mtx);
    int64_t now = (int64_t)::time(nullptr);
    out = "{\"ok\":true,\"link\":";
    out += g_water.link ? "true" : "false";
    out += ",\"reconnects\":" + std::to_string(g_water.reconnects);
    out += ",\"age\":";
    out += std::to_string(g_water.last_frame ? (long long)(now - g_water.last_frame) : -1);
    out += ",\"can_control\":";
    out += can_control ? "true" : "false";

    if (g_water.have) {
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      ",\"t\":{\"p\":%.2f,\"c1\":%.3f,\"c2\":%.3f,\"temp\":%.1f,"
                      "\"e\":%u,\"s\":%u,\"online\":%s,"
                      "\"p1c\":%d,\"p1a\":%d,\"p2c\":%d,\"p2a\":%d,"
                      "\"t1\":%u,\"t2\":%u,"
                      "\"pon\":%.2f,\"poff\":%.2f,\"have_settings\":%s}",
                      g_water.p, g_water.c1, g_water.c2, g_water.temp,
                      (unsigned)g_water.e, (unsigned)g_water.s,
                      g_water.online ? "true" : "false",
                      g_water.p1c, g_water.p1a, g_water.p2c, g_water.p2a,
                      (unsigned)g_water.t1, (unsigned)g_water.t2,
                      g_water.pon, g_water.poff,
                      g_water.have_settings ? "true" : "false");
        out += buf;
    }

    std::string usage;
    usage_state_json(usage);
    out += ",\"usage\":" + usage;
    out += "}";
}

void water_logs_json(int limit, std::string& out) {
    std::lock_guard<std::mutex> lk(g_water.mtx);
    size_t total = g_water.logs.size();
    size_t start = total > (size_t)limit ? total - (size_t)limit : 0;
    out = "{\"ok\":true,\"logs\":[";
    bool first = true;
    for (size_t i = start; i < total; ++i) {
        if (!first) out += ",";
        first = false;
        out += g_water.logs[i];
    }
    out += "]}";
}

void water_history_json(const std::string& range, std::string& out) {
    std::lock_guard<std::mutex> lk(g_water.mtx);
    const std::deque<WaterPoint>* src = &g_water.raw;
    size_t max_points = 240;
    if (range == "5m") {
        src = &g_water.fast;
        max_points = 300;
    } else if (range == "24h") {
        src = &g_water.mins;
    } else if (range == "7d") {
        src = &g_water.hours;
    }
    size_t n = src->size();
    out = "{\"ok\":true,\"range\":\"" + range + "\",\"points\":[";
    size_t step = (n + max_points - 1) / max_points;
    if (step == 0) step = 1;

    // Сжимаем по buckets, сохраняя min/max и пики тока. Просто брать
    // каждую N-ю точку нельзя: одиночный пусковой пик теряется.
    std::vector<WaterPoint> buckets;
    buckets.reserve((n + step - 1) / step);
    size_t end = n;
    while (end > 0) {
        size_t start = end > step ? end - step : 0;
        WaterPoint agg;
        agg.ts = (*src)[end - 1].ts;
        agg.e = (*src)[end - 1].e;
        agg.s = (*src)[end - 1].s;
        agg.p_min = 1e30f; agg.p_max = -1e30f;
        agg.c1_min = 1e30f; agg.c1_max = -1e30f;
        agg.c2_min = 1e30f; agg.c2_max = -1e30f;

        double sp = 0, sc1 = 0, sc2 = 0, st = 0;
        size_t cnt = 0;
        for (size_t i = start; i < end; ++i) {
            const WaterPoint& pt = (*src)[i];
            sp += pt.p; sc1 += pt.c1; sc2 += pt.c2; st += pt.temp;
            if (pt.p_min < agg.p_min) agg.p_min = pt.p_min;
            if (pt.p_max > agg.p_max) agg.p_max = pt.p_max;
            if (pt.c1_min < agg.c1_min) agg.c1_min = pt.c1_min;
            if (pt.c1_max > agg.c1_max) agg.c1_max = pt.c1_max;
            if (pt.c2_min < agg.c2_min) agg.c2_min = pt.c2_min;
            if (pt.c2_max > agg.c2_max) agg.c2_max = pt.c2_max;
            cnt++;
        }
        if (cnt > 0) {
            double d = (double)cnt;
            agg.p = (float)(sp / d);
            agg.c1 = (float)(sc1 / d);
            agg.c2 = (float)(sc2 / d);
            agg.temp = (float)(st / d);
        }
        buckets.push_back(agg);
        end = start;
    }

    bool first = true;
    for (auto it = buckets.rbegin(); it != buckets.rend(); ++it) {
        const WaterPoint& pt = *it;
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "[%lld,%.2f,%.3f,%.3f,%.1f,%u,%u,%.2f,%.2f,%.3f,%.3f,%.3f,%.3f]",
                      (long long)pt.ts, pt.p, pt.c1, pt.c2, pt.temp,
                      (unsigned)pt.e, (unsigned)pt.s,
                      pt.p_min, pt.p_max,
                      pt.c1_min, pt.c1_max,
                      pt.c2_min, pt.c2_max);
        if (!first) out += ",";
        first = false;
        out += buf;
    }
    out += "]}";
}

bool water_enqueue(const std::string& cmd) {
    std::lock_guard<std::mutex> lk(g_water.mtx);
    if (g_water.outbox.size() >= 16) return false;
    g_water.outbox.push_back(cmd);
    return true;
}

bool water_is_online() {
    std::lock_guard<std::mutex> lk(g_water.mtx);
    if (!g_water.link) return false;
    return g_water.last_frame &&
           (::time(nullptr) - g_water.last_frame) < 10;
}

// ---------------------------------------------------------------------------
// глобальные настройки (сейчас — координаты для расчёта светового дня)
// ---------------------------------------------------------------------------
struct GlobalSettings {
    double lat = 44.1517;      // Георгиевск, Ставропольский край
    double lon = 43.4731;
    std::string city = "Георгиевск";
    // калибровка расхода: при падении cal_from -> cal_to выходит cal_liters
    double cal_from = 2.78;
    double cal_to = 2.20;
    double cal_liters = 1.10;
};

std::mutex g_set_mtx;
GlobalSettings g_settings;

void settings_load() {
    std::lock_guard<std::mutex> lk(g_set_mtx);
    std::ifstream f(kSettingsPath);
    if (!f) return;
    std::string line;
    std::getline(f, line);
    std::vector<std::string> p;
    size_t start = 0;
    for (;;) {
        size_t q = line.find('|', start);
        if (q == std::string::npos) {
            p.push_back(line.substr(start));
            break;
        }
        p.push_back(line.substr(start, q - start));
        start = q + 1;
    }
    if (p.size() >= 2) {
        double lat = std::atof(p[0].c_str());
        double lon = std::atof(p[1].c_str());
        if (lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180) {
            g_settings.lat = lat;
            g_settings.lon = lon;
        }
    }
    if (p.size() >= 3 && !p[2].empty()) g_settings.city = p[2].substr(0, 60);
    if (p.size() >= 6) {
        double from = std::atof(p[3].c_str());
        double to = std::atof(p[4].c_str());
        double liters = std::atof(p[5].c_str());
        if (from > to && to > 0 && liters > 0) {
            g_settings.cal_from = from;
            g_settings.cal_to = to;
            g_settings.cal_liters = liters;
        }
    }
}

void settings_save_locked() {
    std::string data = std::to_string(g_settings.lat) + "|" +
                       std::to_string(g_settings.lon) + "|" + g_settings.city + "|" +
                       std::to_string(g_settings.cal_from) + "|" +
                       std::to_string(g_settings.cal_to) + "|" +
                       std::to_string(g_settings.cal_liters) + "\n";
    atomic_write(kSettingsPath, data, 0600, false);
}

// C = литры / (1/(P_to+1) - 1/(P_from+1)), л·бар
double water_caliber_factor() {
    std::lock_guard<std::mutex> lk(g_set_mtx);
    double from = g_settings.cal_from;
    double to = g_settings.cal_to;
    double liters = g_settings.cal_liters;
    if (from <= to || to <= 0 || liters <= 0) return 22.9;
    double denom = 1.0 / (to + 1.0) - 1.0 / (from + 1.0);
    if (denom <= 0.0001) return 22.9;
    return liters / denom;
}

// ---------------------------------------------------------------------------
// Relay Unit: реестр ESP8266-плат с реле (несколько каналов на плату).
// Файл /etc/espapi/data/relays, формат:
//   r1|Имя|192.0.2.180|80|1
//   rule|r1|1|1,2,3,4,5|08:00|20:00
// ---------------------------------------------------------------------------
struct RelayRule {
    int         ch = 1;
    std::string days;      // "1,2,3" (1 = Пн ... 7 = Вс)
    std::string on;        // "08:00" для фиксированного включения
    std::string off;       // "20:00" для фиксированного выключения
    int         on_mode = 0;   // 0 = время, 1 = солнце
    int         on_anchor = 0; // 0 = восход, 1 = закат
    int         on_offset = 0;
    int         off_mode = 0;
    int         off_anchor = 0;
    int         off_offset = 0;
};

struct SunClock {
    int  sunrise = 0;
    int  sunset = 0;
    bool valid = false;
};

// NOAA-приближение: восход/закат в минутах локального времени.
SunClock sun_times(time_t now, double lat, double lon) {
    SunClock result;
    struct tm tmv {};
    localtime_r(&now, &tmv);
    int day = tmv.tm_yday + 1;
    const double pi = 3.14159265358979323846;
    double gamma = (2 * pi / 365.0) * (day - 1 + 0.5);
    double eqtime = 229.18 * (
        0.000075 +
        0.001868 * std::cos(gamma) -
        0.032077 * std::sin(gamma) -
        0.014615 * std::cos(2 * gamma) -
        0.040849 * std::sin(2 * gamma));
    double decl =
        0.006918 -
        0.399912 * std::cos(gamma) +
        0.070257 * std::sin(gamma) -
        0.006758 * std::cos(2 * gamma) +
        0.000907 * std::sin(2 * gamma) -
        0.002697 * std::cos(3 * gamma) +
        0.00148 * std::sin(3 * gamma);
    double lat_rad = lat * pi / 180.0;
    double cos_ha = std::cos(90.833 * pi / 180.0) /
                        (std::cos(lat_rad) * std::cos(decl)) -
                    std::tan(lat_rad) * std::tan(decl);
    if (cos_ha > 1 || cos_ha < -1) return result;

    double ha = std::acos(cos_ha) * 180.0 / pi;
    double sunrise_utc = 720.0 - 4.0 * (lon + ha) - eqtime;
    double sunset_utc = 720.0 - 4.0 * (lon - ha) - eqtime;
    int tz_min = (int)(tmv.tm_gmtoff / 60);

    auto norm = [](double value) {
        long v = (long)std::llround(value) % 1440;
        if (v < 0) v += 1440;
        return (int)v;
    };
    result.sunrise = norm(sunrise_utc + tz_min);
    result.sunset = norm(sunset_utc + tz_min);
    result.valid = true;
    return result;
}

struct RelayUnit {
    std::string id;
    std::string name;
    std::string host;
    int         port = 80;
    int         channels = 1;
    std::vector<RelayRule> rules;
    std::map<int, bool>    sched;   // канал -> работает ли по графику (нет записи = да)
};

std::mutex g_relay_mtx;
std::vector<RelayUnit> g_relays;

std::string relay_clean(const std::string& value, size_t maxlen) {
    std::string out;
    for (char c : value) {
        if (c == '|' || c == '\n' || c == '\r' || c == '\t') {
            out += ' ';
        } else {
            out += c;
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    if (out.size() > maxlen) out.resize(maxlen);
    return out;
}

bool relay_valid_host(const std::string& host) {
    if (host.empty() || host.size() > 64) return false;
    for (char c : host) {
        if (!(std::isalnum((unsigned char)c) || c == '.' || c == '-')) return false;
    }
    return true;
}

void relays_load_locked() {
    g_relays.clear();
    std::ifstream f(kRelaysPath);
    if (!f) return;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> p;
        size_t start = 0;
        for (;;) {
            size_t q = line.find('|', start);
            if (q == std::string::npos) {
                p.push_back(line.substr(start));
                break;
            }
            p.push_back(line.substr(start, q - start));
            start = q + 1;
        }
        if (p.size() < 5) continue;

        if (p[0] == "rule") {
            if (p.size() < 6) continue;
            for (auto& unit : g_relays) {
                if (unit.id != p[1]) continue;
                RelayRule rule;
                rule.ch = std::atoi(p[2].c_str());
                rule.days = p[3];
                rule.on = p[4];
                rule.off = p[5];
                if (p.size() >= 12) {
                    rule.on_mode = std::atoi(p[6].c_str());
                    rule.on_anchor = std::atoi(p[7].c_str());
                    rule.on_offset = std::atoi(p[8].c_str());
                    rule.off_mode = std::atoi(p[9].c_str());
                    rule.off_anchor = std::atoi(p[10].c_str());
                    rule.off_offset = std::atoi(p[11].c_str());
                } else if (p.size() >= 10) {
                    int mode = std::atoi(p[6].c_str());
                    int anchor = std::atoi(p[7].c_str());
                    int offset = std::atoi(p[8].c_str());
                    int duration = std::atoi(p[9].c_str());
                    if (duration < 5 || duration > 720) duration = 60;
                    if (mode == 1) {
                        int half = duration / 2;
                        rule.on_mode = 1;
                        rule.off_mode = 1;
                        rule.on_anchor = anchor == 1 ? 1 : 0;
                        rule.off_anchor = rule.on_anchor;
                        rule.on_offset = offset - half;
                        rule.off_offset = offset + (duration - half);
                        rule.on = "00:00";
                        rule.off = "00:00";
                    } else {
                        rule.on_mode = 0;
                        rule.off_mode = 0;
                    }
                }
                if (rule.on_mode < 0 || rule.on_mode > 1) rule.on_mode = 0;
                if (rule.off_mode < 0 || rule.off_mode > 1) rule.off_mode = 0;
                if (rule.on_anchor < 0 || rule.on_anchor > 1) rule.on_anchor = 0;
                if (rule.off_anchor < 0 || rule.off_anchor > 1) rule.off_anchor = 0;
                if (rule.on_offset < -720) rule.on_offset = -720;
                if (rule.on_offset > 720) rule.on_offset = 720;
                if (rule.off_offset < -720) rule.off_offset = -720;
                if (rule.off_offset > 720) rule.off_offset = 720;
                unit.rules.push_back(rule);
                break;
            }
            continue;
        }

        if (p[0] == "sched") {
            if (p.size() < 4) continue;
            for (auto& unit : g_relays) {
                if (unit.id != p[1]) continue;
                unit.sched[std::atoi(p[2].c_str())] = (p[3] != "0");
                break;
            }
            continue;
        }

        RelayUnit unit;
        unit.id = p[0];
        unit.name = p[1];
        unit.host = p[2];
        unit.port = std::atoi(p[3].c_str());
        unit.channels = std::atoi(p[4].c_str());
        if (unit.port <= 0 || unit.port > 65535) unit.port = 80;
        if (unit.channels < 1 || unit.channels > 16) unit.channels = 1;
        g_relays.push_back(unit);
    }
}

void relays_save_locked() {
    std::string data;
    for (const auto& unit : g_relays) {
        data += unit.id + "|" + relay_clean(unit.name, 40) + "|" + unit.host + "|" +
                std::to_string(unit.port) + "|" + std::to_string(unit.channels) + "\n";
    }
    for (const auto& unit : g_relays) {
        for (const auto& rule : unit.rules) {
            data += "rule|" + unit.id + "|" + std::to_string(rule.ch) + "|" +
                    rule.days + "|" + rule.on + "|" + rule.off + "|" +
                    std::to_string(rule.on_mode) + "|" + std::to_string(rule.on_anchor) + "|" +
                    std::to_string(rule.on_offset) + "|" + std::to_string(rule.off_mode) + "|" +
                    std::to_string(rule.off_anchor) + "|" + std::to_string(rule.off_offset) + "\n";
        }
        for (const auto& item : unit.sched) {
            data += "sched|" + unit.id + "|" + std::to_string(item.first) + "|" +
                    (item.second ? "1" : "0") + "\n";
        }
    }
    atomic_write(kRelaysPath, data, 0600, false);
}

void relays_load() {
    std::lock_guard<std::mutex> lk(g_relay_mtx);
    relays_load_locked();
}

std::string relay_next_id_locked() {
    int max_n = 0;
    for (const auto& unit : g_relays) {
        if (unit.id.size() > 1 && unit.id[0] == 'r') {
            int n = std::atoi(unit.id.c_str() + 1);
            if (n > max_n) max_n = n;
        }
    }
    return "r" + std::to_string(max_n + 1);
}

RelayUnit* relay_find_locked(const std::string& id) {
    for (auto& unit : g_relays) {
        if (unit.id == id) return &unit;
    }
    return nullptr;
}

bool relay_http(const std::string& host, int port, const std::string& path, std::string& body) {
    int fd = connect_tcp_timeout(host.c_str(), port, 1200);
    if (fd < 0) return false;

    int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    const int64_t deadline = mono_ms() + 1500;
    std::string req = "GET " + path + " HTTP/1.0\r\nHost: " + host +
                      "\r\nConnection: close\r\n\r\n";

    bool ok = true;
    size_t off = 0;
    while (off < req.size()) {
        int64_t left = deadline - mono_ms();
        if (left <= 0) { ok = false; break; }
        pollfd pfd{fd, POLLOUT, 0};
        int pr = ::poll(&pfd, 1, (int)left);
        if (pr <= 0) { ok = false; break; }
        ssize_t n = ::send(fd, req.data() + off, req.size() - off, 0);
        if (n <= 0) { ok = false; break; }
        off += (size_t)n;
    }

    body.clear();
    if (ok) {
        char buf[512];
        for (;;) {
            int64_t left = deadline - mono_ms();
            if (left <= 0) break;
            pollfd pfd{fd, POLLIN, 0};
            int pr = ::poll(&pfd, 1, (int)left);
            if (pr <= 0) break;
            ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            body.append(buf, (size_t)n);
            if (body.size() > 8192) break;
        }
    }
    ::close(fd);
    if (!ok) return false;
    size_t split = body.find("\r\n\r\n");
    if (split == std::string::npos) return false;
    std::string head = body.substr(0, split);
    body = body.substr(split + 4);
    return head.find(" 200 ") != std::string::npos;
}

bool relay_can_view(const std::string& perms, const std::string& id) {
    return has_perm(perms, "relays") ||
           has_perm(perms, ("relay_" + id).c_str()) ||
           has_perm(perms, ("relay_" + id + "_ctl").c_str());
}

bool relay_can_control(const std::string& perms, const std::string& id) {
    return has_perm(perms, "relays") ||
           has_perm(perms, ("relay_" + id + "_ctl").c_str());
}

int64_t relay_manual_until(const std::string& key);

void relays_json(std::string& out, const std::string& perms) {
    std::lock_guard<std::mutex> lk(g_relay_mtx);
    bool admin = has_perm(perms, "relays");
    out = "{\"ok\":true,\"admin\":";
    out += admin ? "true" : "false";
    out += ",\"relays\":[";
    bool first_unit = true;
    for (const auto& unit : g_relays) {
        if (!relay_can_view(perms, unit.id)) continue;
        if (!first_unit) out += ",";
        first_unit = false;
        out += "{\"id\":\"" + json_escape(unit.id) +
               "\",\"name\":\"" + json_escape(unit.name) +
               "\",\"host\":\"" + json_escape(unit.host) +
               "\",\"port\":" + std::to_string(unit.port) +
               ",\"channels\":" + std::to_string(unit.channels) +
               ",\"can_control\":" + (relay_can_control(perms, unit.id) ? "true" : "false") +
               ",\"schedules\":[";
        for (int ch = 1; ch <= unit.channels; ++ch) {
            if (ch > 1) out += ",";
            auto it = unit.sched.find(ch);
            bool enabled = it == unit.sched.end() ? true : it->second;
            out += "{\"ch\":" + std::to_string(ch) +
                   ",\"enabled\":" + (enabled ? "true" : "false") + "}";
        }
        out += "],\"manual\":[";
        for (int ch = 1; ch <= unit.channels; ++ch) {
            if (ch > 1) out += ",";
            out += "{\"ch\":" + std::to_string(ch) +
                   ",\"until\":" +
                   std::to_string((long long)relay_manual_until(
                       unit.id + "#" + std::to_string(ch))) + "}";
        }
        out += "],\"rules\":[";
        bool first_rule = true;
        for (const auto& rule : unit.rules) {
            if (!first_rule) out += ",";
            first_rule = false;
            out += "{\"ch\":" + std::to_string(rule.ch) +
                   ",\"days\":\"" + json_escape(rule.days) +
                   "\",\"on\":\"" + json_escape(rule.on) +
                   "\",\"off\":\"" + json_escape(rule.off) +
                   "\",\"on_mode\":" + std::to_string(rule.on_mode) +
                   ",\"on_anchor\":" + std::to_string(rule.on_anchor) +
                   ",\"on_offset\":" + std::to_string(rule.on_offset) +
                   ",\"off_mode\":" + std::to_string(rule.off_mode) +
                   ",\"off_anchor\":" + std::to_string(rule.off_anchor) +
                   ",\"off_offset\":" + std::to_string(rule.off_offset) + "}";
        }
        out += "]}";
    }
    out += "]}";
}

int relay_parse_hhmm(const std::string& value) {
    size_t colon = value.find(':');
    if (colon == std::string::npos) return -1;
    int h = std::atoi(value.substr(0, colon).c_str());
    int m = std::atoi(value.substr(colon + 1).c_str());
    if (h < 0 || h > 23 || m < 0 || m > 59) return -1;
    return h * 60 + m;
}

bool relay_days_has(const std::string& days, int weekday) {
    size_t pos = 0;
    while (pos <= days.size()) {
        size_t comma = days.find(',', pos);
        std::string part = days.substr(pos, comma == std::string::npos
                                                ? std::string::npos : comma - pos);
        if (std::atoi(part.c_str()) == weekday) return true;
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return false;
}

std::string relay_rule_parse_query(const std::string& query, int ch, RelayRule& rule) {
    rule = RelayRule();
    rule.ch = ch;
    rule.days = query_param(query, "days");
    if (rule.days.empty()) return "days_required";
    for (char c : rule.days) {
        if (!std::isdigit((unsigned char)c) && c != ',') return "bad_days";
    }

    std::string on_mode_s = query_param(query, "on_mode");
    std::string off_mode_s = query_param(query, "off_mode");
    if (!on_mode_s.empty() || !off_mode_s.empty()) {
        rule.on_mode = on_mode_s == "sun" ? 1 : 0;
        rule.off_mode = off_mode_s == "sun" ? 1 : 0;
        rule.on_anchor = query_param(query, "on_anchor") == "sunset" ? 1 : 0;
        rule.off_anchor = query_param(query, "off_anchor") == "sunset" ? 1 : 0;
        rule.on_offset = std::atoi(query_param(query, "on_offset").c_str());
        rule.off_offset = std::atoi(query_param(query, "off_offset").c_str());
        rule.on = query_param(query, "on");
        rule.off = query_param(query, "off");
    } else {
        // обратная совместимость: старый режим "центр + длительность"
        int mode = query_param(query, "mode") == "sun" ? 1 : 0;
        int anchor = query_param(query, "anchor") == "sunset" ? 1 : 0;
        int offset = std::atoi(query_param(query, "offset").c_str());
        int duration = std::atoi(query_param(query, "duration").c_str());
        rule.on = query_param(query, "on");
        rule.off = query_param(query, "off");
        if (mode == 0) {
            rule.on_mode = 0;
            rule.off_mode = 0;
        } else {
            if (duration < 5) duration = 5;
            if (duration > 720) duration = 720;
            int half = duration / 2;
            rule.on_mode = 1;
            rule.off_mode = 1;
            rule.on_anchor = anchor == 1 ? 1 : 0;
            rule.off_anchor = rule.on_anchor;
            rule.on_offset = offset - half;
            rule.off_offset = offset + (duration - half);
            rule.on = "00:00";
            rule.off = "00:00";
        }
    }

    if (rule.on_offset < -720) rule.on_offset = -720;
    if (rule.on_offset > 720) rule.on_offset = 720;
    if (rule.off_offset < -720) rule.off_offset = -720;
    if (rule.off_offset > 720) rule.off_offset = 720;

    if (rule.on_mode == 0) {
        if (relay_parse_hhmm(rule.on) < 0) return "bad_on_time";
    } else {
        rule.on = "00:00";
    }
    if (rule.off_mode == 0) {
        if (relay_parse_hhmm(rule.off) < 0) return "bad_off_time";
    } else {
        rule.off = "00:00";
    }
    if (rule.on_mode == 0 && rule.off_mode == 0 && rule.on == rule.off)
        return "on_off_equal";
    return "";
}

bool relay_rule_times(const RelayRule& rule, const SunClock& sun, int& on, int& off) {
    if (rule.on_mode == 1) {
        if (!sun.valid) return false;
        int anchor = rule.on_anchor == 1 ? sun.sunset : sun.sunrise;
        on = anchor + rule.on_offset;
    } else {
        on = relay_parse_hhmm(rule.on);
        if (on < 0) return false;
    }
    if (rule.off_mode == 1) {
        if (!sun.valid) return false;
        int anchor = rule.off_anchor == 1 ? sun.sunset : sun.sunrise;
        off = anchor + rule.off_offset;
    } else {
        off = relay_parse_hhmm(rule.off);
        if (off < 0) return false;
    }
    on = ((on % 1440) + 1440) % 1440;
    off = ((off % 1440) + 1440) % 1440;
    return on != off;
}

bool relay_rule_active(const RelayRule& rule, int weekday, int minutes,
                       const SunClock& sun) {
    if (!relay_days_has(rule.days, weekday)) return false;
    int on = 0;
    int off = 0;
    if (!relay_rule_times(rule, sun, on, off)) return false;
    if (on < off) return minutes >= on && minutes < off;
    return minutes >= on || minutes < off;   // интервал через полночь
}

std::mutex g_relay_sent_mtx;
std::unordered_map<std::string, bool> g_relay_sent;

// ручной режим: канал не управляется графиком до указанного времени
std::mutex g_relay_manual_mtx;
std::unordered_map<std::string, int64_t> g_relay_manual;

bool relay_manual_active(const std::string& key) {
    std::lock_guard<std::mutex> lk(g_relay_manual_mtx);
    auto it = g_relay_manual.find(key);
    return it != g_relay_manual.end() && (int64_t)::time(nullptr) < it->second;
}

int64_t relay_manual_until(const std::string& key) {
    std::lock_guard<std::mutex> lk(g_relay_manual_mtx);
    auto it = g_relay_manual.find(key);
    if (it == g_relay_manual.end()) return 0;
    return (int64_t)::time(nullptr) < it->second ? it->second : 0;
}

void relay_manual_set(const std::string& key, int64_t until) {
    std::lock_guard<std::mutex> lk(g_relay_manual_mtx);
    if (until > (int64_t)::time(nullptr)) g_relay_manual[key] = until;
    else g_relay_manual.erase(key);
}

void relay_manual_clear(const std::string& key) {
    std::lock_guard<std::mutex> lk(g_relay_manual_mtx);
    g_relay_manual.erase(key);
}

void relay_sleep(int seconds) {
    for (int i = 0; i < seconds * 10 && !g_stop.load(); ++i) usleep(100000);
}

// Немедленно применить график канала после его изменения (не ждать 15 с).
void relay_apply_now(const std::string& rid, int ch) {
    RelayUnit unit;
    {
        std::lock_guard<std::mutex> lk(g_relay_mtx);
        RelayUnit* found = relay_find_locked(rid);
        if (!found) return;
        unit = *found;
    }
    if (ch < 1 || ch > unit.channels) return;
    if (relay_manual_active(rid + "#" + std::to_string(ch))) return;
    auto sched_it = unit.sched.find(ch);
    if (sched_it != unit.sched.end() && !sched_it->second) return;

    time_t now = ::time(nullptr);
    struct tm tmv {};
    localtime_r(&now, &tmv);
    int weekday = tmv.tm_wday == 0 ? 7 : tmv.tm_wday;
    int minutes = tmv.tm_hour * 60 + tmv.tm_min;
    double lat = 44.1517;
    double lon = 43.4731;
    {
        std::lock_guard<std::mutex> lk(g_set_mtx);
        lat = g_settings.lat;
        lon = g_settings.lon;
    }
    SunClock sun = sun_times(now, lat, lon);

    bool has_rules = false;
    bool want = false;
    for (const auto& rule : unit.rules) {
        if (rule.ch != ch) continue;
        has_rules = true;
        if (relay_rule_active(rule, weekday, minutes, sun)) want = true;
    }
    if (!has_rules) return;

    std::string body;
    std::string path = "/set?ch=" + std::to_string(ch) + "&on=" + (want ? "1" : "0");
    if (relay_http(unit.host, unit.port, path, body)) {
        std::lock_guard<std::mutex> lk(g_relay_sent_mtx);
        g_relay_sent[rid + "#" + std::to_string(ch)] = want;
        syslog(LOG_INFO, "relay %s ch%d applied %s", rid.c_str(), ch, want ? "on" : "off");
    }
}

// Ближайшая минута, когда график изменит желаемое состояние канала.
// Ручное переключение действует до этого момента, дальше снова правит график.
int64_t relay_next_boundary(const RelayUnit& unit, int ch, time_t now) {
    auto sched_it = unit.sched.find(ch);
    if (sched_it != unit.sched.end() && !sched_it->second) return 0;

    double lat = 44.1517;
    double lon = 43.4731;
    {
        std::lock_guard<std::mutex> lk(g_set_mtx);
        lat = g_settings.lat;
        lon = g_settings.lon;
    }

    // маска активных интервалов канала: граница — изменение любого из них,
    // даже если общее состояние канала остаётся прежним
    auto mask = [&](time_t t) -> uint64_t {
        struct tm tmv {};
        localtime_r(&t, &tmv);
        int weekday = tmv.tm_wday == 0 ? 7 : tmv.tm_wday;
        int minutes = tmv.tm_hour * 60 + tmv.tm_min;
        SunClock sun = sun_times(t, lat, lon);
        uint64_t value = 0;
        int index = 0;
        for (const auto& rule : unit.rules) {
            if (rule.ch != ch) continue;
            if (relay_rule_active(rule, weekday, minutes, sun)) value |= (1ull << index);
            ++index;
        }
        return value;
    };

    uint64_t current = mask(now);
    time_t base = (now / 60) * 60;
    for (int d = 1; d <= 1440; ++d) {
        time_t t = base + (time_t)d * 60;
        if (mask(t) != current) return (int64_t)t;
    }
    return 0;
}

void relay_apply_async(const std::string& rid, int ch) {
    try {
        std::thread(relay_apply_now, rid, ch).detach();
    } catch (...) {
        // не критично: применится планировщиком
    }
}

void relay_thread() {
    syslog(LOG_INFO, "relay scheduler started");
    while (!g_stop.load()) {
        std::vector<RelayUnit> units;
        {
            std::lock_guard<std::mutex> lk(g_relay_mtx);
            units = g_relays;
        }
        time_t now = ::time(nullptr);
        struct tm tmv {};
        localtime_r(&now, &tmv);
        int weekday = tmv.tm_wday == 0 ? 7 : tmv.tm_wday;
        int minutes = tmv.tm_hour * 60 + tmv.tm_min;

        double lat = 44.1517;
        double lon = 43.4731;
        {
            std::lock_guard<std::mutex> lk(g_set_mtx);
            lat = g_settings.lat;
            lon = g_settings.lon;
        }
        SunClock sun = sun_times(now, lat, lon);

        for (const auto& unit : units) {
            if (unit.rules.empty()) continue;
            for (int ch = 1; ch <= unit.channels; ++ch) {
                std::string manual_key = unit.id + "#" + std::to_string(ch);
                if (relay_manual_active(manual_key)) continue;
                auto sched_it = unit.sched.find(ch);
                bool sched_on = sched_it == unit.sched.end() ? true : sched_it->second;
                if (!sched_on) continue;

                bool has_rules = false;
                bool want = false;
                for (const auto& rule : unit.rules) {
                    if (rule.ch != ch) continue;
                    has_rules = true;
                    if (relay_rule_active(rule, weekday, minutes, sun)) want = true;
                }
                if (!has_rules) continue;

                std::string key = unit.id + "#" + std::to_string(ch);
                {
                    std::lock_guard<std::mutex> lk(g_relay_sent_mtx);
                    auto it = g_relay_sent.find(key);
                    if (it != g_relay_sent.end() && it->second == want) continue;
                }
                std::string body;
                std::string path = "/set?ch=" + std::to_string(ch) +
                                   "&on=" + (want ? "1" : "0");
                if (relay_http(unit.host, unit.port, path, body)) {
                    std::lock_guard<std::mutex> lk(g_relay_sent_mtx);
                    g_relay_sent[key] = want;
                    syslog(LOG_INFO, "relay %s ch%d -> %s", unit.id.c_str(),
                           ch, want ? "on" : "off");
                }
            }
        }
        relay_sleep(15);
    }
}



struct HttpResponse {
    int code = 200;
    std::string reason = "OK";
    std::string ctype = "application/json; charset=utf-8";
    std::string body;
    std::vector<std::pair<std::string, std::string>> extra;
};

std::string reason_for(int code) {
    switch (code) {
        case 200: return "OK";
        case 204: return "No Content";
        case 304: return "Not Modified";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 411: return "Length Required";
        case 412: return "Precondition Failed";
        case 413: return "Payload Too Large";
        case 415: return "Unsupported Media Type";
        case 428: return "Precondition Required";
        case 429: return "Too Many Requests";
        case 431: return "Request Header Fields Too Large";
        case 500: return "Internal Server Error";
        case 503: return "Service Unavailable";
        default:  return "Error";
    }
}

bool ssl_read_some(SSL* ssl, char* buf, size_t cap, size_t& got) {
    for (;;) {
        int n = SSL_read(ssl, buf, (int)cap);
        if (n > 0) { got = (size_t)n; return true; }
        int e = SSL_get_error(ssl, n);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) continue;
        return false;
    }
}

bool ssl_write_all(SSL* ssl, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        int n = SSL_write(ssl, data.data() + off, (int)(data.size() - off));
        if (n > 0) { off += (size_t)n; continue; }
        int e = SSL_get_error(ssl, n);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) continue;
        return false;
    }
    return true;
}

bool read_request(SSL* ssl, HttpRequest& req, HttpResponse& err) {
    std::string buf;
    buf.reserve(kMaxHeader);
    size_t header_end = std::string::npos;
    char tmp[4096];
    while (buf.size() < kMaxHeader) {
        size_t got = 0;
        if (!ssl_read_some(ssl, tmp, sizeof(tmp), got)) {
            err.code = 400;
            err.body = "{\"ok\":false,\"error\":\"read_failed\"}";
            return false;
        }
        buf.append(tmp, got);
        header_end = buf.find("\r\n\r\n");
        if (header_end != std::string::npos) break;
    }
    if (header_end == std::string::npos) {
        err.code = 431;
        err.body = "{\"ok\":false,\"error\":\"headers_too_large\"}";
        return false;
    }

    std::string head = buf.substr(0, header_end);
    size_t body_off = header_end + 4;

    // request line
    size_t eol = head.find("\r\n");
    std::string line = (eol == std::string::npos) ? head : head.substr(0, eol);
    std::istringstream ls(line);
    if (!(ls >> req.method >> req.target >> req.version)) {
        err.code = 400;
        err.body = "{\"ok\":false,\"error\":\"bad_request_line\"}";
        return false;
    }
    if (req.version != "HTTP/1.1" && req.version != "HTTP/1.0") {
        err.code = 400;
        err.body = "{\"ok\":false,\"error\":\"bad_http_version\"}";
        return false;
    }
    req.path = req.target;
    size_t q = req.path.find('?');
    if (q != std::string::npos) {
        req.query = req.path.substr(q + 1);
        req.path = req.path.substr(0, q);
    }

    // headers
    size_t p = (eol == std::string::npos) ? head.size() : eol + 2;
    int hcount = 0;
    while (p < head.size()) {
        size_t e = head.find("\r\n", p);
        std::string h = head.substr(p, (e == std::string::npos ? head.size() : e) - p);
        p = (e == std::string::npos) ? head.size() : e + 2;
        if (h.empty()) break;
        if (++hcount > 64) {
            err.code = 431;
            err.body = "{\"ok\":false,\"error\":\"too_many_headers\"}";
            return false;
        }
        size_t c = h.find(':');
        if (c == std::string::npos) continue;
        std::string name = lower(trim(h.substr(0, c)));
        std::string val  = trim(h.substr(c + 1));
        auto it = req.headers.find(name);
        if (it == req.headers.end()) req.headers[name] = val;
        else it->second += ", " + val;
    }

    // expect: 100-continue
    auto exp = req.headers.find("expect");
    if (exp != req.headers.end() && lower(exp->second).find("100-continue") != std::string::npos) {
        static const char cont[] = "HTTP/1.1 100 Continue\r\n\r\n";
        ssl_write_all(ssl, std::string(cont, sizeof(cont) - 1));
    }

    // body
    size_t content_len = 0;
    auto cl = req.headers.find("content-length");
    if (cl != req.headers.end()) {
        const std::string& v = cl->second;
        if (v.empty()) {
            err.code = 400;
            err.body = "{\"ok\":false,\"error\":\"bad_content_length\"}";
            return false;
        }
        for (char c : v) {
            if (!std::isdigit((unsigned char)c)) {
                err.code = 400;
                err.body = "{\"ok\":false,\"error\":\"bad_content_length\"}";
                return false;
            }
        }
        if (v.size() > 10) content_len = kMaxBody + 1;
        else content_len = (size_t)std::strtoull(v.c_str(), nullptr, 10);
        if (content_len > kMaxBody) {
            err.code = 413;
            err.body = "{\"ok\":false,\"error\":\"body_too_large\"}";
            return false;
        }
    }
    auto te = req.headers.find("transfer-encoding");
    if (te != req.headers.end()) {
        err.code = 411;
        err.body = "{\"ok\":false,\"error\":\"chunked_not_supported\"}";
        return false;
    }
    if (req.method == "PUT" && content_len == 0) {
        err.code = 400;
        err.body = "{\"ok\":false,\"error\":\"empty_body\"}";
        return false;
    }

    req.body = buf.substr(body_off);
    if (req.body.size() > content_len) req.body.resize(content_len);
    while (req.body.size() < content_len) {
        size_t want = content_len - req.body.size();
        size_t got = 0;
        if (!ssl_read_some(ssl, tmp, std::min(want, sizeof(tmp)), got)) {
            err.code = 400;
            err.body = "{\"ok\":false,\"error\":\"body_read_failed\"}";
            return false;
        }
        req.body.append(tmp, got);
    }
    return true;
}

std::string current_rev() {
    std::string data, hash;
    if (!read_file(kConfigPath, data, kMaxBody * 2)) return "none";
    if (!sha256_hex(data, hash)) return "none";
    return hash;
}

void add_security_headers(HttpResponse& r) {
    r.extra.emplace_back("Cache-Control", "no-store");
}

HttpResponse json_error(int code, const std::string& err) {
    HttpResponse r;
    r.code = code;
    r.reason = reason_for(code);
    r.body = "{\"ok\":false,\"error\":\"" + err + "\"}";
    return r;
}

HttpResponse serve_static(const std::string& path) {
    HttpResponse r;
    std::string file;
    bool immutable = false;
    if (path == "/") {
        file = std::string(kWwwRoot) + "/index.html";
    } else if (path == "/index.html") {
        file = std::string(kWwwRoot) + "/index.html";
    } else if (path == "/robots.txt") {
        r.ctype = "text/plain; charset=utf-8";
        r.body = "User-agent: *\nDisallow: /\n";
        r.extra.emplace_back("Cache-Control", "public, max-age=3600");
        return r;
    } else if (path == "/espapi-ca.crt") {
        file = std::string(kWwwRoot) + "/espapi-ca.crt";
        r.ctype = "application/x-pem-file";
    } else if (path.rfind("/assets/", 0) == 0) {
        if (path.find("..") != std::string::npos || path.find('\\') != std::string::npos ||
            path.find("//") != std::string::npos)
            return json_error(404, "not_found");
        size_t dot = path.rfind('.');
        std::string ext = dot == std::string::npos ? "" : lower(path.substr(dot));
        if (ext == ".js") r.ctype = "text/javascript; charset=utf-8";
        else if (ext == ".css") r.ctype = "text/css; charset=utf-8";
        else if (ext == ".map") r.ctype = "application/json";
        else if (ext == ".svg") r.ctype = "image/svg+xml";
        else if (ext == ".woff2") r.ctype = "font/woff2";
        else if (ext == ".png") r.ctype = "image/png";
        else if (ext == ".ico") r.ctype = "image/x-icon";
        else return json_error(404, "not_found");
        file = std::string(kWwwRoot) + path;
        immutable = true;
    } else if (path == "/favicon.ico") {
        r.code = 204;
        r.body.clear();
        r.ctype = "text/plain";
        return r;
    } else {
        return json_error(404, "not_found");
    }
    if (!read_file(file, r.body, 512u * 1024u)) return json_error(404, "not_found");
    if (path == "/" || path == "/index.html") r.ctype = "text/html; charset=utf-8";
    r.extra.emplace_back("Cache-Control",
                         immutable ? "public, max-age=31536000, immutable" : "no-cache");
    return r;
}

HttpResponse handle_api(const HttpRequest& req, const Identity& id,
                        const std::string& device_id) {
    HttpResponse r;
    add_security_headers(r);

    if (req.path == "/api/v1/esp32/requests") {
        if (req.method != "GET") {
            r = json_error(405, "method_not_allowed");
            r.extra.emplace_back("Allow", "GET");
            return r;
        }
        if (!has_perm(id.perms, "config_read") &&
            !has_perm(id.perms, "config_write"))
            return json_error(403, "no_permission");
        int limit = 10;
        std::string ls = query_param(req.query, "limit");
        if (!ls.empty()) {
            long v = std::strtol(ls.c_str(), nullptr, 10);
            if (v < 1) v = 1;
            if (v > (long)kMaxReqLog) v = (long)kMaxReqLog;
            limit = (int)v;
        }

        std::lock_guard<std::mutex> lk(g_req_mtx);
        size_t total = g_reqs.size();
        size_t start = total > (size_t)limit ? total - (size_t)limit : 0;
        std::string out = "{\"ok\":true,\"total\":" + std::to_string(total) +
                          ",\"records\":[";
        for (size_t i = start; i < total; ++i) {
            const ReqRec& e = g_reqs[i];
            char tbuf[32] = {0};
            struct tm tmv;
            gmtime_r(&e.ts, &tmv);
            strftime(tbuf, sizeof(tbuf), "%Y-%m-%dT%H:%M:%SZ", &tmv);
            if (i > start) out += ",";
            out += "{\"ts\":" + std::to_string((long long)e.ts) +
                   ",\"time_utc\":\"" + tbuf +
                   "\",\"method\":\"" + json_escape(e.method) +
                   "\",\"path\":\"" + json_escape(e.path) +
                   "\",\"status\":" + std::to_string(e.status) +
                   ",\"user\":\"" + json_escape(e.user) +
                   "\",\"ip\":\"" + json_escape(e.ip) + "\"}";
        }
        out += "]}";
        r.body = out;
        return r;
    }

    if (req.path == "/api/v1/light") {
        if (!has_perm(id.perms, "light")) return json_error(403, "no_light_permission");

        if (req.method == "GET") {
            std::string state;
            if (!light_state_raw(state))
                return json_error(502, "light_unreachable");
            r.body = "{\"ok\":true,\"state\":" + state + "}";
            return r;
        }

        if (req.method == "POST") {
            std::string mode = query_param(req.query, "mode");
            if (!mode.empty()) {
                if (mode != "evening" && mode != "max" && mode != "off" && mode != "night")
                    return json_error(400, "bad_mode");
                if (!light_http_cmd("/mode?mode=" + mode))
                    return json_error(502, "light_unreachable");
                r.body = "{\"ok\":true}";
                return r;
            }

            std::string chs = query_param(req.query, "ch");
            std::string vs = query_param(req.query, "value");
            if (chs.empty() || vs.empty())
                return json_error(400, "ch_and_value_required");
            int ch = (int)std::strtol(chs.c_str(), nullptr, 10);
            int val = (int)std::strtol(vs.c_str(), nullptr, 10);
            if (ch != 2 && ch != 3) return json_error(400, "bad_channel");
            if (val < 0) val = 0;
            if (val > 255) val = 255;
            std::string path = "/set?ch=" + std::to_string(ch) +
                               "&value=" + std::to_string(val);
            if (!light_http_cmd(path))
                return json_error(502, "light_unreachable");
            r.body = "{\"ok\":true}";
            return r;
        }

        r = json_error(405, "method_not_allowed");
        r.extra.emplace_back("Allow", "GET, POST");
        return r;
    }

    if (req.path == "/api/v1/devices") {
        if (!has_perm(id.perms, "devices")) return json_error(403, "no_devices_permission");
        if (req.method != "GET") {
            r = json_error(405, "method_not_allowed");
            r.extra.emplace_back("Allow", "GET");
            return r;
        }
        std::string out;
        devices_json(out);
        r.body = out;
        return r;
    }

    if (req.path == "/api/v1/devices/wake") {
        if (!has_perm(id.perms, "wake"))
            return json_error(403, "no_wake_permission");
        if (req.method != "POST") {
            r = json_error(405, "method_not_allowed");
            r.extra.emplace_back("Allow", "POST");
            return r;
        }

        std::string mac = lower(query_param(req.query, "mac"));
        std::string error;
        if (!wol_send(mac, error)) {
            if (error == "bad_mac") return json_error(400, "bad_mac");
            return json_error(502, "wake_failed");
        }

        r.body = "{\"ok\":true,\"mac\":\"" + json_escape(mac) + "\"}";
        return r;
    }

    if (req.path == "/api/v1/relays") {
        if (req.method == "GET") {
            relays_json(r.body, id.perms);
            return r;
        }
        if (!has_perm(id.perms, "relays")) return json_error(403, "no_relays_permission");

        std::string rid = query_param(req.query, "id");
        if (req.method == "POST") {
            std::string name = relay_clean(query_param(req.query, "name"), 40);
            std::string host = query_param(req.query, "host");
            int port = std::atoi(query_param(req.query, "port").c_str());
            int channels = std::atoi(query_param(req.query, "channels").c_str());
            if (name.empty()) return json_error(400, "name_required");
            if (!relay_valid_host(host)) return json_error(400, "bad_host");
            if (port <= 0 || port > 65535) port = 80;
            if (channels < 1 || channels > 16) channels = 1;

            std::lock_guard<std::mutex> lk(g_relay_mtx);
            RelayUnit unit;
            unit.id = relay_next_id_locked();
            unit.name = name;
            unit.host = host;
            unit.port = port;
            unit.channels = channels;
            g_relays.push_back(unit);
            relays_save_locked();
            r.body = "{\"ok\":true,\"id\":\"" + json_escape(unit.id) + "\"}";
            return r;
        }
        if (req.method == "PATCH") {
            if (rid.empty()) return json_error(400, "id_required");
            std::string name = relay_clean(query_param(req.query, "name"), 40);
            std::string host = query_param(req.query, "host");
            int port = std::atoi(query_param(req.query, "port").c_str());
            int channels = std::atoi(query_param(req.query, "channels").c_str());
            std::lock_guard<std::mutex> lk(g_relay_mtx);
            RelayUnit* unit = relay_find_locked(rid);
            if (!unit) return json_error(404, "not_found");
            if (!name.empty()) unit->name = name;
            if (!host.empty()) {
                if (!relay_valid_host(host)) return json_error(400, "bad_host");
                unit->host = host;
            }
            if (port > 0 && port <= 65535) unit->port = port;
            if (channels >= 1 && channels <= 16) {
                unit->channels = channels;
                std::vector<RelayRule> keep;
                for (const auto& rule : unit->rules) {
                    if (rule.ch <= channels) keep.push_back(rule);
                }
                unit->rules.swap(keep);
                for (auto it = unit->sched.begin(); it != unit->sched.end();) {
                    if (it->first > channels) it = unit->sched.erase(it);
                    else ++it;
                }
            }
            relays_save_locked();
            r.body = "{\"ok\":true}";
            return r;
        }
        if (req.method == "DELETE") {
            if (rid.empty()) return json_error(400, "id_required");
            std::lock_guard<std::mutex> lk(g_relay_mtx);
            std::vector<RelayUnit> keep;
            bool found = false;
            for (const auto& unit : g_relays) {
                if (unit.id == rid) { found = true; continue; }
                keep.push_back(unit);
            }
            if (!found) return json_error(404, "not_found");
            g_relays.swap(keep);
            relays_save_locked();
            r.body = "{\"ok\":true}";
            return r;
        }
        r = json_error(405, "method_not_allowed");
        r.extra.emplace_back("Allow", "GET, POST, PATCH, DELETE");
        return r;
    }

    if (req.path == "/api/v1/relay/state" || req.path == "/api/v1/relay/set" ||
        req.path == "/api/v1/relay/schedule" || req.path == "/api/v1/relay/rule/del" ||
        req.path == "/api/v1/relay/rule/update" ||
        req.path == "/api/v1/relay/rule/clear" || req.path == "/api/v1/relay/enabled") {
        std::string rid = query_param(req.query, "id");
        if (rid.empty()) return json_error(400, "id_required");

        RelayUnit unit;
        {
            std::lock_guard<std::mutex> lk(g_relay_mtx);
            RelayUnit* found = relay_find_locked(rid);
            if (!found) return json_error(404, "not_found");
            unit = *found;
        }
        if (!relay_can_view(id.perms, rid)) return json_error(403, "no_relay_permission");

        if (req.path == "/api/v1/relay/state") {
            if (req.method != "GET") {
                r = json_error(405, "method_not_allowed");
                r.extra.emplace_back("Allow", "GET");
                return r;
            }
            std::string body;
            if (!relay_http(unit.host, unit.port, "/state", body))
                return json_error(502, "relay_unreachable");
            r.body = body;
            return r;
        }

        if (!relay_can_control(id.perms, rid))
            return json_error(403, "no_relay_control_permission");
        if (req.method != "POST") {
            r = json_error(405, "method_not_allowed");
            r.extra.emplace_back("Allow", "POST");
            return r;
        }

        if (req.path == "/api/v1/relay/set") {
            int ch = std::atoi(query_param(req.query, "ch").c_str());
            int on = std::atoi(query_param(req.query, "on").c_str());
            if (ch < 1 || ch > unit.channels) return json_error(400, "bad_channel");
            std::string body;
            std::string path = "/set?ch=" + std::to_string(ch) + "&on=" + (on ? "1" : "0");
            if (!relay_http(unit.host, unit.port, path, body))
                return json_error(502, "relay_unreachable");
            {
                std::lock_guard<std::mutex> lk(g_relay_sent_mtx);
                g_relay_sent[rid + "#" + std::to_string(ch)] = on != 0;
            }
            {
                // ручной режим до ближайшей границы графика
                int64_t until = relay_next_boundary(unit, ch, ::time(nullptr));
                relay_manual_set(rid + "#" + std::to_string(ch), until);
            }
            r.body = body;
            return r;
        }

        int ch = std::atoi(query_param(req.query, "ch").c_str());
        if (ch < 1 || ch > unit.channels) return json_error(400, "bad_channel");

        // включение/выключение работы по графику для канала
        if (req.path == "/api/v1/relay/enabled") {
            int on = std::atoi(query_param(req.query, "on").c_str());
            {
                std::lock_guard<std::mutex> lk(g_relay_mtx);
                RelayUnit* found = relay_find_locked(rid);
                if (!found) return json_error(404, "not_found");
                found->sched[ch] = on != 0;
                relays_save_locked();
            }
            {
                std::lock_guard<std::mutex> lk(g_relay_sent_mtx);
                g_relay_sent.erase(rid + "#" + std::to_string(ch));
            }
            relay_manual_clear(rid + "#" + std::to_string(ch));
            if (on != 0) relay_apply_async(rid, ch);
            r.body = "{\"ok\":true}";
            return r;
        }

        if (req.path == "/api/v1/relay/rule/clear") {
            {
                std::lock_guard<std::mutex> lk(g_relay_mtx);
                RelayUnit* found = relay_find_locked(rid);
                if (!found) return json_error(404, "not_found");
                std::vector<RelayRule> keep;
                for (const auto& rule : found->rules) {
                    if (rule.ch != ch) keep.push_back(rule);
                }
                found->rules.swap(keep);
                relays_save_locked();
            }
            {
                std::lock_guard<std::mutex> lk(g_relay_sent_mtx);
                g_relay_sent.erase(rid + "#" + std::to_string(ch));
            }
            relay_manual_clear(rid + "#" + std::to_string(ch));
            relay_apply_async(rid, ch);
            r.body = "{\"ok\":true}";
            return r;
        }

        if (req.path == "/api/v1/relay/rule/del") {
            std::string index_s = query_param(req.query, "index");
            int index = index_s.empty() ? -1 : std::atoi(index_s.c_str());
            std::string on = query_param(req.query, "on");
            std::string off = query_param(req.query, "off");
            {
                std::lock_guard<std::mutex> lk(g_relay_mtx);
                RelayUnit* found = relay_find_locked(rid);
                if (!found) return json_error(404, "not_found");
                std::vector<RelayRule> keep;
                bool removed = false;
                int seen = 0;
                for (const auto& rule : found->rules) {
                    if (rule.ch == ch) {
                        if (index >= 0) {
                            if (seen == index) {
                                ++seen;
                                removed = true;
                                continue;
                            }
                        } else if (rule.on == on && rule.off == off) {
                            removed = true;
                            continue;
                        }
                        ++seen;
                    }
                    keep.push_back(rule);
                }
                if (!removed) return json_error(404, "rule_not_found");
                found->rules.swap(keep);
                relays_save_locked();
            }
            {
                std::lock_guard<std::mutex> lk(g_relay_sent_mtx);
                g_relay_sent.erase(rid + "#" + std::to_string(ch));
            }
            relay_manual_clear(rid + "#" + std::to_string(ch));
            relay_apply_async(rid, ch);
            r.body = "{\"ok\":true}";
            return r;
        }

        if (req.path == "/api/v1/relay/rule/update") {
            int index = std::atoi(query_param(req.query, "index").c_str());
            RelayRule rule;
            std::string err = relay_rule_parse_query(req.query, ch, rule);
            if (!err.empty()) return json_error(400, err);

            {
                std::lock_guard<std::mutex> lk(g_relay_mtx);
                RelayUnit* found = relay_find_locked(rid);
                if (!found) return json_error(404, "not_found");
                int seen = 0;
                bool updated = false;
                for (auto& current : found->rules) {
                    if (current.ch != ch) continue;
                    if (seen == index) {
                        current = rule;
                        updated = true;
                        break;
                    }
                    ++seen;
                }
                if (!updated) return json_error(404, "rule_not_found");
                relays_save_locked();
            }
            {
                std::lock_guard<std::mutex> lk(g_relay_sent_mtx);
                g_relay_sent.erase(rid + "#" + std::to_string(ch));
            }
            relay_manual_clear(rid + "#" + std::to_string(ch));
            relay_apply_async(rid, ch);
            r.body = "{\"ok\":true}";
            return r;
        }

        // /relay/schedule — добавить интервал
        RelayRule rule;
        std::string err = relay_rule_parse_query(req.query, ch, rule);
        if (!err.empty()) return json_error(400, err);

        {
            std::lock_guard<std::mutex> lk(g_relay_mtx);
            RelayUnit* found = relay_find_locked(rid);
            if (!found) return json_error(404, "not_found");
            int count = 0;
            for (const auto& item : found->rules) {
                if (item.ch == ch) ++count;
            }
            if (count >= 8) return json_error(400, "too_many_intervals");
            found->rules.push_back(rule);
            relays_save_locked();
        }
        {
            std::lock_guard<std::mutex> lk(g_relay_sent_mtx);
            g_relay_sent.erase(rid + "#" + std::to_string(ch));
        }
        relay_apply_async(rid, ch);
        r.body = "{\"ok\":true}";
        return r;
    }

    if (req.path == "/api/v1/settings") {
        if (req.method == "GET") {
            std::lock_guard<std::mutex> lk(g_set_mtx);
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                          "{\"ok\":true,\"lat\":%.4f,\"lon\":%.4f,\"cal_from\":%.2f,"
                          "\"cal_to\":%.2f,\"cal_liters\":%.2f,",
                          g_settings.lat, g_settings.lon, g_settings.cal_from,
                          g_settings.cal_to, g_settings.cal_liters);
            r.body = std::string(buf) + "\"city\":\"" + json_escape(g_settings.city) + "\"}";
            return r;
        }
        if (!has_perm(id.perms, "settings")) return json_error(403, "no_settings_permission");
        if (req.method != "POST") {
            r = json_error(405, "method_not_allowed");
            r.extra.emplace_back("Allow", "GET, POST");
            return r;
        }
        std::string lat_s = query_param(req.query, "lat");
        std::string lon_s = query_param(req.query, "lon");
        std::string city = relay_clean(query_param(req.query, "city"), 60);
        if (lat_s.empty() || lon_s.empty()) return json_error(400, "lat_lon_required");
        double lat = std::atof(lat_s.c_str());
        double lon = std::atof(lon_s.c_str());
        if (lat < -90 || lat > 90 || lon < -180 || lon > 180)
            return json_error(400, "bad_coordinates");

        std::string from_s = query_param(req.query, "cal_from");
        std::string to_s = query_param(req.query, "cal_to");
        std::string liters_s = query_param(req.query, "cal_liters");
        double cal_from = from_s.empty() ? 0 : std::atof(from_s.c_str());
        double cal_to = to_s.empty() ? 0 : std::atof(to_s.c_str());
        double cal_liters = liters_s.empty() ? 0 : std::atof(liters_s.c_str());
        if (!from_s.empty() || !to_s.empty() || !liters_s.empty()) {
            if (!(cal_from > cal_to && cal_to > 0 && cal_liters > 0))
                return json_error(400, "bad_calibration");
        }

        {
            std::lock_guard<std::mutex> lk(g_set_mtx);
            g_settings.lat = lat;
            g_settings.lon = lon;
            if (!city.empty()) g_settings.city = city;
            if (!from_s.empty() || !to_s.empty() || !liters_s.empty()) {
                g_settings.cal_from = cal_from;
                g_settings.cal_to = cal_to;
                g_settings.cal_liters = cal_liters;
            }
            settings_save_locked();
        }
        r.body = "{\"ok\":true}";
        return r;
    }

    if (req.path == "/api/v1/telemetry/battery") {
        bool can_read = has_perm(id.perms, "config_read") ||
                        has_perm(id.perms, "config_write") ||
                        has_perm(id.perms, "telemetry");
        if (req.method == "GET") {
            if (!can_read) return json_error(403, "no_telemetry_permission");
            std::string out;
            battery_json(out);
            r.body = out;
            return r;
        }
        if (req.method != "POST") {
            r = json_error(405, "method_not_allowed");
            r.extra.emplace_back("Allow", "GET, POST");
            return r;
        }
        if (!has_perm(id.perms, "telemetry"))
            return json_error(403, "no_telemetry_permission");

        std::string mv_s = query_param(req.query, "mv");
        std::string pct_s = query_param(req.query, "pct");
        std::string rssi_s = query_param(req.query, "rssi");
        if (mv_s.empty()) return json_error(400, "mv_required");
        int mv = std::atoi(mv_s.c_str());
        int pct = pct_s.empty() ? 0 : std::atoi(pct_s.c_str());
        int rssi = rssi_s.empty() ? 0 : std::atoi(rssi_s.c_str());
        if (mv < 500 || mv > 30000) return json_error(400, "bad_voltage");
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        if (rssi < -150 || rssi > 0) rssi = 0;

        {
            std::lock_guard<std::mutex> lk(g_batt_mtx);
            g_batt.name = id.name.substr(0, 40);
            g_batt.mv = mv;
            g_batt.pct = pct;
            g_batt.rssi = rssi;
            g_batt.ts = (int64_t)time(nullptr);
            g_batt.have = true;
            battery_save_locked();
        }
        r.body = "{\"ok\":true}";
        return r;
    }

    if (req.path == "/api/v1/water/usage") {
        if (!has_perm(id.perms, "water")) return json_error(403, "no_water_permission");
        if (req.method != "GET") {
            r = json_error(405, "method_not_allowed");
            r.extra.emplace_back("Allow", "GET");
            return r;
        }
        std::string range = query_param(req.query, "range");
        if (range != "1h" && range != "24h" && range != "7d") range = "24h";
        std::string out;
        usage_json(range, out);
        r.body = out;
        return r;
    }

    if (req.path == "/api/v1/water/state") {
        if (!has_perm(id.perms, "water")) return json_error(403, "no_water_permission");
        if (req.method != "GET") {
            r = json_error(405, "method_not_allowed");
            r.extra.emplace_back("Allow", "GET");
            return r;
        }
        std::string out;
        water_state_json(out, has_perm(id.perms, "water_control"));
        r.body = out;
        return r;
    }

    if (req.path == "/api/v1/water/logs") {
        if (!has_perm(id.perms, "water")) return json_error(403, "no_water_permission");
        if (req.method != "GET") {
            r = json_error(405, "method_not_allowed");
            r.extra.emplace_back("Allow", "GET");
            return r;
        }
        int limit = 30;
        std::string ls = query_param(req.query, "limit");
        if (!ls.empty()) {
            long v = std::strtol(ls.c_str(), nullptr, 10);
            if (v < 1) v = 1;
            if (v > 60) v = 60;
            limit = (int)v;
        }
        std::string out;
        water_logs_json(limit, out);
        r.body = out;
        return r;
    }

    if (req.path == "/api/v1/water/history") {
        if (!has_perm(id.perms, "water")) return json_error(403, "no_water_permission");
        if (req.method != "GET") {
            r = json_error(405, "method_not_allowed");
            r.extra.emplace_back("Allow", "GET");
            return r;
        }
        std::string range = query_param(req.query, "range");
        if (range != "5m" && range != "1h" && range != "24h" && range != "7d") range = "5m";
        std::string out;
        water_history_json(range, out);
        r.body = out;
        return r;
    }

    if (req.path == "/api/v1/water/command") {
        if (!has_perm(id.perms, "water_control"))
            return json_error(403, "no_water_control_permission");
        if (req.method != "POST") {
            r = json_error(405, "method_not_allowed");
            r.extra.emplace_back("Allow", "POST");
            return r;
        }
        if (!water_is_online()) return json_error(503, "water_offline");

        std::string cmd = query_param(req.query, "cmd");
        std::string wire;
        bool ok = false;

        if (cmd == "pump_on" || cmd == "pump_off" || cmd == "irr_on" || cmd == "irr_off") {
            wire = cmd;
            ok = true;
        } else if (cmd == "set") {
            std::string pons = query_param(req.query, "pon");
            std::string poffs = query_param(req.query, "poff");
            if (pons.empty() || poffs.empty())
                return json_error(400, "pon_and_poff_required");
            double pon = std::strtod(pons.c_str(), nullptr);
            double poff = std::strtod(poffs.c_str(), nullptr);
            if (!(pon > 0.0 && pon < 10.0) || !(poff > 0.0 && poff < 10.0))
                return json_error(400, "pressure_out_of_range");
            if (pon >= poff) return json_error(400, "pon_must_be_below_poff");
            char buf[64];
            std::snprintf(buf, sizeof(buf), "set:%.2f,%.2f", pon, poff);
            wire = buf;
            ok = true;
        } else {
            return json_error(400, "bad_command");
        }

        if (!ok || !water_enqueue(wire))
            return json_error(503, "queue_full");

        r.body = "{\"ok\":true,\"queued\":\"" + json_escape(wire) + "\"}";
        return r;
    }

    if (req.path == "/api/v1/tokens") {
        if (id.role != "admin") return json_error(403, "no_admin_permission");

        if (req.method == "GET") {
            std::string out;
            list_tokens_json(out);
            r.body = out;
            return r;
        }
        if (req.method == "POST") {
            std::string name = query_param(req.query, "name");
            std::string role = query_param(req.query, "role");
            std::string perms = query_param(req.query, "perms");
            if (role == "admin" || has_perm(perms, "admin") ||
                has_perm(perms, "tokens"))
                return json_error(403, "admin_only_via_luci");
            if (!perms.empty()) {
                if (has_perm(perms, "config_write") || has_perm(perms, "light"))
                    role = "rw";
                else
                    role = "ro";
            }
            if (role.empty()) role = "rw";
            if (perms.empty()) perms = default_perms_for_role(role);
            if (!valid_perms(perms)) return json_error(400, "invalid_perms");

            int64_t expires = 0;
            std::string ttl_s = query_param(req.query, "ttl");
            if (!ttl_s.empty()) {
                long ttl = std::strtol(ttl_s.c_str(), nullptr, 10);
                if (ttl < 0) ttl = 0;
                if (ttl > 365L * 24 * 3600) ttl = 365L * 24 * 3600;
                if (ttl > 0) expires = (int64_t)::time(nullptr) + ttl;
            }
            std::string once_s = query_param(req.query, "once");
            bool once = (once_s == "1" || once_s == "true");
            std::string bind_s = query_param(req.query, "bind");
            bool bind = (bind_s == "1" || bind_s == "true");

            std::string secret;
            if (!create_token(name, role, secret, once, perms, expires, bind))
                return json_error(400, "invalid_name_perms_or_duplicate");
            r.body = "{\"ok\":true,\"name\":\"" + json_escape(name) +
                     "\",\"role\":\"" + json_escape(role) +
                     "\",\"perms\":\"" + json_escape(perms) +
                     "\",\"expires\":" + std::to_string((long long)expires) +
                     ",\"bind\":" + (bind ? "true" : "false") +
                     ",\"token\":\"" + secret + "\"}";
            return r;
        }
        if (req.method == "DELETE") {
            std::string name = query_param(req.query, "name");
            if (name.empty()) return json_error(400, "name_required");
            if (!revoke_token(name)) return json_error(404, "not_found");
            r.body = "{\"ok\":true}";
            return r;
        }
        if (req.method == "PATCH") {
            std::string name = query_param(req.query, "name");
            std::string newname = query_param(req.query, "newname");
            std::string role = query_param(req.query, "role");
            std::string perms = query_param(req.query, "perms");
            std::string ttl_s = query_param(req.query, "ttl");
            std::string bind_s = query_param(req.query, "bind");
            std::string unblock_s = query_param(req.query, "unblock");
            if (name.empty())
                return json_error(400, "name_required");
            if (unblock_s == "1" || unblock_s == "true") {
                if (!unblock_token(name))
                    return json_error(404, "not_found");
                r.body = "{\"ok\":true,\"name\":\"" + json_escape(name) +
                         "\",\"blocked\":false}";
                return r;
            }
            if (bind_s == "1" || bind_s == "true") {
                if (!set_token_bind(name, true, device_id))
                    return json_error(404, "not_found");
                r.body = "{\"ok\":true,\"name\":\"" + json_escape(name) +
                         "\",\"bind\":true,\"device\":\"" + json_escape(device_id) + "\"}";
                return r;
            }
            if (!role.empty() || !perms.empty()) {
                if (role == "admin" || has_perm(perms, "admin") ||
                    has_perm(perms, "tokens") || token_is_admin(name))
                    return json_error(403, "admin_only_via_luci");
            }

            if (!newname.empty() && newname != name) {
                if (!valid_token_name(newname)) return json_error(400, "bad_name");
                if (!set_token_name(name, newname))
                    return json_error(400, "invalid_name_or_duplicate");
                name = newname;
            }
            if (!ttl_s.empty()) {
                long ttl = std::strtol(ttl_s.c_str(), nullptr, 10);
                if (ttl < 0) ttl = 0;
                if (ttl > 365L * 24 * 3600) ttl = 365L * 24 * 3600;
                if (!set_token_ttl(name, ttl)) return json_error(404, "not_found");
            }
            if (!perms.empty()) {
                if (!valid_perms(perms)) return json_error(400, "invalid_perms");
                if (!set_token_perms(name, perms)) return json_error(404, "not_found");
            } else if (role == "ro" || role == "rw") {
                if (!set_token_role(name, role)) return json_error(404, "not_found");
            }
            r.body = "{\"ok\":true,\"name\":\"" + json_escape(name) + "\"}";
            return r;
        }
        r = json_error(405, "method_not_allowed");
        r.extra.emplace_back("Allow", "GET, POST, PATCH, DELETE");
        return r;
    }

    if (req.path == "/api/v1/health" || req.path == "/cgi-bin/api/health") {
        if (req.method != "GET") {
            r = json_error(405, "method_not_allowed");
            r.extra.emplace_back("Allow", "GET");
            return r;
        }
        std::string up = "0";
        std::string uptime;
        if (read_file("/proc/uptime", uptime, 64)) {
            size_t sp = uptime.find(' ');
            if (sp != std::string::npos) up = uptime.substr(0, sp);
        }
        r.body = "{\"ok\":true,\"service\":\"espapi\",\"rev\":\"" + current_rev() +
                 "\",\"uptime_s\":" + up + ",\"time\":" +
                 std::to_string((long long)time(nullptr)) + "}";
        return r;
    }

    if (req.path == "/api/v1/whoami" || req.path == "/cgi-bin/api/whoami") {
        if (req.method != "GET") {
            r = json_error(405, "method_not_allowed");
            r.extra.emplace_back("Allow", "GET");
            return r;
        }
        r.body = "{\"ok\":true,\"name\":\"" + json_escape(id.name) +
                 "\",\"role\":\"" + json_escape(id.role) +
                 "\",\"perms\":\"" + json_escape(id.perms) + "\"}";
        return r;
    }

    if (req.path == "/api/v1/config" || req.path == "/cgi-bin/api/config") {
        std::string data, hash;
        bool have = read_file(kConfigPath, data, kMaxBody * 2) && sha256_hex(data, hash);
        std::string rev = have ? hash : "none";

        if (req.method == "GET") {
            if (!has_perm(id.perms, "config_read") && !has_perm(id.perms, "config_write"))
                return json_error(403, "no_config_read_permission");
            auto inm = req.headers.find("if-none-match");
            if (inm != req.headers.end()) {
                std::string v = inm->second;
                if (!v.empty() && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
                if (v == rev) {
                    r.code = 304;
                    r.reason = "Not Modified";
                    r.body.clear();
                    r.extra.emplace_back("ETag", "\"" + rev + "\"");
                    return r;
                }
            }
            if (!have) return json_error(404, "config_missing");
            r.body = data;
            r.extra.emplace_back("ETag", "\"" + rev + "\"");
            return r;
        }

        if (req.method == "PUT") {
            if (!has_perm(id.perms, "config_write")) return json_error(403, "no_config_write_permission");
            std::string ct = lower(req.headers.count("content-type") ? req.headers.at("content-type") : "");
            if (ct.rfind("application/json", 0) != 0)
                return json_error(415, "expected_application_json");

            if (!JsonCheck(req.body).object_root())
                return json_error(400, "invalid_json");

            auto im = req.headers.find("if-match");
            if (im == req.headers.end()) {
                // защита от случайной/скрытой перезаписи чужого конфига
                if (have) return json_error(428, "if_match_required");
            } else if (im->second != "*") {
                std::string v = im->second;
                if (!v.empty() && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
                if (v != rev) return json_error(412, "revision_mismatch");
            }

            if (!atomic_write(kConfigPath, req.body, 0600, true))
                return json_error(500, "write_failed");

            std::string nhash;
            sha256_hex(req.body, nhash);
            r.body = "{\"ok\":true,\"rev\":\"" + nhash +
                     "\",\"updated\":" + std::to_string((long long)time(nullptr)) + "}";
            r.extra.emplace_back("ETag", "\"" + nhash + "\"");
            return r;
        }

        r = json_error(405, "method_not_allowed");
        r.extra.emplace_back("Allow", "GET, PUT");
        return r;
    }

    return json_error(404, "not_found");
}

std::string build_response(const HttpResponse& r, bool head_only) {
    std::string out;
    out.reserve(512 + r.body.size());
    out += "HTTP/1.1 " + std::to_string(r.code) + " " + (r.reason.empty() ? reason_for(r.code) : r.reason) + "\r\n";
    out += "X-Content-Type-Options: nosniff\r\n";
    out += "Strict-Transport-Security: max-age=31536000; includeSubDomains\r\n";
    out += "X-Robots-Tag: noindex, nofollow, noarchive, nosnippet, noimageindex\r\n";
    out += "X-Frame-Options: DENY\r\n";
    out += "Referrer-Policy: no-referrer\r\n";
    out += "Content-Security-Policy: default-src 'self'; script-src 'self'; "
           "style-src 'self' 'unsafe-inline'; img-src 'self' data:; "
           "connect-src 'self'; font-src 'self'; object-src 'none'; "
           "frame-ancestors 'none'; base-uri 'none'; form-action 'self'\r\n";
    if (!r.ctype.empty()) out += "Content-Type: " + r.ctype + "\r\n";
    out += "Content-Length: " + std::to_string(r.body.size()) + "\r\n";
    for (auto& h : r.extra) out += h.first + ": " + h.second + "\r\n";
    out += "Connection: close\r\n\r\n";
    if (!head_only) out += r.body;
    return out;
}

void client_worker(int fd, std::string peer_ip, SSL_CTX* tls_ctx) {
    IpConnGuard conn_guard(peer_ip);
    if (!conn_guard.ok) {
        ::close(fd);
        g_active.fetch_sub(1);
        return;
    }

    struct timeval tv{};
    tv.tv_sec = kHandshakeS;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    SSL* ssl = SSL_new(tls_ctx);
    if (!ssl) { ::close(fd); g_active.fetch_sub(1); return; }
    SSL_set_fd(ssl, fd);

    if (SSL_accept(ssl) <= 0) {
        unsigned long e = ERR_get_error();
        syslog(LOG_WARNING, "tls handshake failed from %s: %s", peer_ip.c_str(),
               e ? ERR_reason_error_string(e) : "unknown");
        SSL_free(ssl);
        ::close(fd);
        g_active.fetch_sub(1);
        return;
    }

    HttpRequest req;
    HttpResponse err;
    bool ok = read_request(ssl, req, err);
    HttpResponse resp;
    Identity id;

    if (!ok) {
        resp = err;
    } else {
        bool public_static = (req.method == "GET" &&
                              (req.path == "/" || req.path == "/index.html" ||
                               req.path == "/robots.txt" ||
                               req.path == "/espapi-ca.crt" || req.path == "/favicon.ico" ||
                               req.path.rfind("/assets/", 0) == 0));

        std::string key;
        auto xk = req.headers.find("x-api-key");
        if (xk != req.headers.end()) {
            key = trim(xk->second);
        } else {
            auto az = req.headers.find("authorization");
            if (az != req.headers.end()) {
                std::string v = trim(az->second);
                std::string lv = lower(v);
                if (lv.rfind("bearer ", 0) == 0) key = trim(v.substr(7));
            }
        }

        std::string device_id;
        auto xd = req.headers.find("x-device-id");
        if (xd != req.headers.end()) {
            std::string v = trim(xd->second);
            if (!v.empty() && v.size() <= 64) {
                bool valid = true;
                for (char c : v) {
                    if (!(std::isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.')) {
                        valid = false;
                        break;
                    }
                }
                if (valid) device_id = v;
            }
        }

        bool is_login  = (req.path == "/api/v1/login");
        bool is_enroll = (req.path == "/api/v1/enroll");
        bool is_logout = (req.path == "/api/v1/logout");

        std::string sid = cookie_value(req, "espapi_sid");
        bool have_session = false;
        if (!sid.empty()) have_session = get_session(sid, id);

        bool key_ok = false;
        bool key_once = false;
        std::string auth_reason;
        if (!key.empty()) key_ok = auth_key(key, id, key_once, device_id, auth_reason);

        int retry = 0;
        if (public_static) {
            resp = serve_static(req.path);
        } else if (is_login || is_enroll || is_logout) {
            if (req.method != "POST") {
                resp = json_error(405, "method_not_allowed");
                resp.extra.emplace_back("Allow", "POST");
            } else if (is_logout) {
                if (!have_session) {
                    resp = json_error(401, "unauthorized");
                } else {
                    drop_session(sid);
                    resp = HttpResponse();
                    add_security_headers(resp);
                    resp.body = "{\"ok\":true}";
                    resp.extra.emplace_back("Set-Cookie",
                        "espapi_sid=; Path=/; HttpOnly; Secure; SameSite=Strict; Max-Age=0");
                    note_success(peer_ip);
                }
            } else if (is_login) {
                if (!key_ok) {
                    if (is_blocked(peer_ip, retry)) {
                        resp = json_error(429, "too_many_auth_failures");
                        resp.extra.emplace_back("Retry-After", std::to_string(retry));
                    } else {
                        if (auth_reason.empty()) note_failure(peer_ip);
                        resp = json_error(401, auth_reason.empty() ? "unauthorized" : auth_reason);
                        resp.extra.emplace_back("WWW-Authenticate", "Bearer realm=\"espapi\"");
                    }
                } else if (!key_once) {
                    resp = json_error(403, "one_time_token_required");
                } else if (!consume_once(key, id)) {
                    resp = json_error(401, "unauthorized");
                } else {
                    std::string nsid = create_session(id);
                    if (nsid.empty()) {
                        resp = json_error(500, "session_failed");
                    } else {
                        note_success(peer_ip);
                        resp = HttpResponse();
                        add_security_headers(resp);
                        resp.body = "{\"ok\":true,\"name\":\"" + json_escape(id.name) +
                                    "\",\"role\":\"" + json_escape(id.role) +
                                    "\",\"expires_in\":" + std::to_string(kSessionTtl) + "}";
                        resp.extra.emplace_back("Set-Cookie",
                            "espapi_sid=" + nsid + "; Path=/; HttpOnly; Secure; SameSite=Strict");
                    }
                }
            } else { // enroll
                if (!key_ok) {
                    if (is_blocked(peer_ip, retry)) {
                        resp = json_error(429, "too_many_auth_failures");
                        resp.extra.emplace_back("Retry-After", std::to_string(retry));
                    } else {
                        if (auth_reason.empty()) note_failure(peer_ip);
                        resp = json_error(401, auth_reason.empty() ? "unauthorized" : auth_reason);
                    }
                } else if (!key_once) {
                    resp = json_error(403, "one_time_token_required");
                } else {
                    std::string newtok;
                    if (!enroll_key(key, id, newtok) || newtok.empty()) {
                        resp = json_error(401, "unauthorized");
                    } else {
                        note_success(peer_ip);
                        resp = HttpResponse();
                        add_security_headers(resp);
                        resp.body = "{\"ok\":true,\"name\":\"" + json_escape(id.name) +
                                    "\",\"role\":\"" + json_escape(id.role) +
                                    "\",\"token\":\"" + newtok + "\"}";
                    }
                }
            }
        } else if (have_session) {
            resp = handle_api(req, id, device_id);
        } else if (key_ok && !key_once) {
            note_success(peer_ip);
            resp = handle_api(req, id, device_id);
        } else if (key_ok && key_once) {
            resp = json_error(403, "one_time_token_requires_login");
        } else if (is_blocked(peer_ip, retry)) {
            resp = json_error(429, "too_many_auth_failures");
            resp.extra.emplace_back("Retry-After", std::to_string(retry));
        } else {
            if (auth_reason.empty()) note_failure(peer_ip);
            resp = json_error(401, auth_reason.empty() ? "unauthorized" : auth_reason);
            resp.extra.emplace_back("WWW-Authenticate", "Bearer realm=\"espapi\"");
            syslog(LOG_WARNING, "auth failed from %s for %s (%s)", peer_ip.c_str(),
                   req.path.c_str(), auth_reason.empty() ? "bad_key" : auth_reason.c_str());
        }

        if (!id.name.empty() && (key_ok || have_session)) seen_touch(id.name);
    }

    bool head_only = (req.method == "HEAD");
    std::string wire = build_response(resp, head_only);
    ssl_write_all(ssl, wire);
    SSL_shutdown(ssl);
    SSL_free(ssl);
    ::close(fd);
    g_active.fetch_sub(1);

    syslog(LOG_INFO, "%s %s -> %d user=%s ip=%s",
           req.method.empty() ? "-" : req.method.c_str(),
           req.path.empty() ? "-" : req.path.c_str(),
           resp.code, id.name.empty() ? "-" : id.name.c_str(), peer_ip.c_str());

    if (id.name == "esp32") {
        std::lock_guard<std::mutex> lk(g_req_mtx);
        if (g_reqs.size() >= kMaxReqLog) g_reqs.pop_front();
        ReqRec rec;
        rec.ts = time(nullptr);
        rec.method = req.method;
        rec.path = req.path;
        rec.user = id.name;
        rec.ip = peer_ip;
        rec.status = resp.code;
        g_reqs.push_back(rec);
    }
}

// ---------------------------------------------------------------------------
// TLS / sockets / main
// ---------------------------------------------------------------------------
SSL_CTX* make_ctx(const char* cert_path, const char* key_path) {
    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) return nullptr;
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_options(ctx, SSL_OP_NO_COMPRESSION | SSL_OP_CIPHER_SERVER_PREFERENCE |
                                 SSL_OP_NO_RENEGOTIATION);
    SSL_CTX_set_mode(ctx, SSL_MODE_RELEASE_BUFFERS);
    SSL_CTX_set_cipher_list(ctx, "ECDHE+AESGCM:ECDHE+CHACHA20:!aNULL:!MD5:!RC4:!3DES");
    if (SSL_CTX_use_certificate_chain_file(ctx, cert_path) != 1) {
        syslog(LOG_ERR, "cannot load certificate %s", cert_path);
        SSL_CTX_free(ctx);
        return nullptr;
    }
    if (SSL_CTX_use_PrivateKey_file(ctx, key_path, SSL_FILETYPE_PEM) != 1) {
        syslog(LOG_ERR, "cannot load key %s", key_path);
        SSL_CTX_free(ctx);
        return nullptr;
    }
    if (SSL_CTX_check_private_key(ctx) != 1) {
        syslog(LOG_ERR, "certificate/key mismatch");
        SSL_CTX_free(ctx);
        return nullptr;
    }
    return ctx;
}

int make_listener(int port) {
    int fd = ::socket(AF_INET6, SOCK_STREAM, 0);
    if (fd >= 0) {
        int one = 1, zero = 0;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        ::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof(zero));
        sockaddr_in6 a{};
        a.sin6_family = AF_INET6;
        a.sin6_addr = in6addr_any;
        a.sin6_port = htons(port);
        if (::bind(fd, (sockaddr*)&a, sizeof(a)) == 0 && ::listen(fd, 64) == 0)
            return fd;
        ::close(fd);
    }
    fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    if (::bind(fd, (sockaddr*)&a, sizeof(a)) != 0 || ::listen(fd, 64) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

void on_signal(int) { g_stop = true; }

std::string peer_addr(const sockaddr_storage& ss) {
    char buf[INET6_ADDRSTRLEN] = {0};
    if (ss.ss_family == AF_INET6) {
        auto* a = (sockaddr_in6*)&ss;
        inet_ntop(AF_INET6, &a->sin6_addr, buf, sizeof(buf));
    } else if (ss.ss_family == AF_INET) {
        auto* a = (sockaddr_in*)&ss;
        inet_ntop(AF_INET, &a->sin_addr, buf, sizeof(buf));
    }
    return buf;
}

} // namespace

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    openlog("espapi", LOG_PID, LOG_DAEMON);

    if (::geteuid() != 0) {
        syslog(LOG_INFO, "running unprivileged (uid=%d)", (int)::geteuid());
    }

    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa {};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;               // no SA_RESTART: accept() must return EINTR
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);

    // TZ обязателен: без него localtime_r считает UTC, и график реле сдвигается
    {
        std::string tz;
        if (read_file("/etc/TZ", tz, 64)) {
            tz = trim(tz);
            if (!tz.empty()) {
                setenv("TZ", tz.c_str(), 1);
                tzset();
            }
        }
    }

    OPENSSL_init_ssl(OPENSSL_INIT_LOAD_SSL_STRINGS | OPENSSL_INIT_LOAD_CRYPTO_STRINGS, nullptr);
    seen_load();
    tokens_migrate();
    relays_load();
    settings_load();
    usage_load();
    battery_load();

    g_ctx = make_ctx(kCertPath, kKeyPath);
    if (!g_ctx) {
        syslog(LOG_ERR, "TLS init failed");
        return 1;
    }

    g_ctx_le = make_ctx(kLeCertPath, kLeKeyPath);
    if (!g_ctx_le) {
        syslog(LOG_WARNING, "no Let's Encrypt certificate (%s), port %d disabled",
               kLeCertPath, kLePort);
    }

    int lfd = make_listener(kPort);
    if (lfd < 0) {
        syslog(LOG_ERR, "cannot bind port %d: %s", kPort, std::strerror(errno));
        return 1;
    }

    int lfd_le = -1;
    if (g_ctx_le) {
        lfd_le = make_listener(kLePort);
        if (lfd_le < 0)
            syslog(LOG_ERR, "cannot bind port %d: %s", kLePort, std::strerror(errno));
    }

    syslog(LOG_INFO, "listening on port %d (TLS), config=%s", kPort, kConfigPath);
    if (lfd_le >= 0) syslog(LOG_INFO, "listening on port %d (Let's Encrypt TLS)", kLePort);

    try {
        std::thread(water_thread).detach();
        syslog(LOG_INFO, "water station poller started (%s:%d)", kWaterHost, kWaterPort);
    } catch (...) {
        syslog(LOG_ERR, "cannot start water station poller");
    }

    try {
        std::thread(relay_thread).detach();
    } catch (...) {
        syslog(LOG_ERR, "cannot start relay scheduler");
    }

    while (!g_stop) {
        pollfd pfds[2];
        pfds[0].fd = lfd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = lfd_le;
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;
        int nfds = (lfd_le >= 0) ? 2 : 1;

        int pr = ::poll(pfds, (nfds_t)nfds, 1000);
        if (pr < 0) {
            if (errno == EINTR) continue;
            syslog(LOG_WARNING, "poll: %s", std::strerror(errno));
            continue;
        }
        if (pr == 0) continue;

        for (int i = 0; i < nfds; ++i) {
            if (!(pfds[i].revents & POLLIN)) continue;
            sockaddr_storage ss{};
            socklen_t sl = sizeof(ss);
            int fd = ::accept(pfds[i].fd, (sockaddr*)&ss, &sl);
            if (fd < 0) {
                if (errno == EINTR) continue;
                syslog(LOG_WARNING, "accept: %s", std::strerror(errno));
                continue;
            }
            if (g_active.load() >= kMaxConns) {
                ::close(fd);
                continue;
            }
            g_active.fetch_add(1);
            std::string ip = peer_addr(ss);
            SSL_CTX* ctx = (i == 1) ? g_ctx_le : g_ctx;
            try {
                std::thread(client_worker, fd, ip, ctx).detach();
            } catch (...) {
                ::close(fd);
                g_active.fetch_sub(1);
            }
        }
    }

    ::close(lfd);
    if (lfd_le >= 0) ::close(lfd_le);
    { std::lock_guard<std::mutex> lk(g_seen_mtx); seen_flush_locked(); }
    SSL_CTX_free(g_ctx);
    if (g_ctx_le) SSL_CTX_free(g_ctx_le);
    syslog(LOG_INFO, "stopped");
    closelog();
    return 0;
}
