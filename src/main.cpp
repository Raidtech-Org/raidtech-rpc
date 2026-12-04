// raidtech-rpc — étape 2
// Rich Presence Discord côté serveur pour Jellyfin (Raidtech Media Server).
//
// - Un client Discord Social SDK par compte lié, tous dans ce processus.
// - Liaison en libre-service : OAuth Discord (prompt=none, client confidentiel), puis
//   correspondance ID Discord -> utilisateur Authentik (uid = sub OIDC) -> SsoLinks du plugin
//   TwoFactorAuth -> utilisateur Jellyfin.
// - Sondage de /Sessions Jellyfin : présence Watching/Listening, effacée en pause / à l'arrêt.
// - Le lien est coupé si le SsoLink Discord disparaît du plugin (montage lecture seule) ou si
//   la connexion Discord disparaît d'Authentik.

#define DISCORDPP_IMPLEMENTATION
#include "discordpp.h"

#define CPPHTTPLIB_OPENSSL_SUPPORT
#include "httplib.h"
#include "json.hpp"

#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <sys/stat.h>

// stb (paquet Debian libstb-dev, en-têtes seuls) : décodage du logo Jellyfin, encodage PNG des icônes
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include <stb/stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb/stb_image_write.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <regex>
#include <set>
#include <iomanip>
#include <sstream>
#include <thread>

using json = nlohmann::json;
using namespace std::chrono;
namespace fs = std::filesystem;

// ================================================================ utilitaires

static std::string env(const char* k, const std::string& def = "")
{
    const char* v = std::getenv(k);
    return (v && *v) ? std::string(v) : def;
}

static int64_t nowSec() { return duration_cast<seconds>(system_clock::now().time_since_epoch()).count(); }
static int64_t nowMs() { return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count(); }

static std::mutex logMu;
static void logf(const std::string& s)
{
    std::time_t t = std::time(nullptr);
    char buf[32];
    std::strftime(buf, sizeof buf, "%F %T", std::gmtime(&t));
    std::lock_guard<std::mutex> l(logMu);
    std::fprintf(stdout, "%s %s\n", buf, s.c_str());
    std::fflush(stdout);
}

static std::string trim(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

static std::string urlEncode(const std::string& s)
{
    std::ostringstream o;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o << c;
        else { char b[4]; std::snprintf(b, sizeof b, "%%%02X", c); o << b; }
    }
    return o.str();
}

static std::string htmlEscape(const std::string& s)
{
    std::string o;
    for (char c : s) {
        switch (c) {
        case '&': o += "&amp;"; break;
        case '<': o += "&lt;"; break;
        case '>': o += "&gt;"; break;
        case '"': o += "&quot;"; break;
        case '\'': o += "&#39;"; break;
        default: o += c;
        }
    }
    return o;
}

static std::string toHex(const unsigned char* d, size_t n)
{
    static const char* h = "0123456789abcdef";
    std::string o;
    for (size_t i = 0; i < n; ++i) { o += h[d[i] >> 4]; o += h[d[i] & 15]; }
    return o;
}

static std::string randomHex(size_t bytes)
{
    std::random_device rd;
    std::vector<unsigned char> b(bytes);
    for (auto& x : b) x = rd() & 0xff;
    return toHex(b.data(), b.size());
}

// GUID Jellyfin : avec ou sans tirets selon l'endpoint -> forme canonique sans tirets, minuscules.
static std::string normGuid(std::string s)
{
    s.erase(std::remove(s.begin(), s.end(), '-'), s.end());
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

// Tronque proprement en UTF-8 (Discord : 2 à 128 caractères pour details/state).
static std::string clip(const std::string& s, size_t maxBytes = 120)
{
    if (s.size() <= maxBytes) return s;
    size_t n = maxBytes;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    return s.substr(0, n) + "…";
}
static std::string atLeast2(std::string s) { return s.size() >= 2 ? s : s + "  "; }

// ================================================================ configuration

struct Config {
    uint64_t appId = 0;
    std::string clientSecret, publicUrl, redirectUri, adminKey, dataDir, prompt;
    std::string scopes = "openid sdk.social_layer_presence";
    std::string jellyfinUrl, jellyfinKey, jellyfinPublicUrl;
    std::string authentikUrl, authentikToken, authentikSource;
    std::string twofactorDir, oidcProviderId;
    std::string pluginSecret; // secret partagé avec le plugin Jellyfin (vide = API plugin désactivée)
    int pollSeconds = 1;
    int port = 8787;
};
static Config cfg;

// ================================================================ file de tâches (thread principal)
// Toutes les opérations SDK se font sur le thread principal, qui appelle RunCallbacks().

static std::mutex qmu;
static std::deque<std::function<void()>> tasks;

static void post(std::function<void()> f)
{
    std::lock_guard<std::mutex> l(qmu);
    tasks.push_back(std::move(f));
}

static void drain()
{
    std::deque<std::function<void()>> local;
    {
        std::lock_guard<std::mutex> l(qmu);
        local.swap(tasks);
    }
    for (auto& f : local) {
        try { f(); }
        catch (const std::exception& e) { logf(std::string("ERREUR tâche: ") + e.what()); }
    }
}

template <class F> static auto onMain(F f) -> decltype(f())
{
    using R = decltype(f());
    auto p = std::make_shared<std::promise<R>>();
    auto fut = p->get_future();
    post([p, f]() mutable {
        if constexpr (std::is_void_v<R>) { f(); p->set_value(); }
        else p->set_value(f());
    });
    return fut.get();
}

static std::atomic<bool> stopping{false};

// Attente interruptible pour les threads de fond.
static void sleepFor(seconds d)
{
    auto until = steady_clock::now() + d;
    while (!stopping && steady_clock::now() < until) std::this_thread::sleep_for(milliseconds(200));
}

// ================================================================ correspondance Discord -> Jellyfin

// Index des SsoLinks du plugin : Subject (uid Authentik) -> UserId Jellyfin.
struct LinkIndex {
    bool ok = false;
    std::string error;
    std::map<std::string, std::string> subjectToJellyfin;
};

static LinkIndex scanLinks()
{
    LinkIndex idx;
    std::error_code ec;
    if (!fs::is_directory(cfg.twofactorDir, ec)) { idx.error = "dossier introuvable: " + cfg.twofactorDir; return idx; }
    size_t files = 0;
    for (auto& e : fs::directory_iterator(cfg.twofactorDir, ec)) {
        if (e.path().extension() != ".json") continue;
        std::ifstream in(e.path());
        if (!in) { idx.error = "lecture impossible: " + e.path().filename().string(); return idx; }
        ++files;
        json j = json::parse(in, nullptr, false);
        if (!j.is_object()) continue;
        try {
        std::string uid = j.contains("UserId") && j["UserId"].is_string() ? j["UserId"].get<std::string>() : e.path().stem().string();
        if (!j.contains("SsoLinks") || !j["SsoLinks"].is_array()) continue;
        for (auto& l : j["SsoLinks"]) {
            if (!l.is_object()) continue;
            if (l.value("ProviderId", "") != cfg.oidcProviderId) continue;
            std::string sub = l.value("Subject", "");
            if (!sub.empty()) idx.subjectToJellyfin[sub] = normGuid(uid);
        }
        } catch (const std::exception&) {
            idx.error = "format inattendu: " + e.path().filename().string();
            return idx;
        }
    }
    if (ec) { idx.error = "parcours: " + ec.message(); return idx; }
    // Garde-fou : un dossier vide signifie très probablement un montage cassé, pas zéro lien.
    if (files == 0) { idx.error = "aucun fichier .json (montage ?)"; return idx; }
    idx.ok = true;
    return idx;
}

static httplib::Client authentikClient()
{
    httplib::Client cli(cfg.authentikUrl);
    cli.set_connection_timeout(10);
    cli.set_read_timeout(20);
    cli.set_bearer_token_auth(cfg.authentikToken);
    return cli;
}

// Toutes les connexions de la source Discord d'Authentik : ID Discord -> pk utilisateur.
static std::optional<std::map<std::string, int64_t>> authentikDiscordConnections(std::string& err)
{
    auto cli = authentikClient();
    std::map<std::string, int64_t> out;
    for (int page = 1; page < 100; ++page) {
        auto r = cli.Get("/api/v3/sources/user_connections/oauth/?source__slug=" + urlEncode(cfg.authentikSource) +
                         "&page_size=100&page=" + std::to_string(page));
        if (!r) { err = "Authentik injoignable: " + httplib::to_string(r.error()); return std::nullopt; }
        if (r->status != 200) { err = "Authentik HTTP " + std::to_string(r->status) + " " + r->body.substr(0, 200); return std::nullopt; }
        json j = json::parse(r->body, nullptr, false);
        if (!j.is_object() || !j.contains("results")) { err = "Authentik: réponse invalide"; return std::nullopt; }
        for (auto& c : j["results"]) {
            // Filtre côté client : on ne se fie pas au filtrage serveur de source__slug.
            if (c.contains("source_obj") && c["source_obj"].is_object() && c["source_obj"].value("slug", cfg.authentikSource) != cfg.authentikSource)
                continue;
            out[c.value("identifier", "")] = c.value("user", (int64_t)0);
        }
        if (!j.contains("pagination") || j["pagination"].value("next", 0) == 0) break;
    }
    return out;
}

static std::optional<std::string> authentikUid(int64_t userPk, std::string& err)
{
    auto cli = authentikClient();
    auto r = cli.Get("/api/v3/core/users/" + std::to_string(userPk) + "/");
    if (!r) { err = "Authentik injoignable: " + httplib::to_string(r.error()); return std::nullopt; }
    if (r->status != 200) { err = "Authentik HTTP " + std::to_string(r->status) + " " + r->body.substr(0, 200); return std::nullopt; }
    json j = json::parse(r->body, nullptr, false);
    if (!j.is_object() || !j.value("is_active", false)) { err = "utilisateur Authentik inactif"; return std::string(); }
    return j.value("uid", "");
}

struct Resolution {
    enum { Ok, NotLinked, Error } kind = Error;
    std::string uid, jellyfinUserId, message;
};

static Resolution resolveDiscordImpl(const std::string& discordId);
static Resolution resolveDiscord(const std::string& discordId)
{
    try { return resolveDiscordImpl(discordId); }
    catch (const std::exception& e) {
        Resolution r;
        r.message = std::string("réponse inattendue: ") + e.what();
        return r;
    }
}

static Resolution resolveDiscordImpl(const std::string& discordId)
{
    Resolution res;
    std::string err;
    auto conns = authentikDiscordConnections(err);
    if (!conns) { res.message = err; return res; }
    auto it = conns->find(discordId);
    if (it == conns->end()) { res.kind = Resolution::NotLinked; res.message = "ce compte Discord n'est lié à aucun compte Authentik"; return res; }
    auto uid = authentikUid(it->second, err);
    if (!uid) { res.message = err; return res; }
    if (uid->empty()) { res.kind = Resolution::NotLinked; res.message = err.empty() ? "uid Authentik vide" : err; return res; }
    LinkIndex idx = scanLinks();
    if (!idx.ok) { res.message = "TwoFactorAuth: " + idx.error; return res; }
    auto jf = idx.subjectToJellyfin.find(*uid);
    if (jf == idx.subjectToJellyfin.end()) {
        res.kind = Resolution::NotLinked;
        res.message = "aucun compte Jellyfin n'est lié à ce compte Discord (" + cfg.oidcProviderId + ")";
        return res;
    }
    res.kind = Resolution::Ok;
    res.uid = *uid;
    res.jellyfinUserId = jf->second;
    return res;
}

// ================================================================ Jellyfin

struct NowPlaying {
    std::string userId, itemId, type, name, seriesName, seriesId, seriesTag, itemTag, albumId, albumTag, album, artists;
    int season = -1, episode = -1, year = 0;
    int64_t runtimeTicks = 0, positionTicks = 0;
    bool paused = false;
    std::string lastCheckIn;
    int64_t checkInMs = 0; // instant où le lecteur a envoyé PositionTicks (epoch ms), 0 = inconnu
};

// "2026-12-01T10:15:23.1234567Z" -> epoch ms (UTC). 0 si illisible.
static int64_t parseIsoMs(const std::string& s)
{
    std::tm tm{};
    std::istringstream in(s.substr(0, 19));
    in >> std::get_time(&tm, "%Y-%m-%dT%H:%M:%S");
    if (in.fail()) return 0;
    int64_t ms = static_cast<int64_t>(timegm(&tm)) * 1000;
    if (s.size() > 20 && s[19] == '.') { // fraction de seconde : on garde les millisecondes
        std::string frac;
        for (size_t i = 20; i < s.size() && frac.size() < 3 && std::isdigit(static_cast<unsigned char>(s[i])); ++i) frac += s[i];
        if (!frac.empty()) {
            while (frac.size() < 3) frac += '0';
            ms += std::stoi(frac);
        }
    }
    return ms;
}

static std::optional<std::map<std::string, NowPlaying>> fetchNowPlaying(std::string& err)
{
    // Client réutilisé (connexion maintenue) : le sondage est fréquent. Utilisé par le seul
    // thread de sondage.
    static httplib::Client cli = [] {
        httplib::Client c(cfg.jellyfinUrl);
        c.set_connection_timeout(3);
        c.set_read_timeout(5);
        c.set_keep_alive(true);
        return c;
    }();
    auto r = cli.Get("/Sessions?activeWithinSeconds=900",
                     {{"Authorization", "MediaBrowser Token=\"" + cfg.jellyfinKey + "\""}});
    if (!r) { err = "Jellyfin injoignable: " + httplib::to_string(r.error()); return std::nullopt; }
    if (r->status != 200) { err = "Jellyfin HTTP " + std::to_string(r->status); return std::nullopt; }
    json arr = json::parse(r->body, nullptr, false);
    if (!arr.is_array()) { err = "Jellyfin: réponse invalide"; return std::nullopt; }

    std::map<std::string, NowPlaying> best; // une lecture par utilisateur
    for (auto& s : arr) try {
        if (!s.is_object() || !s.contains("NowPlayingItem") || !s["NowPlayingItem"].is_object()) continue;
        auto& it = s["NowPlayingItem"];
        NowPlaying np;
        np.userId = normGuid(s.value("UserId", ""));
        if (np.userId.empty()) continue;
        np.itemId = it.value("Id", "");
        np.type = it.value("Type", "");
        np.name = it.value("Name", "");
        np.seriesName = it.value("SeriesName", "");
        np.seriesId = it.value("SeriesId", "");
        np.seriesTag = it.value("SeriesPrimaryImageTag", "");
        if (it.contains("ImageTags") && it["ImageTags"].is_object()) np.itemTag = it["ImageTags"].value("Primary", "");
        np.albumId = it.value("AlbumId", "");
        np.albumTag = it.value("AlbumPrimaryImageTag", "");
        np.album = it.value("Album", "");
        if (it.contains("Artists") && it["Artists"].is_array())
            for (auto& a : it["Artists"]) if (a.is_string()) np.artists += (np.artists.empty() ? "" : ", ") + a.get<std::string>();
        np.season = it.value("ParentIndexNumber", -1);
        np.episode = it.value("IndexNumber", -1);
        np.year = it.value("ProductionYear", 0);
        np.runtimeTicks = it.value("RunTimeTicks", (int64_t)0);
        if (s.contains("PlayState") && s["PlayState"].is_object()) {
            np.positionTicks = s["PlayState"].value("PositionTicks", (int64_t)0);
            np.paused = s["PlayState"].value("IsPaused", false);
        }
        np.lastCheckIn = s.value("LastPlaybackCheckIn", s.value("LastActivityDate", ""));
        np.checkInMs = parseIsoMs(s.value("LastPlaybackCheckIn", ""));

        auto cur = best.find(np.userId);
        bool better = cur == best.end() || (cur->second.paused && !np.paused) ||
                      (cur->second.paused == np.paused && np.lastCheckIn > cur->second.lastCheckIn);
        if (better) best[np.userId] = np;
    } catch (const std::exception& e) {
        logf(std::string("session Jellyfin ignorée (format inattendu): ") + e.what());
    }
    return best;
}

static std::string posterUrl(const NowPlaying& np)
{
    std::string id, tag;
    if (np.type == "Episode" && !np.seriesId.empty()) { id = np.seriesId; tag = np.seriesTag; }
    else if (np.type == "Audio" && !np.albumId.empty() && !np.albumTag.empty()) { id = np.albumId; tag = np.albumTag; }
    else { id = np.itemId; tag = np.itemTag; }
    if (id.empty()) return "";
    // Affiche Jellyfin directe (Discord la recadre au centre en carré).
    std::string u = cfg.jellyfinPublicUrl + "/Items/" + id + "/Images/Primary?maxHeight=512&quality=90";
    if (!tag.empty()) u += "&tag=" + tag;
    return u.size() <= 300 ? u : "";
}

// ================================================================ petites icônes (logo Jellyfin / pause)

static void appendToString(void* ctx, void* data, int size)
{
    static_cast<std::string*>(ctx)->append(static_cast<const char*>(data), size);
}

// Icône pause assortie au logo Jellyfin : deux barres arrondies en dégradé violet (#AA5CC3)
// -> bleu (#00A4DC) sur fond transparent. Suréchantillonnage 4x pour l'anticrénelage.
static std::string makePauseIcon()
{
    const int S = 128, SS = 4;
    std::vector<unsigned char> img(S * S * 4, 0);
    auto inRoundRect = [](double x, double y, double x0, double y0, double x1, double y1, double r) {
        double cx = std::clamp(x, x0 + r, x1 - r), cy = std::clamp(y, y0 + r, y1 - r);
        return x >= x0 && x <= x1 && y >= y0 && y <= y1 && (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r;
    };
    const double from[3] = {170, 92, 195}, to[3] = {0, 164, 220};
    for (int y = 0; y < S; ++y)
        for (int x = 0; x < S; ++x) {
            int cover = 0;
            for (int sy = 0; sy < SS; ++sy)
                for (int sx = 0; sx < SS; ++sx) {
                    double px = x + (sx + 0.5) / SS, py = y + (sy + 0.5) / SS;
                    if (inRoundRect(px, py, 41, 36, 58, 92, 6) || inRoundRect(px, py, 70, 36, 87, 92, 6)) ++cover;
                }
            if (!cover) continue;
            unsigned char* p = &img[(y * S + x) * 4];
            double t = std::clamp(((x - 41) + (y - 36)) / 102.0, 0.0, 1.0); // dégradé diagonal
            for (int c = 0; c < 3; ++c) p[c] = static_cast<unsigned char>(from[c] + (to[c] - from[c]) * t);
            p[3] = static_cast<unsigned char>(255 * cover / (SS * SS));
        }
    std::string png;
    stbi_write_png_to_func(appendToString, &png, S, S, 4, img.data(), S * 4);
    return png;
}

// Transforme le touchicon Jellyfin (logo sur fond sombre opaque) en badge transparent :
// le fond (couleur du coin) devient transparent, bords adoucis, puis le logo est réduit et
// centré dans une boîte de 64 px sur 128 px, comme les barres de l'icône pause.
static std::string makeJellyfinBadge(const std::string& src)
{
    int w = 0, h = 0, n = 0;
    unsigned char* px = stbi_load_from_memory(reinterpret_cast<const unsigned char*>(src.data()), (int)src.size(), &w, &h, &n, 4);
    if (!px) return "";
    const double bg[3] = {(double)px[0], (double)px[1], (double)px[2]};
    // Image RGBA prémultipliée, fond détouré.
    std::vector<double> pm(static_cast<size_t>(w) * h * 4, 0.0);
    int minX = w, minY = h, maxX = -1, maxY = -1;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const unsigned char* p = &px[(y * w + x) * 4];
            double d = 0;
            for (int c = 0; c < 3; ++c) d = std::max(d, std::abs(p[c] - bg[c]));
            double a = std::clamp((d - 12.0) / 70.0, 0.0, 1.0) * (p[3] / 255.0);
            if (a <= 0) continue;
            double* q = &pm[(static_cast<size_t>(y) * w + x) * 4];
            for (int c = 0; c < 3; ++c) {
                double fg = std::clamp(bg[c] + (p[c] - bg[c]) / std::max(a, 1e-3), 0.0, 255.0); // couleur sans le fond
                q[c] = fg * a;
            }
            q[3] = a;
            if (a > 0.1) { minX = std::min(minX, x); maxX = std::max(maxX, x); minY = std::min(minY, y); maxY = std::max(maxY, y); }
        }
    stbi_image_free(px);
    if (maxX < 0) return "";

    const int S = 128, BOX = 64, SS = 4;
    double bw = maxX - minX + 1, bh = maxY - minY + 1, scale = BOX / std::max(bw, bh);
    double ox = (S - bw * scale) / 2, oy = (S - bh * scale) / 2;
    std::vector<unsigned char> out(S * S * 4, 0);
    for (int y = 0; y < S; ++y)
        for (int x = 0; x < S; ++x) {
            double acc[4] = {0, 0, 0, 0};
            for (int sy = 0; sy < SS; ++sy)
                for (int sx = 0; sx < SS; ++sx) {
                    // Chaque sous-échantillon couvre une zone de la source : moyenne de cette zone.
                    double sx0 = minX + (x + (double)sx / SS - ox) / scale, sy0 = minY + (y + (double)sy / SS - oy) / scale;
                    double step = 1.0 / (SS * scale);
                    int x0 = (int)std::floor(sx0), x1 = (int)std::ceil(sx0 + step), y0 = (int)std::floor(sy0), y1 = (int)std::ceil(sy0 + step);
                    double sum[4] = {0, 0, 0, 0};
                    int cnt = 0;
                    for (int yy = y0; yy < y1; ++yy)
                        for (int xx = x0; xx < x1; ++xx) {
                            ++cnt;
                            if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
                            const double* q = &pm[(static_cast<size_t>(yy) * w + xx) * 4];
                            for (int c = 0; c < 4; ++c) sum[c] += q[c];
                        }
                    if (cnt) for (int c = 0; c < 4; ++c) acc[c] += sum[c] / cnt;
                }
            for (double& v : acc) v /= SS * SS;
            if (acc[3] <= 0.002) continue;
            unsigned char* o = &out[(y * S + x) * 4];
            for (int c = 0; c < 3; ++c) o[c] = static_cast<unsigned char>(std::clamp(acc[c] / acc[3], 0.0, 255.0));
            o[3] = static_cast<unsigned char>(std::clamp(acc[3] * 255.0, 0.0, 255.0));
        }
    std::string png;
    stbi_write_png_to_func(appendToString, &png, S, S, 4, out.data(), S * 4);
    return png;
}

// Logo Jellyfin du serveur (touchicon), retrouvé dans /web/index.html car son nom contient une
// empreinte qui change à chaque mise à jour de Jellyfin. Mis en cache, rafraîchi toutes les 6 h.
static std::mutex logoMu;
static std::string logoPng;
static int64_t logoFetchedAt = 0;

static std::string jellyfinLogo()
{
    {
        std::lock_guard<std::mutex> l(logoMu);
        if (!logoPng.empty() && nowSec() - logoFetchedAt < 6 * 3600) return logoPng;
        if (logoPng.empty() && nowSec() - logoFetchedAt < 60) return logoPng; // échec récent : on ne martèle pas
        logoFetchedAt = nowSec();
    }
    httplib::Client cli(cfg.jellyfinUrl);
    cli.set_connection_timeout(5);
    cli.set_read_timeout(10);
    auto r = cli.Get("/web/index.html");
    std::smatch m;
    static const std::regex re(R"re((touchicon(\.[0-9a-f]+)?\.png))re");
    if (r && r->status == 200 && std::regex_search(r->body, m, re)) {
        auto img = cli.Get("/web/" + m[1].str());
        std::string badge = (img && img->status == 200) ? makeJellyfinBadge(img->body) : "";
        if (!badge.empty()) {
            std::lock_guard<std::mutex> l(logoMu);
            logoPng = badge;
            return logoPng;
        }
    }
    logf("logo Jellyfin introuvable, icône de repli utilisée");
    std::lock_guard<std::mutex> l(logoMu);
    return logoPng;
}


// ================================================================ comptes et sessions

struct Account {
    std::string id, username, access, refresh, jellyfinUserId, authentikUid;
    int64_t expiresAt = 0;
    bool presence = true;     // l'utilisateur peut couper le partage sans délier
    int64_t snoozeUntil = 0;  // pause temporaire (epoch s), 0 = aucune
};

// Ce qui est actuellement affiché sur Discord (aperçu pour le widget Jellyfin).
struct Shown {
    std::string type, details, state, poster, smallImage;
    bool paused = false;
};

struct Session {
    Account acc;
    std::unique_ptr<discordpp::Client> client;
    std::string status = "Disconnected";
    std::string lastResult;
    std::string shownSig;   // ce qui est affiché actuellement ("" = rien)
    int64_t shownStartMs = 0;
    std::string nowLabel;   // pour la page d'admin
    Shown shown;
    bool refreshing = false;
    // Discord compte la connexion du SDK comme une session en ligne : on ne se connecte que
    // pendant une lecture, et on se déconnecte après un délai sans rien à afficher.
    int64_t idleSinceMs = 0;      // début de l'inactivité alors que la connexion est ouverte
    int64_t lastConnectMs = 0;    // dernière tentative de connexion (évite de marteler en cas d'échec)
};

// Préférences par utilisateur Jellyfin, indépendantes de la liaison (fenêtre de bienvenue).
struct UserPrefs {
    bool neverAsk = false;
    int64_t askAfter = 0; // « Plus tard » : ne pas redemander avant cette date (epoch s)
};
static std::mutex prefsMu;
static std::map<std::string, UserPrefs> userPrefs; // clé : UserId Jellyfin normalisé

static std::map<std::string, std::unique_ptr<Session>> sessions;        // thread principal uniquement
static std::vector<std::unique_ptr<discordpp::Client>> retiredClients;  // libérés à l'arrêt
static std::map<std::string, NowPlaying> lastNowPlaying;               // dernier sondage réussi

static void saveAccounts()
{
    json arr = json::array();
    for (auto& [id, s] : sessions)
        arr.push_back({{"id", s->acc.id}, {"username", s->acc.username}, {"access_token", s->acc.access},
                       {"refresh_token", s->acc.refresh}, {"expires_at", s->acc.expiresAt},
                       {"presence", s->acc.presence}, {"jellyfin_user_id", s->acc.jellyfinUserId},
                       {"authentik_uid", s->acc.authentikUid}, {"snooze_until", s->acc.snoozeUntil}});
    std::string path = cfg.dataDir + "/accounts.json", tmp = path + ".tmp";
    {
        std::ofstream o(tmp, std::ios::trunc);
        o << arr.dump(2);
    }
    chmod(tmp.c_str(), 0600);
    std::rename(tmp.c_str(), path.c_str());
}

static void savePrefs()
{
    json j = json::object();
    {
        std::lock_guard<std::mutex> l(prefsMu);
        for (auto& [id, p] : userPrefs) j[id] = {{"never_ask", p.neverAsk}, {"ask_after", p.askAfter}};
    }
    std::string path = cfg.dataDir + "/prefs.json", tmp = path + ".tmp";
    {
        std::ofstream o(tmp, std::ios::trunc);
        o << j.dump(2);
    }
    std::rename(tmp.c_str(), path.c_str());
}

static void loadPrefs()
{
    std::ifstream i(cfg.dataDir + "/prefs.json");
    if (!i) return;
    json j = json::parse(i, nullptr, false);
    if (!j.is_object()) return;
    std::lock_guard<std::mutex> l(prefsMu);
    for (auto& [id, v] : j.items())
        if (v.is_object()) userPrefs[id] = {v.value("never_ask", false), v.value("ask_after", (int64_t)0)};
}

static std::vector<Account> loadAccounts()
{
    std::vector<Account> out;
    std::ifstream i(cfg.dataDir + "/accounts.json");
    if (!i) return out;
    json arr = json::parse(i, nullptr, false);
    if (!arr.is_array()) return out;
    for (auto& j : arr) {
        Account a;
        a.id = j.value("id", "");
        a.username = j.value("username", "");
        a.access = j.value("access_token", "");
        a.refresh = j.value("refresh_token", "");
        a.expiresAt = j.value("expires_at", (int64_t)0);
        a.presence = j.value("presence", true);
        a.jellyfinUserId = j.value("jellyfin_user_id", "");
        a.authentikUid = j.value("authentik_uid", "");
        a.snoozeUntil = j.value("snooze_until", (int64_t)0);
        if (!a.id.empty() && !a.access.empty()) out.push_back(a);
    }
    return out;
}

// ================================================================ API Discord (HTTP)

struct TokenResp {
    bool ok = false;
    std::string access, refresh, scope, error;
    int64_t expiresIn = 0;
};

static TokenResp tokenRequest(httplib::Params p)
{
    httplib::Client cli("https://discord.com");
    cli.set_connection_timeout(10);
    cli.set_read_timeout(20);
    p.emplace("client_id", std::to_string(cfg.appId));
    p.emplace("client_secret", cfg.clientSecret);
    TokenResp t;
    auto r = cli.Post("/api/v10/oauth2/token", p);
    if (!r) { t.error = "erreur réseau: " + httplib::to_string(r.error()); return t; }
    json j = json::parse(r->body, nullptr, false);
    if (r->status != 200 || j.is_discarded() || !j.contains("access_token")) {
        t.error = "HTTP " + std::to_string(r->status) + " " + r->body.substr(0, 300);
        return t;
    }
    t.ok = true;
    t.access = j["access_token"].get<std::string>();
    t.refresh = j.value("refresh_token", "");
    t.scope = j.value("scope", "");
    t.expiresIn = j.value("expires_in", (int64_t)0);
    return t;
}

static json discordMe(const std::string& access)
{
    httplib::Client cli("https://discord.com");
    cli.set_connection_timeout(10);
    cli.set_read_timeout(20);
    auto r = cli.Get("/api/v10/users/@me", {{"Authorization", "Bearer " + access}});
    if (!r || r->status != 200) return json();
    return json::parse(r->body, nullptr, false);
}

// ================================================================ présence

static bool isReady(Session& s) { return s.client && s.client->GetStatus() == discordpp::Client::Status::Ready; }

static void clearPresence(Session& s, const std::string& why)
{
    if (s.shownSig.empty()) return;
    s.shownSig.clear();
    s.shownStartMs = 0;
    s.nowLabel.clear();
    s.shown = Shown{};
    if (isReady(s)) s.client->ClearRichPresence();
    s.lastResult = "présence effacée (" + why + ")";
    logf(s.acc.id + ": présence effacée (" + why + ")");
}

static void showPresence(Session& s, const NowPlaying& np, int64_t startMs)
{
    discordpp::Activity a;
    a.SetName("Raidtech"); // remplacé par le nom de l'application par le SDK
    a.SetStatusDisplayType(discordpp::StatusDisplayTypes::Details);

    std::string details, state, largeText;
    if (np.type == "Episode") {
        a.SetType(discordpp::ActivityTypes::Watching);
        details = np.seriesName.empty() ? np.name : np.seriesName;
        char se[32] = "";
        if (np.season >= 0 && np.episode >= 0) std::snprintf(se, sizeof se, "S%02dE%02d", np.season, np.episode);
        state = std::string(se) + (se[0] && !np.name.empty() ? " · " : "") + np.name;
        largeText = details;
    } else if (np.type == "Audio") {
        a.SetType(discordpp::ActivityTypes::Listening);
        details = np.name;
        state = np.artists.empty() ? np.album : np.artists;
        largeText = np.album.empty() ? np.name : np.album;
    } else {
        a.SetType(discordpp::ActivityTypes::Watching);
        details = np.name;
        state = np.year > 0 ? std::to_string(np.year) : (np.type == "Movie" ? "Film" : "Raidtech Media Server");
        largeText = np.name;
    }
    details = atLeast2(clip(details));
    state = atLeast2(clip(state));
    a.SetDetails(details);
    a.SetState(state);

    // Grande image : affiche Jellyfin ; petite image : icône lecture / pause (style PreMiD).
    discordpp::ActivityAssets as;
    std::string poster = posterUrl(np);
    if (!poster.empty()) {
        as.SetLargeImage(poster);
        largeText = clip(largeText, 100);
        if (largeText.size() >= 2) as.SetLargeText(largeText);
    }
    // Le paramètre v sert à contourner les caches (Cloudflare, proxy média Discord) :
    // l'incrémenter à chaque changement de dessin des icônes.
    static const std::string iconVersion = "5";
    const std::string smallImage = cfg.publicUrl + (np.paused ? "/icon/pause.png?v=" : "/icon/jellyfin.png?v=") + iconVersion;
    as.SetSmallImage(smallImage);
    as.SetSmallText(np.paused ? "En pause" : "Raidtech Media Server");
    a.SetAssets(as);

    // Lecture : début + fin => barre de progression. Pause : début seul (= début de la pause)
    // => Discord affiche le temps écoulé depuis la pause, sans barre.
    discordpp::ActivityTimestamps ts;
    ts.SetStart(static_cast<uint64_t>(startMs));
    if (!np.paused && np.runtimeTicks > 0) ts.SetEnd(static_cast<uint64_t>(startMs + np.runtimeTicks / 10000));
    a.SetTimestamps(ts);

    s.nowLabel = details + " — " + state + (np.paused ? " (pause)" : "");
    s.shown = Shown{np.type == "Audio" ? "listening" : "watching", details, state, poster, smallImage, np.paused};
    std::string id = s.acc.id, label = s.nowLabel;
    s.client->UpdateRichPresence(std::move(a), [id, label](discordpp::ClientResult r) {
        std::string m = r.Successful() ? "présence OK: " + label : "présence ERREUR: " + r.Error();
        auto it = sessions.find(id);
        if (it != sessions.end()) {
            it->second->lastResult = m;
            if (!r.Successful()) it->second->shownSig.clear(); // on réessaiera au prochain sondage
        }
        logf(id + ": " + m);
    });
}

// Applique l'état Jellyfin d'un utilisateur à sa session Discord.
// Délai avant de fermer la connexion Discord quand plus rien n'est lu (enchaînement d'épisodes,
// changement de piste…), et intervalle minimal entre deux tentatives de connexion.
static constexpr int64_t idleDisconnectMs = 30 * 1000;
static constexpr int64_t connectRetryMs = 15 * 1000;

static bool isDisconnected(Session& s)
{
    return s.client && s.client->GetStatus() == discordpp::Client::Status::Disconnected;
}

// Rien à afficher : on efface, puis on ferme la connexion après le délai de grâce pour que
// l'utilisateur n'apparaisse plus « en ligne » sur Discord.
static void goIdle(Session& s, const std::string& why)
{
    clearPresence(s, why);
    if (!s.client || isDisconnected(s)) { s.idleSinceMs = 0; return; }
    const int64_t now = nowMs();
    if (s.idleSinceMs == 0) { s.idleSinceMs = now; return; }
    if (now - s.idleSinceMs < idleDisconnectMs) return;
    s.idleSinceMs = 0;
    s.client->Disconnect();
    logf(s.acc.id + ": déconnexion Discord (" + why + ", rien à afficher)");
}

static void syncSession(Session& s)
{
    if (!s.client) return;
    if (!s.acc.presence) { goIdle(s, "partage désactivé"); return; }
    if (s.acc.snoozeUntil > nowSec()) { goIdle(s, "pause temporaire"); return; }
    auto it = lastNowPlaying.find(s.acc.jellyfinUserId);
    if (s.acc.jellyfinUserId.empty() || it == lastNowPlaying.end()) { goIdle(s, "arrêt"); return; }
    s.idleSinceMs = 0;
    if (!isReady(s)) {
        // Lecture en cours mais pas connecté : on se connecte ; l'affichage suivra au statut Ready.
        const int64_t now = nowMs();
        if (isDisconnected(s) && now - s.lastConnectMs >= connectRetryMs) {
            s.lastConnectMs = now;
            logf(s.acc.id + ": connexion Discord (lecture en cours)");
            s.client->Connect();
        }
        return;
    }
    const NowPlaying& np = it->second;
    // Instant où le lecteur a envoyé sa position. Les lecteurs ne la rapportent que toutes les
    // ~10 s : partir de « maintenant » mettrait la barre en retard d'autant. Même horloge que
    // Jellyfin (même machine) ; on borne pour se protéger d'une valeur aberrante.
    const int64_t now = nowMs();
    const int64_t reportedAt =
      (np.checkInMs > 0 && np.checkInMs <= now + 2000 && now - np.checkInMs < 6 * 3600 * 1000) ? std::min(np.checkInMs, now) : now;

    if (np.paused) {
        std::string sig = np.itemId + "|pause";
        if (sig == s.shownSig) return; // déjà affiché en pause : le compteur tourne côté Discord
        s.shownSig = sig;
        s.shownStartMs = reportedAt; // la pause est rapportée au moment où elle a lieu
        showPresence(s, np, s.shownStartMs);
        return;
    }

    int64_t startMs = reportedAt - np.positionTicks / 10000;
    std::string sig = np.itemId + "|play";
    // Nouveau contenu, ou saut dans la lecture (> 5 s d'écart) : on met à jour.
    if (sig == s.shownSig && std::llabs(startMs - s.shownStartMs) < 5000) return;
    s.shownSig = sig;
    s.shownStartMs = startMs;
    showPresence(s, np, startMs);
}

// ================================================================ cycle de vie d'une session

static void scheduleRefresh(const std::string& id);

static void startSession(Account acc)
{
    const std::string id = acc.id;
    auto& slot = sessions[id];

    if (slot && slot->client) { // compte déjà actif : mise à jour (jeton, liens)
        slot->acc = acc;
        slot->refreshing = false;
        saveAccounts();
        slot->client->UpdateToken(discordpp::AuthorizationTokenType::Bearer, acc.access, [id](discordpp::ClientResult r) {
            auto it = sessions.find(id);
            if (it == sessions.end()) return;
            if (!r.Successful()) { logf(id + ": UpdateToken ERREUR " + r.Error()); return; }
            it->second->lastConnectMs = 0;
            syncSession(*it->second); // se connecte seulement si une lecture est en cours
        });
        return;
    }

    slot = std::make_unique<Session>();
    slot->acc = acc;
    slot->client = std::make_unique<discordpp::Client>();
    discordpp::Client* c = slot->client.get();
    const std::string tag = acc.username.empty() ? id : acc.username;

    // Le SDK cherche aussi un client Discord local (IPC) : bruit attendu dans un conteneur.
    c->AddLogCallback(
      [tag](std::string m, discordpp::LoggingSeverity) {
          if (m.find("rpc_manager") != std::string::npos) return;
          logf("[sdk " + tag + "] " + trim(m));
      },
      discordpp::LoggingSeverity::Warning);

    c->SetStatusChangedCallback([id](discordpp::Client::Status st, discordpp::Client::Error err, int32_t detail) {
        auto it = sessions.find(id);
        if (it == sessions.end()) return;
        Session& s = *it->second;
        s.status = discordpp::Client::StatusToString(st);
        if (err != discordpp::Client::Error::None)
            s.status += " (" + discordpp::Client::ErrorToString(err) + " " + std::to_string(detail) + ")";
        logf(id + ": statut " + s.status);
        if (st == discordpp::Client::Status::Ready) {
            s.shownSig.clear(); // une (re)connexion efface la présence côté Discord
            syncSession(s);
        }
    });

    c->SetTokenExpirationCallback([id] {
        logf(id + ": le SDK signale un jeton proche de l'expiration");
        scheduleRefresh(id);
    });

    c->UpdateToken(discordpp::AuthorizationTokenType::Bearer, acc.access, [id](discordpp::ClientResult r) {
        auto it = sessions.find(id);
        if (it == sessions.end()) return;
        if (!r.Successful()) { logf(id + ": UpdateToken ERREUR " + r.Error()); return; }
        syncSession(*it->second); // pas de connexion permanente : seulement pendant une lecture
    });

    saveAccounts();
    logf("session créée pour " + tag + " → Jellyfin " + acc.jellyfinUserId + " (" + std::to_string(sessions.size()) +
         " client(s) dans le processus)");
}

static void removeSession(const std::string& id, const std::string& why)
{
    auto it = sessions.find(id);
    if (it == sessions.end()) return;
    Session& s = *it->second;
    if (isReady(s)) s.client->ClearRichPresence();
    s.client->Disconnect();
    retiredClients.push_back(std::move(s.client));
    sessions.erase(it);
    saveAccounts(); // les jetons sont supprimés du disque
    logf(id + ": compte délié (" + why + ")");
}

// Rafraîchissement côté serveur (client confidentiel) : HTTP hors thread principal.
static void scheduleRefresh(const std::string& id)
{
    auto it = sessions.find(id);
    if (it == sessions.end() || it->second->refreshing || it->second->acc.refresh.empty()) return;
    it->second->refreshing = true;
    std::string rt = it->second->acc.refresh;
    std::thread([id, rt] {
        TokenResp t = tokenRequest({{"grant_type", "refresh_token"}, {"refresh_token", rt}});
        post([id, t] {
            auto it = sessions.find(id);
            if (it == sessions.end()) return;
            if (!t.ok) {
                it->second->refreshing = false;
                it->second->lastResult = "refresh ÉCHEC: " + t.error;
                logf(id + ": refresh ÉCHEC " + t.error);
                return;
            }
            Account acc = it->second->acc;
            acc.access = t.access;
            if (!t.refresh.empty()) acc.refresh = t.refresh;
            acc.expiresAt = nowSec() + t.expiresIn;
            logf(id + ": jeton rafraîchi");
            startSession(acc);
        });
    }).detach();
}

// ================================================================ boucles de fond

static std::atomic<int> backgroundThreads{0};

static void pollerLoop()
{
    std::string lastErr;
    while (!stopping) {
        std::string err;
        std::optional<std::map<std::string, NowPlaying>> np;
        try { np = fetchNowPlaying(err); }
        catch (const std::exception& e) { err = std::string("réponse Jellyfin inattendue: ") + e.what(); }
        if (np) {
            if (!lastErr.empty()) logf("Jellyfin de nouveau joignable");
            lastErr.clear();
            post([np = std::move(*np)]() mutable {
                lastNowPlaying = std::move(np);
                for (auto& [id, s] : sessions) syncSession(*s);
            });
        } else if (err != lastErr) {
            logf("sondage Jellyfin ÉCHEC: " + err + " (présences inchangées)");
            lastErr = err;
        }
        sleepFor(seconds(cfg.pollSeconds));
    }
    --backgroundThreads;
}

// Coupe le RPC si le lien Discord disparaît (plugin Jellyfin ou Authentik).
static void revocationCheck(int tick);

static void revocationLoop()
{
    int tick = 0;
    while (!stopping) {
        sleepFor(seconds(60));
        if (stopping) break;
        try { revocationCheck(++tick); }
        catch (const std::exception& e) { logf(std::string("vérification des liens ERREUR: ") + e.what()); }
    }
    --backgroundThreads;
}

static void revocationCheck(int tick)
{
    {
        LinkIndex idx = scanLinks();
        if (!idx.ok) logf("TwoFactorAuth illisible, vérification ignorée: " + idx.error);
        else post([idx] {
            std::vector<std::string> gone;
            for (auto& [id, s] : sessions) {
                if (s->acc.authentikUid.empty()) continue; // pas encore rattaché (voir plus bas)
                auto it = idx.subjectToJellyfin.find(s->acc.authentikUid);
                if (it == idx.subjectToJellyfin.end() || it->second != s->acc.jellyfinUserId) gone.push_back(id);
            }
            for (auto& id : gone) removeSession(id, "lien Discord supprimé dans Jellyfin");
        });
    }
    {
        // Comptes dont le rattachement a été reporté (Authentik indisponible au démarrage).
        if (stopping) return;
        auto pending = onMain([] {
            std::vector<std::string> v;
            for (auto& [id, s] : sessions) if (s->acc.authentikUid.empty()) v.push_back(id);
            return v;
        });
        for (auto& id : pending) {
            Resolution r = resolveDiscord(id);
            if (r.kind == Resolution::Error) { logf(id + ": rattachement toujours reporté (" + r.message + ")"); continue; }
            post([id, r] {
                auto it = sessions.find(id);
                if (it == sessions.end()) return;
                if (r.kind == Resolution::NotLinked) { removeSession(id, r.message); return; }
                it->second->acc.authentikUid = r.uid;
                it->second->acc.jellyfinUserId = r.jellyfinUserId;
                saveAccounts();
                logf(id + ": rattaché → Jellyfin " + r.jellyfinUserId);
                syncSession(*it->second);
            });
        }
    }
    {
        if (tick % 10 != 0) return; // Authentik : toutes les 10 minutes
        std::string err;
        auto conns = authentikDiscordConnections(err);
        if (!conns) { logf("Authentik: vérification ignorée: " + err); return; }
        if (stopping) return;
        auto accounts = onMain([] {
            std::vector<std::pair<std::string, std::string>> v;
            for (auto& [id, s] : sessions) v.emplace_back(id, s->acc.authentikUid);
            return v;
        });
        std::vector<std::string> gone;
        for (auto& [discordId, uid] : accounts) {
            if (uid.empty()) continue; // traité par le rattachement différé
            auto c = conns->find(discordId);
            if (c == conns->end()) { gone.push_back(discordId); continue; }
            auto u = authentikUid(c->second, err);
            if (u && *u != uid) gone.push_back(discordId);
        }
        if (!gone.empty())
            post([gone] { for (auto& id : gone) removeSession(id, "connexion Discord supprimée dans Authentik"); });
    }
}

// ================================================================ HTTP

static std::mutex stateMu;
// state OAuth en cours. expectJf : utilisateur Jellyfin attendu quand la liaison part du plugin
// (le compte Discord doit correspondre à CE compte Jellyfin) ; vide pour la page publique.
struct OAuthState { int64_t exp = 0; std::string expectJf; bool popup = false; };
static std::map<std::string, OAuthState> oauthStates;
// Tickets de liaison émis pour le plugin Jellyfin : ticket -> {utilisateur Jellyfin, expiration}.
static std::map<std::string, std::pair<std::string, int64_t>> linkTickets;
// Liaisons en attente de confirmation par l'utilisateur (jetons gardés en mémoire seulement).
struct PendingLink { Account acc; bool popup = false; int64_t exp = 0; };
static std::map<std::string, PendingLink> pendingLinks;

static bool adminAuthed(const httplib::Request& req)
{
    std::string k = req.get_param_value("k");
    return !cfg.adminKey.empty() && k.size() == cfg.adminKey.size() &&
           CRYPTO_memcmp(k.data(), cfg.adminKey.data(), k.size()) == 0;
}

static std::string sign(const std::string& discordId)
{
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    std::string msg = "rpc-session:" + discordId;
    HMAC(EVP_sha256(), cfg.adminKey.data(), (int)cfg.adminKey.size(), reinterpret_cast<const unsigned char*>(msg.data()),
         msg.size(), out, &len);
    return toHex(out, len);
}

static std::string sessionCookie(const std::string& discordId)
{
    return "rpc=" + discordId + "." + sign(discordId) + "; Path=/; Max-Age=31536000; HttpOnly; Secure; SameSite=Lax";
}

// ID Discord du visiteur si son cookie est valide.
static std::string cookieUser(const httplib::Request& req)
{
    std::string c = req.get_header_value("Cookie");
    size_t p = c.find("rpc=");
    while (p != std::string::npos && p > 0 && c[p - 1] != ' ' && c[p - 1] != ';') p = c.find("rpc=", p + 1);
    if (p == std::string::npos) return "";
    std::string v = c.substr(p + 4, c.find(';', p) == std::string::npos ? std::string::npos : c.find(';', p) - p - 4);
    size_t dot = v.find('.');
    if (dot == std::string::npos) return "";
    std::string id = v.substr(0, dot), mac = v.substr(dot + 1), want = sign(id);
    if (mac.size() != want.size() || CRYPTO_memcmp(mac.data(), want.data(), mac.size()) != 0) return "";
    return id;
}

static std::string page(const std::string& title, const std::string& body)
{
    return "<!doctype html><html lang=fr><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
           "<title>" + htmlEscape(title) + "</title><style>"
           ":root{color-scheme:light dark;--fg:#1d1d1f;--bg:#f6f6f8;--card:#fff;--mut:#6e6e73;--acc:#5865f2}"
           "@media(prefers-color-scheme:dark){:root{--fg:#ececf1;--bg:#111214;--card:#1c1d21;--mut:#9a9aa2}}"
           "body{font:16px/1.5 system-ui,sans-serif;color:var(--fg);background:var(--bg);margin:0;padding:24px 16px}"
           "main{max-width:640px;margin:auto;background:var(--card);border-radius:14px;padding:24px}"
           "h1{font-size:1.4em;margin-top:0}p.m{color:var(--mut)}"
           ".btn,button{display:inline-block;font:inherit;padding:10px 16px;border-radius:10px;border:0;background:var(--acc);color:#fff;text-decoration:none;cursor:pointer;margin:4px 4px 4px 0}"
           "button.sec{background:transparent;color:var(--fg);border:1px solid #8886}"
           "table{border-collapse:collapse;width:100%;font-size:.9em}td,th{border-bottom:1px solid #8884;padding:6px;text-align:left;vertical-align:top}"
           "code{background:#8882;padding:1px 4px;border-radius:4px}form{display:inline}"
           "</style><main><h1>" + htmlEscape(title) + "</h1>" + body + "</main></html>";
}

static void setupHttp(httplib::Server& srv)
{
    auto html = [](httplib::Response& res, const std::string& t, const std::string& b, int status = 200) {
        res.status = status;
        res.set_header("Cache-Control", "no-store");
        res.set_content(page(t, b), "text/html; charset=utf-8");
    };

    srv.Get("/healthz", [](const httplib::Request&, httplib::Response& res) { res.set_content("ok", "text/plain"); });

    // ---- images publiques utilisées par la présence (récupérées par le proxy média de Discord)
    static const std::string pauseIcon = makePauseIcon();
    srv.Get("/icon/jellyfin.png", [](const httplib::Request&, httplib::Response& res) {
        std::string png = jellyfinLogo();
        if (png.empty()) { res.status = 404; return; } // Discord n'affiche alors pas de petite icône
        res.set_header("Cache-Control", "public, max-age=3600");
        res.set_content(png, "image/png");
    });
    srv.Get("/icon/pause.png", [](const httplib::Request&, httplib::Response& res) {
        res.set_header("Cache-Control", "public, max-age=3600");
        res.set_content(pauseIcon, "image/png");
    });

    // ---- page publique / espace personnel
    srv.Get("/", [html](const httplib::Request& req, httplib::Response& res) {
        std::string me = cookieUser(req);
        struct View { bool found = false; std::string name, status, now; bool presence = true; };
        View v = me.empty() ? View{} : onMain([me] {
            View v;
            auto it = sessions.find(me);
            if (it == sessions.end()) return v;
            v.found = true;
            v.name = it->second->acc.username;
            v.status = it->second->status == "Disconnected" ? "en veille (connectée seulement pendant une lecture)"
                                                            : it->second->status;
            v.presence = it->second->acc.presence;
            v.now = it->second->nowLabel;
            return v;
        });
        if (!v.found) {
            html(res, "Statut Discord — Raidtech",
                 "<p>Affiche automatiquement sur ton profil Discord ce que tu regardes sur Raidtech Media Server, "
                 "sans rien installer, même quand Discord est fermé.</p>"
                 "<p class=m>Il faut que ton compte Jellyfin soit lié à Discord (connexion avec le bouton Discord). "
                 "Discord peut afficher une autorisation sur la liste d'amis : elle fait partie du SDK de Discord, "
                 "Raidtech ne s'en sert pas.</p>"
                 "<p><a class=btn href='/link'>Activer mon statut Discord</a></p>");
            return;
        }
        std::string body = "<p>Connecté en tant que <b>" + htmlEscape(v.name) + "</b>.</p>"
                           "<p>Partage du statut : <b>" + std::string(v.presence ? "activé" : "en pause") + "</b><br>"
                           "<span class=m>Connexion Discord : " + htmlEscape(v.status) + "</span><br>"
                           "<span class=m>En cours : " + (v.now.empty() ? "rien" : htmlEscape(v.now)) + "</span></p>"
                           "<form method=post action='/me/toggle'><button>" + std::string(v.presence ? "Mettre en pause" : "Réactiver") + "</button></form>"
                           "<form method=post action='/me/unlink'><button class=sec>Délier</button></form>";
        html(res, "Statut Discord — Raidtech", body);
    });

    srv.Get("/link", [html](const httplib::Request& req, httplib::Response& res) {
        std::string state = randomHex(16), ticket = req.get_param_value("ticket");
        {
            std::lock_guard<std::mutex> l(stateMu);
            int64_t now = nowSec();
            for (auto it = oauthStates.begin(); it != oauthStates.end();) it = (it->second.exp < now) ? oauthStates.erase(it) : std::next(it);
            for (auto it = linkTickets.begin(); it != linkTickets.end();) it = (it->second.second < now) ? linkTickets.erase(it) : std::next(it);
            if (oauthStates.size() > 1000) { res.status = 429; return; }
            OAuthState st{now + 600, "", false};
            if (!ticket.empty()) {
                auto t = linkTickets.find(ticket);
                if (t == linkTickets.end()) {
                    html(res, "Lien expiré", "<p>Ce lien a expiré. Relance la liaison depuis Jellyfin.</p>", 400);
                    return;
                }
                st.expectJf = t->second.first;
                st.popup = true;
            }
            oauthStates[state] = st;
        }
        std::string prompt = req.get_param_value("prompt") == "consent" ? "consent" : cfg.prompt;
        res.set_redirect("https://discord.com/oauth2/authorize?response_type=code&client_id=" + std::to_string(cfg.appId) +
                         "&redirect_uri=" + urlEncode(cfg.redirectUri) + "&scope=" + urlEncode(cfg.scopes) + "&state=" + state +
                         (prompt.empty() ? "" : "&prompt=" + urlEncode(prompt)));
    });

    srv.Get("/oauth/callback", [html](const httplib::Request& req, httplib::Response& res) {
        std::string state = req.get_param_value("state");
        OAuthState st;
        std::string retryTicket; // pour relancer avec consentement depuis la fenêtre du plugin
        {
            std::lock_guard<std::mutex> l(stateMu);
            auto it = oauthStates.find(state);
            if (state.empty() || it == oauthStates.end() || it->second.exp < nowSec()) {
                html(res, "Lien expiré", "<p>Recommence depuis <a href='/'>la page d'accueil</a>.</p>", 400);
                return;
            }
            st = it->second;
            oauthStates.erase(it);
            if (!st.expectJf.empty()) {
                retryTicket = randomHex(16);
                linkTickets[retryTicket] = {st.expectJf, nowSec() + 600};
            }
        }
        const std::string retry = "/link?prompt=consent" + (retryTicket.empty() ? std::string() : "&ticket=" + retryTicket);
        if (req.has_param("error")) {
            std::string err = req.get_param_value("error");
            logf("OAuth refusé: " + err);
            html(res, "Autorisation nécessaire",
                 "<p>Discord demande ton accord avant d'activer le statut.</p>"
                 "<p><a class=btn href='" + retry + "'>Continuer vers Discord</a></p>"
                 "<p class=m>Code : <code>" + htmlEscape(err) + "</code></p>");
            return;
        }
        TokenResp t = tokenRequest({{"grant_type", "authorization_code"}, {"code", req.get_param_value("code")},
                                    {"redirect_uri", cfg.redirectUri}});
        if (!t.ok) {
            logf("échange du code ÉCHEC: " + t.error);
            html(res, "Échec", "<p>Discord a refusé l'échange. Réessaie depuis <a href='/'>l'accueil</a>.</p>", 502);
            return;
        }
        if (t.scope.find("sdk.social_layer_presence") == std::string::npos) {
            html(res, "Autorisation incomplète", "<p>L'autorisation de présence n'a pas été accordée.</p>"
                 "<p><a class=btn href='" + retry + "'>Réessayer</a></p>", 400);
            return;
        }
        json me = discordMe(t.access);
        if (!me.is_object() || !me.contains("id")) {
            html(res, "Échec", "<p>Impossible de lire ton profil Discord.</p>", 502);
            return;
        }
        Account acc;
        acc.id = me["id"].get<std::string>();
        acc.username = me.value("global_name", "");
        if (acc.username.empty()) acc.username = me.value("username", acc.id);

        Resolution r = resolveDiscord(acc.id);
        if (r.kind != Resolution::Ok) {
            logf("liaison refusée pour " + acc.id + ": " + r.message);
            if (r.kind == Resolution::NotLinked)
                html(res, "Compte Jellyfin introuvable",
                     "<p>Ce compte Discord (<b>" + htmlEscape(acc.username) + "</b>) n'est lié à aucun compte "
                     "Raidtech Media Server.</p><p>Connecte-toi d'abord à Jellyfin avec le bouton <b>Discord</b>, puis reviens ici.</p>", 403);
            else
                html(res, "Service indisponible", "<p>Vérification impossible pour le moment, réessaie dans quelques minutes.</p>", 503);
            return;
        }
        if (!st.expectJf.empty() && r.jellyfinUserId != st.expectJf) {
            logf("liaison refusée pour " + acc.id + ": compte Discord lié à un autre utilisateur Jellyfin");
            html(res, "Mauvais compte Discord",
                 "<p>Ce compte Discord (<b>" + htmlEscape(acc.username) + "</b>) est lié à un <b>autre</b> compte "
                 "Raidtech Media Server que celui avec lequel tu es connecté.</p>"
                 "<p>Connecte-toi à Discord avec le bon compte, puis relance la liaison depuis Jellyfin.</p>", 403);
            return;
        }
        acc.authentikUid = r.uid;
        acc.jellyfinUserId = r.jellyfinUserId;
        acc.access = t.access;
        acc.refresh = t.refresh;
        acc.expiresAt = nowSec() + t.expiresIn;

        // Rien n'est enregistré avant que l'utilisateur confirme : avec prompt=none, Discord ne
        // montre aucun écran, c'est cette page qui laisse le choix (et montre quel compte est lié).
        std::string pid = randomHex(16);
        {
            std::lock_guard<std::mutex> l(stateMu);
            int64_t now = nowSec();
            for (auto it = pendingLinks.begin(); it != pendingLinks.end();) it = (it->second.exp < now) ? pendingLinks.erase(it) : std::next(it);
            pendingLinks[pid] = PendingLink{acc, st.popup, now + 600};
        }
        std::string avatar = me.value("avatar", "");
        std::string avatarUrl = avatar.empty() ? "https://cdn.discordapp.com/embed/avatars/0.png"
                                               : "https://cdn.discordapp.com/avatars/" + acc.id + "/" + avatar + ".png?size=128";
        html(res, "Activer ton statut Discord ?",
             "<div style='display:flex;align-items:center;gap:14px;margin:0 0 16px'>"
             "<img src='" + htmlEscape(avatarUrl) + "' alt='' width=56 height=56 style='border-radius:50%'>"
             "<div><b style='font-size:1.1em'>" + htmlEscape(acc.username) + "</b><br><span class=m>@" +
               htmlEscape(me.value("username", "")) + "</span></div></div>"
             "<p>Raidtech affichera sur le profil Discord de ce compte ce que tu regardes ou écoutes sur Raidtech Media Server "
             "(titre, épisode, affiche, progression). Tu pourras le mettre en pause ou le délier à tout moment.</p>"
             "<form method=post action='/link/confirm'><input type=hidden name=id value='" + pid + "'>"
             "<button>Confirmer</button></form>"
             "<form method=post action='/link/cancel'><input type=hidden name=id value='" + pid + "'>"
             "<button class=sec>Annuler</button></form>"
             "<p class=m>Ce n'est pas le bon compte ? Annule, change de compte sur discord.com, puis recommence.</p>");
    });

    srv.Post("/link/confirm", [html](const httplib::Request& req, httplib::Response& res) {
        PendingLink p;
        {
            std::lock_guard<std::mutex> l(stateMu);
            auto it = pendingLinks.find(req.get_param_value("id"));
            if (it == pendingLinks.end() || it->second.exp < nowSec()) {
                html(res, "Lien expiré", "<p>Cette demande a expiré. Recommence la liaison.</p>", 400);
                return;
            }
            p = it->second;
            pendingLinks.erase(it);
        }
        Account acc = p.acc;
        onMain([acc] {
            auto it = sessions.find(acc.id);
            Account a = acc;
            if (it != sessions.end()) a.presence = it->second->acc.presence;
            startSession(a);
        });
        logf("compte lié: " + acc.username + " (" + acc.id + ") → Jellyfin " + acc.jellyfinUserId);
        res.set_header("Set-Cookie", sessionCookie(acc.id));
        if (p.popup) { // liaison lancée depuis Jellyfin : on prévient la page Jellyfin et on ferme la fenêtre
            html(res, "Statut Discord activé ✅",
                 "<p>C'est fait, <b>" + htmlEscape(acc.username) + "</b> ! Ce que tu regardes s'affichera sur ton profil Discord.</p>"
                 "<p class=m>Cette fenêtre va se fermer.</p>"
                 "<script>try{window.opener&&window.opener.postMessage('raidtech-rpc:linked'," +
                   json(cfg.jellyfinPublicUrl).dump() + ")}catch(e){}setTimeout(function(){window.close()},2000)</script>");
            return;
        }
        res.set_redirect("/", 303);
    });

    srv.Post("/link/cancel", [html](const httplib::Request& req, httplib::Response& res) {
        bool popup = false;
        {
            std::lock_guard<std::mutex> l(stateMu);
            auto it = pendingLinks.find(req.get_param_value("id"));
            if (it != pendingLinks.end()) { popup = it->second.popup; pendingLinks.erase(it); } // jetons oubliés
        }
        html(res, "Liaison annulée", "<p>Rien n'a été activé.</p>" +
             std::string(popup ? "<p class=m>Tu peux fermer cette fenêtre.</p>"
                                 "<script>try{window.opener&&window.opener.postMessage('raidtech-rpc:cancelled'," +
                                   json(cfg.jellyfinPublicUrl).dump() + ")}catch(e){}setTimeout(function(){window.close()},1500)</script>"
                               : "<p><a class=btn href='/'>Retour</a></p>"));
    });

    srv.Post("/me/toggle", [](const httplib::Request& req, httplib::Response& res) {
        std::string me = cookieUser(req);
        if (!me.empty()) onMain([me] {
            auto it = sessions.find(me);
            if (it == sessions.end()) return;
            it->second->acc.presence = !it->second->acc.presence;
            saveAccounts();
            logf(me + ": partage " + (it->second->acc.presence ? "réactivé" : "mis en pause"));
            syncSession(*it->second);
        });
        res.set_redirect("/", 303);
    });

    srv.Post("/me/unlink", [](const httplib::Request& req, httplib::Response& res) {
        std::string me = cookieUser(req);
        if (!me.empty()) onMain([me] { removeSession(me, "à la demande de l'utilisateur"); });
        res.set_header("Set-Cookie", "rpc=; Path=/; Max-Age=0; HttpOnly; Secure; SameSite=Lax");
        res.set_redirect("/", 303);
    });

    // ---- API interne du plugin Jellyfin (secret partagé ; l'utilisateur est identifié par Jellyfin)
    // Le plugin authentifie l'utilisateur côté Jellyfin et transmet son UserId : le jeton Jellyfin
    // de l'utilisateur ne quitte jamais Jellyfin.
    auto pluginUser = [](const httplib::Request& req, httplib::Response& res) -> std::string {
        std::string s = req.get_header_value("X-Raidtech-Secret");
        if (cfg.pluginSecret.empty() || s.size() != cfg.pluginSecret.size() ||
            CRYPTO_memcmp(s.data(), cfg.pluginSecret.data(), s.size()) != 0) {
            res.status = 401;
            return "";
        }
        std::string u = normGuid(req.get_param_value("user"));
        if (u.size() != 32 || !std::all_of(u.begin(), u.end(), [](unsigned char c) { return std::isxdigit(c); })) {
            res.status = 400;
            return "";
        }
        return u;
    };
    auto jsonOut = [](httplib::Response& res, const json& j) {
        res.set_header("Cache-Control", "no-store");
        res.set_content(j.dump(), "application/json");
    };
    // Utilisateurs Jellyfin ayant un lien Discord dans le plugin TwoFactorAuth (cache 30 s).
    auto eligible = [](const std::string& jf) {
        static std::mutex mu;
        static std::set<std::string> cache;
        static int64_t at = 0;
        std::lock_guard<std::mutex> l(mu);
        if (nowSec() - at > 30) {
            LinkIndex idx = scanLinks();
            if (idx.ok) {
                cache.clear();
                for (auto& [sub, user] : idx.subjectToJellyfin) cache.insert(user);
                at = nowSec();
            }
        }
        return cache.count(jf) > 0;
    };
    // Exécute f sur la session liée à cet utilisateur Jellyfin (thread principal).
    auto withSession = [](const std::string& jf, std::function<void(Session&)> f) {
        return onMain([jf, f] {
            for (auto& [id, s] : sessions)
                if (s->acc.jellyfinUserId == jf) { f(*s); return true; }
            return false;
        });
    };

    srv.Get("/api/plugin/status", [=](const httplib::Request& req, httplib::Response& res) {
        std::string jf = pluginUser(req, res);
        if (jf.empty()) return;
        bool elig = eligible(jf);
        json j = onMain([jf] {
            json j = {{"linked", false}};
            for (auto& [id, s] : sessions) {
                if (s->acc.jellyfinUserId != jf) continue;
                const Account& a = s->acc;
                std::string sharing = !a.presence ? "paused" : (a.snoozeUntil > nowSec() ? "snoozed" : "on");
                j = {{"linked", true}, {"discordName", a.username}, {"sharing", sharing},
                     {"snoozeUntil", a.snoozeUntil > nowSec() ? a.snoozeUntil : 0}, {"connection", s->status},
                     {"now", nullptr}};
                if (!s->shownSig.empty())
                    j["now"] = {{"type", s->shown.type}, {"details", s->shown.details}, {"state", s->shown.state},
                                {"poster", s->shown.poster}, {"smallImage", s->shown.smallImage},
                                {"paused", s->shown.paused}};
                break;
            }
            return j;
        });
        j["eligible"] = elig;
        {
            std::lock_guard<std::mutex> l(prefsMu);
            auto p = userPrefs.find(jf);
            bool ask = p == userPrefs.end() || (!p->second.neverAsk && p->second.askAfter < nowSec());
            j["prompt"] = !j["linked"].get<bool>() && ask;
        }
        jsonOut(res, j);
    });

    srv.Post("/api/plugin/toggle", [=](const httplib::Request& req, httplib::Response& res) {
        std::string jf = pluginUser(req, res);
        if (jf.empty()) return;
        bool ok = withSession(jf, [](Session& s) {
            bool resume = !s.acc.presence || s.acc.snoozeUntil > nowSec();
            s.acc.presence = resume;
            s.acc.snoozeUntil = 0;
            saveAccounts();
            logf(s.acc.id + ": partage " + (resume ? "réactivé" : "mis en pause") + " (Jellyfin)");
            syncSession(s);
        });
        if (!ok) res.status = 404;
        else jsonOut(res, {{"ok", true}});
    });

    srv.Post("/api/plugin/snooze", [=](const httplib::Request& req, httplib::Response& res) {
        std::string jf = pluginUser(req, res);
        if (jf.empty()) return;
        int64_t minutes = std::clamp<int64_t>(std::atoll(req.get_param_value("minutes").c_str()), 0, 7 * 24 * 60);
        bool ok = withSession(jf, [minutes](Session& s) {
            s.acc.presence = true;
            s.acc.snoozeUntil = minutes > 0 ? nowSec() + minutes * 60 : 0;
            saveAccounts();
            logf(s.acc.id + ": pause temporaire " + (minutes > 0 ? std::to_string(minutes) + " min" : "annulée"));
            syncSession(s);
        });
        if (!ok) res.status = 404;
        else jsonOut(res, {{"ok", true}});
    });

    srv.Post("/api/plugin/unlink", [=](const httplib::Request& req, httplib::Response& res) {
        std::string jf = pluginUser(req, res);
        if (jf.empty()) return;
        bool ok = onMain([jf] {
            for (auto& [id, s] : sessions)
                if (s->acc.jellyfinUserId == jf) { removeSession(id, "depuis Jellyfin"); return true; }
            return false;
        });
        if (!ok) res.status = 404;
        else jsonOut(res, {{"ok", true}});
    });

    srv.Post("/api/plugin/link", [=](const httplib::Request& req, httplib::Response& res) {
        std::string jf = pluginUser(req, res);
        if (jf.empty()) return;
        std::string ticket = randomHex(16);
        {
            std::lock_guard<std::mutex> l(stateMu);
            linkTickets[ticket] = {jf, nowSec() + 600};
        }
        jsonOut(res, {{"url", cfg.publicUrl + "/link?ticket=" + ticket}});
    });

    srv.Post("/api/plugin/dismiss", [=](const httplib::Request& req, httplib::Response& res) {
        std::string jf = pluginUser(req, res);
        if (jf.empty()) return;
        bool never = req.get_param_value("mode") == "never";
        {
            std::lock_guard<std::mutex> l(prefsMu);
            UserPrefs& p = userPrefs[jf];
            if (never) p.neverAsk = true;
            else p.askAfter = nowSec() + 7 * 24 * 3600; // « Plus tard » : on redemande dans une semaine
        }
        savePrefs();
        jsonOut(res, {{"ok", true}});
    });

    // ---- administration (clé)
    srv.Get("/admin", [html](const httplib::Request& req, httplib::Response& res) {
        if (!adminAuthed(req)) { html(res, "Raidtech RPC", "<p>Accès refusé.</p>", 403); return; }
        const std::string k = urlEncode(req.get_param_value("k"));
        std::string rows = onMain([k] {
            std::string r;
            for (auto& [id, s] : sessions) {
                r += "<tr><td>" + htmlEscape(s->acc.username) + "<br><code>" + htmlEscape(id) + "</code></td><td><code>" +
                     htmlEscape(s->acc.jellyfinUserId.substr(0, 8)) + "</code></td><td>" + htmlEscape(s->status) + "</td><td>" +
                     (s->acc.presence ? "" : "<b>pause</b> ") + htmlEscape(s->nowLabel.empty() ? "—" : s->nowLabel) +
                     "<br><span class=m>" + htmlEscape(s->lastResult) + "</span></td><td>" +
                     std::to_string(std::max<int64_t>(0, s->acc.expiresAt - nowSec()) / 3600) + " h</td><td>"
                     "<a href='/admin/refresh?id=" + urlEncode(id) + "&k=" + k + "'>refresh</a> · "
                     "<a href='/admin/unlink?id=" + urlEncode(id) + "&k=" + k + "'>délier</a></td></tr>";
            }
            return r;
        });
        html(res, "Raidtech RPC — administration",
             "<table><tr><th>Discord</th><th>Jellyfin</th><th>SDK</th><th>Présence</th><th>Jeton</th><th></th></tr>" +
               (rows.empty() ? "<tr><td colspan=6>Aucun compte lié.</td></tr>" : rows) + "</table>");
    });
    srv.Get("/admin/refresh", [](const httplib::Request& req, httplib::Response& res) {
        if (!adminAuthed(req)) { res.status = 403; return; }
        std::string id = req.get_param_value("id");
        onMain([id] { scheduleRefresh(id); });
        res.set_redirect("/admin?k=" + urlEncode(req.get_param_value("k")));
    });
    srv.Get("/admin/unlink", [](const httplib::Request& req, httplib::Response& res) {
        if (!adminAuthed(req)) { res.status = 403; return; }
        std::string id = req.get_param_value("id");
        onMain([id] { removeSession(id, "par l'administrateur"); });
        res.set_redirect("/admin?k=" + urlEncode(req.get_param_value("k")));
    });
}

// ================================================================ main

int main()
{
    cfg.appId = std::strtoull(env("DISCORD_APP_ID", "0").c_str(), nullptr, 10);
    cfg.clientSecret = env("DISCORD_CLIENT_SECRET");
    cfg.publicUrl = env("RPC_PUBLIC_URL", "https://rpc.raidtech.xyz");
    cfg.redirectUri = cfg.publicUrl + "/oauth/callback";
    cfg.adminKey = env("RPC_ADMIN_KEY");
    cfg.dataDir = env("RPC_DATA_DIR", "/data");
    cfg.prompt = env("RPC_OAUTH_PROMPT", "none");
    cfg.jellyfinUrl = env("JELLYFIN_URL");
    cfg.jellyfinKey = env("JELLYFIN_API_KEY");
    cfg.jellyfinPublicUrl = env("JELLYFIN_PUBLIC_URL", "https://media.raidtech.xyz");
    cfg.authentikUrl = env("AUTHENTIK_URL", "https://authentication.raidtech.xyz");
    cfg.authentikToken = env("AUTHENTIK_TOKEN");
    cfg.authentikSource = env("AUTHENTIK_DISCORD_SOURCE", "discord");
    cfg.twofactorDir = env("TWOFACTOR_USERS_DIR", "/twofactor");
    cfg.oidcProviderId = env("JELLYFIN_OIDC_PROVIDER_ID", "connect-with-discord");
    cfg.pollSeconds = std::max(1, std::atoi(env("JELLYFIN_POLL_SECONDS", "1").c_str()));
    cfg.port = std::atoi(env("RPC_PORT", "8787").c_str());
    cfg.pluginSecret = env("RPC_PLUGIN_SECRET");
    if (!cfg.pluginSecret.empty() && cfg.pluginSecret.size() < 24) {
        logf("RPC_PLUGIN_SECRET trop court (>= 24 caractères), API du plugin désactivée");
        cfg.pluginSecret.clear();
    }

    std::vector<std::string> missing;
    if (!cfg.appId) missing.push_back("DISCORD_APP_ID");
    if (cfg.clientSecret.empty()) missing.push_back("DISCORD_CLIENT_SECRET");
    if (cfg.adminKey.size() < 16) missing.push_back("RPC_ADMIN_KEY (>= 16 caractères)");
    if (cfg.jellyfinUrl.empty()) missing.push_back("JELLYFIN_URL");
    if (cfg.jellyfinKey.empty()) missing.push_back("JELLYFIN_API_KEY");
    if (cfg.authentikToken.empty()) missing.push_back("AUTHENTIK_TOKEN");
    if (!missing.empty()) {
        std::string m;
        for (auto& x : missing) m += (m.empty() ? "" : ", ") + x;
        logf("configuration incomplète, variables manquantes : " + m);
        return 2;
    }
    mkdir(cfg.dataDir.c_str(), 0700);

    std::signal(SIGTERM, [](int) { stopping = true; });
    std::signal(SIGINT, [](int) { stopping = true; });

    logf("raidtech-rpc — app " + std::to_string(cfg.appId) + ", Jellyfin " + cfg.jellyfinUrl + ", liens " + cfg.twofactorDir);

    LinkIndex idx = scanLinks();
    if (idx.ok) logf("TwoFactorAuth : " + std::to_string(idx.subjectToJellyfin.size()) + " lien(s) " + cfg.oidcProviderId);
    else logf("ATTENTION TwoFactorAuth illisible : " + idx.error);

    loadPrefs();
    for (Account a : loadAccounts()) {
        if (a.jellyfinUserId.empty() || a.authentikUid.empty()) { // compte de l'étape 1 : on le rattache
            Resolution r = resolveDiscord(a.id);
            if (r.kind == Resolution::NotLinked) { logf(a.id + ": compte non rattachable, retiré (" + r.message + ")"); continue; }
            if (r.kind == Resolution::Ok) {
                a.jellyfinUserId = r.jellyfinUserId;
                a.authentikUid = r.uid;
            } else logf(a.id + ": rattachement reporté (" + r.message + ")"); // erreur temporaire : on garde le compte
        }
        if (a.expiresAt < nowSec() + 3600 && !a.refresh.empty()) {
            TokenResp t = tokenRequest({{"grant_type", "refresh_token"}, {"refresh_token", a.refresh}});
            if (t.ok) {
                a.access = t.access;
                if (!t.refresh.empty()) a.refresh = t.refresh;
                a.expiresAt = nowSec() + t.expiresIn;
                logf(a.id + ": jeton rafraîchi au démarrage");
            } else logf(a.id + ": refresh au démarrage ÉCHEC " + t.error);
        }
        startSession(a);
    }
    saveAccounts(); // retire du disque les comptes non rattachables

    httplib::Server srv;
    setupHttp(srv);
    backgroundThreads = 3;
    std::thread http([&] {
        logf("HTTP en écoute sur 0.0.0.0:" + std::to_string(cfg.port));
        srv.listen("0.0.0.0", cfg.port);
        --backgroundThreads;
    });
    std::thread poller(pollerLoop);
    std::thread revoker(revocationLoop);

    auto lastCheck = steady_clock::now();
    while (!stopping) {
        discordpp::RunCallbacks();
        drain();
        if (steady_clock::now() - lastCheck > minutes(5)) {
            lastCheck = steady_clock::now();
            for (auto& [id, s] : sessions)
                if (s->acc.expiresAt < nowSec() + 6 * 3600) scheduleRefresh(id);
        }
        std::this_thread::sleep_for(milliseconds(10));
    }

    logf("arrêt : effacement des présences et déconnexion");
    for (auto& [id, s] : sessions) {
        if (isReady(*s)) s->client->ClearRichPresence();
        s->client->Disconnect();
    }
    srv.stop();
    // On continue à traiter la file tant que des threads peuvent y attendre une réponse (onMain).
    auto until = steady_clock::now() + seconds(2);
    while (steady_clock::now() < until || backgroundThreads > 0) {
        discordpp::RunCallbacks();
        drain();
        std::this_thread::sleep_for(milliseconds(10));
    }
    http.join();
    poller.join();
    revoker.join();
    sessions.clear();
    retiredClients.clear();
    return 0;
}
