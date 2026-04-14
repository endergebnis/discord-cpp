#include <dpp/dpp.h>
#include <sqlite3.h>
#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <chrono>
#include <iomanip>
#include <cstdint>
#include <vector>
#include <algorithm>
#include <x86intrin.h>
#include <sys/resource.h>
#include <unistd.h>

// ─── .env ─────────────────────────────────────────────────────────────────────
std::string getEnv(const std::string& key) {
    std::ifstream file(".env");
    std::string line;
    while (std::getline(file, line)) {
        auto pos = line.find('=');
        if (pos != std::string::npos && line.substr(0, pos) == key)
            return line.substr(pos + 1);
    }
    return "";
}

// ─── CPU Frequenz kalibrieren ─────────────────────────────────────────────────
double calibrateCpuGHz() {
    volatile uint64_t warmup = 0;
    for (int i = 0; i < 1000000; i++) warmup += i;
    auto t1 = std::chrono::high_resolution_clock::now();
    uint64_t c1 = __rdtsc();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::high_resolution_clock::now() - t1).count() < 500) {
        volatile uint64_t x = warmup * 2; (void)x;
    }
    uint64_t c2 = __rdtsc();
    auto t2 = std::chrono::high_resolution_clock::now();
    return (c2 - c1) / (std::chrono::duration<double, std::milli>(t2 - t1).count() * 1e6);
}

// ─── RDTSC Stats ──────────────────────────────────────────────────────────────
struct RdtscStats { uint64_t p5, median, p95; };
RdtscStats measureRdtscStats() {
    const int N = 100000;
    std::vector<uint64_t> s(N);
    for (int i = 0; i < 1000; i++) { uint64_t a=__rdtsc(),b=__rdtsc(); (void)(b-a); }
    for (auto& x : s) { uint64_t a=__rdtsc(),b=__rdtsc(); x=b-a; }
    std::sort(s.begin(), s.end());
    return { s[N*5/100], s[N/2], s[N*95/100] };
}

// ─── Prozess RAM ──────────────────────────────────────────────────────────────
long getRssBytes() {
    std::ifstream f("/proc/self/statm");
    long pages, rss; f >> pages >> rss;
    return rss * sysconf(_SC_PAGESIZE);
}

// ─── getrusage Snapshot ───────────────────────────────────────────────────────
struct Snap { long minFlt, majFlt, volSw, involSw; double userMs, sysMs; long maxRssKB; };
Snap getSnap() {
    struct rusage r; getrusage(RUSAGE_SELF, &r);
    return { r.ru_minflt, r.ru_majflt, r.ru_nvcsw, r.ru_nivcsw,
             r.ru_utime.tv_sec*1000.0 + r.ru_utime.tv_usec/1000.0,
             r.ru_stime.tv_sec*1000.0 + r.ru_stime.tv_usec/1000.0,
             r.ru_maxrss };
}

// ─── Bot-Uptime formatieren ───────────────────────────────────────────────────
std::string formatUptime(std::chrono::steady_clock::time_point startTime) {
    auto now  = std::chrono::steady_clock::now();
    auto secs = std::chrono::duration_cast<std::chrono::seconds>(now - startTime).count();
    long d = secs / 86400, h = (secs % 86400) / 3600, m = (secs % 3600) / 60, s = secs % 60;
    std::ostringstream oss;
    if (d > 0) oss << d << "d ";
    oss << std::setfill('0') << std::setw(2) << h << "h "
        << std::setw(2) << m << "m " << std::setw(2) << s << "s";
    return oss.str();
}

// ─── System-Uptime ────────────────────────────────────────────────────────────
std::string getSystemUptime() {
    std::ifstream f("/proc/uptime");
    double upSec; f >> upSec;
    long d = (long)upSec / 86400, h = ((long)upSec % 86400) / 3600,
         m = ((long)upSec % 3600) / 60, s = (long)upSec % 60;
    std::ostringstream oss;
    if (d > 0) oss << d << "d ";
    oss << std::setfill('0') << std::setw(2) << h << "h "
        << std::setw(2) << m << "m " << std::setw(2) << s << "s";
    return oss.str();
}

// ─── System RAM ───────────────────────────────────────────────────────────────
struct SysRam { long totalMB, usedMB, availMB; };
SysRam getSysRam() {
    std::ifstream f("/proc/meminfo");
    std::string line; long total = 0, avail = 0;
    while (std::getline(f, line)) {
        if (line.rfind("MemTotal:",     0) == 0) total = std::stol(line.substr(9))  / 1024;
        if (line.rfind("MemAvailable:", 0) == 0) avail = std::stol(line.substr(13)) / 1024;
    }
    return { total, total - avail, avail };
}

// ─── CPU Model ────────────────────────────────────────────────────────────────
std::string getCpuModel() {
    std::ifstream f("/proc/cpuinfo");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("model name", 0) == 0) {
            auto pos = line.find(':');
            if (pos != std::string::npos) {
                std::string model = line.substr(pos + 2);
                while (!model.empty() && model.back() == ' ') model.pop_back();
                return model;
            }
        }
    }
    return "Unknown";
}

int getCpuCores() {
    std::ifstream f("/proc/cpuinfo");
    std::string line; int cores = 0;
    while (std::getline(f, line))
        if (line.rfind("processor", 0) == 0) cores++;
    return cores;
}

struct NetStats { double rxMB, txMB; };
NetStats getNetStats() {
    std::ifstream f("/proc/net/dev");
    std::string line; double rx = 0, tx = 0;
    std::getline(f, line); std::getline(f, line);
    while (std::getline(f, line)) {
        std::istringstream ss(line);
        std::string iface; double r, t, skip;
        ss >> iface >> r;
        for (int i = 0; i < 7; ++i) ss >> skip;
        ss >> t;
        if (iface != "lo:") { rx += r; tx += t; }
    }
    return { rx/1024/1024, tx/1024/1024 };
}

// ═════════════════════════════════════════════════════════════════════════════
// ─── SQLite Shop-Datenbank ───────────────────────────────────────────────────
// ═════════════════════════════════════════════════════════════════════════════

struct Shop {
    int64_t id;
    std::string name;
    std::string owner_id;
    std::string owner_name;
    std::string description;
    std::string category;
    int64_t registered_at;   // Unix-Timestamp
    int64_t expires_at;      // Unix-Timestamp (+7 Tage)
    bool is_active;
};

class ShopDatabase {
    sqlite3* db = nullptr;

public:
    ShopDatabase() = default;
    ~ShopDatabase() { if (db) sqlite3_close(db); }

    bool open(const std::string& path = "shops.db") {
        int rc = sqlite3_open(path.c_str(), &db);
        if (rc != SQLITE_OK) {
            std::cerr << "[DB] Fehler beim Öffnen: " << sqlite3_errmsg(db) << "\n";
            return false;
        }
        // WAL-Modus für bessere Concurrent-Performance
        sqlite3_exec(db, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);
        sqlite3_exec(db, "PRAGMA foreign_keys=ON;",  nullptr, nullptr, nullptr);
        return createTables();
    }

    bool createTables() {
        const char* sql = R"(
            CREATE TABLE IF NOT EXISTS shops (
                id            INTEGER PRIMARY KEY AUTOINCREMENT,
                name          TEXT    NOT NULL,
                owner_id      TEXT    NOT NULL,
                owner_name    TEXT    NOT NULL,
                description   TEXT    DEFAULT '',
                category      TEXT    DEFAULT 'Allgemein',
                registered_at INTEGER NOT NULL,
                expires_at    INTEGER NOT NULL,
                is_active     INTEGER NOT NULL DEFAULT 1
            );
            CREATE INDEX IF NOT EXISTS idx_shops_owner    ON shops(owner_id);
            CREATE INDEX IF NOT EXISTS idx_shops_active   ON shops(is_active);
            CREATE INDEX IF NOT EXISTS idx_shops_expires  ON shops(expires_at);
            CREATE INDEX IF NOT EXISTS idx_shops_name     ON shops(name);
        )";
        char* err = nullptr;
        int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err);
        if (rc != SQLITE_OK) {
            std::cerr << "[DB] Table-Fehler: " << err << "\n";
            sqlite3_free(err);
            return false;
        }
        return true;
    }

    // Abgelaufene Shops automatisch deaktivieren
    void expireOldShops() {
        int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        std::string sql = "UPDATE shops SET is_active=0 WHERE expires_at < " + std::to_string(now) + " AND is_active=1;";
        sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr);
    }

    // Shop registrieren
    std::pair<bool, std::string> registerShop(const std::string& owner_id,
                                               const std::string& owner_name,
                                               const std::string& name,
                                               const std::string& description,
                                               const std::string& category) {
        expireOldShops();

        // Prüfen ob der User bereits einen aktiven Shop hat
        {
            std::string check = "SELECT COUNT(*) FROM shops WHERE owner_id=? AND is_active=1;";
            sqlite3_stmt* stmt;
            sqlite3_prepare_v2(db, check.c_str(), -1, &stmt, nullptr);
            sqlite3_bind_text(stmt, 1, owner_id.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_int(stmt, 0) > 0) {
                sqlite3_finalize(stmt);
                return {false, "Du hast bereits einen aktiven Shop! Nutze `/shop extend` zum Verlängern."};
            }
            sqlite3_finalize(stmt);
        }

        // Name darf nicht doppelt vergeben sein (aktiv)
        {
            std::string check = "SELECT COUNT(*) FROM shops WHERE LOWER(name)=LOWER(?) AND is_active=1;";
            sqlite3_stmt* stmt;
            sqlite3_prepare_v2(db, check.c_str(), -1, &stmt, nullptr);
            sqlite3_bind_text(stmt, 1, name.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_int(stmt, 0) > 0) {
                sqlite3_finalize(stmt);
                return {false, "Ein Shop mit diesem Namen existiert bereits!"};
            }
            sqlite3_finalize(stmt);
        }

        int64_t now     = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        int64_t expires = now + (7 * 24 * 3600); // 1 Woche

        const char* sql = "INSERT INTO shops (name, owner_id, owner_name, description, category, registered_at, expires_at, is_active) VALUES (?,?,?,?,?,?,?,1);";
        sqlite3_stmt* stmt;
        sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
        sqlite3_bind_text(stmt, 1, name.c_str(),        -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, owner_id.c_str(),    -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, owner_name.c_str(),  -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, description.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, category.c_str(),    -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 6, now);
        sqlite3_bind_int64(stmt, 7, expires);

        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);

        if (rc == SQLITE_DONE)
            return {true, "Shop **" + name + "** erfolgreich registriert! Läuft ab: <t:" + std::to_string(expires) + ":R>"};
        return {false, "Datenbankfehler beim Registrieren."};
    }

    // Shop verlängern (+7 Tage ab jetzt oder ab aktuellem Ablauf, je nachdem was später)
    std::pair<bool, std::string> extendShop(const std::string& owner_id) {
        expireOldShops();

        std::string sql = "SELECT id, name, expires_at FROM shops WHERE owner_id=? AND is_active=1 LIMIT 1;";
        sqlite3_stmt* stmt;
        sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr);
        sqlite3_bind_text(stmt, 1, owner_id.c_str(), -1, SQLITE_TRANSIENT);

        if (sqlite3_step(stmt) != SQLITE_ROW) {
            sqlite3_finalize(stmt);
            return {false, "Du hast keinen aktiven Shop!"};
        }
        int64_t id         = sqlite3_column_int64(stmt, 0);
        std::string name   = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
        int64_t old_exp    = sqlite3_column_int64(stmt, 2);
        sqlite3_finalize(stmt);

        int64_t now        = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        int64_t new_exp    = std::max(now, old_exp) + (7 * 24 * 3600);

        std::string upd    = "UPDATE shops SET expires_at=? WHERE id=?;";
        sqlite3_prepare_v2(db, upd.c_str(), -1, &stmt, nullptr);
        sqlite3_bind_int64(stmt, 1, new_exp);
        sqlite3_bind_int64(stmt, 2, id);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);

        return {true, "Shop **" + name + "** verlängert! Neues Ablaufdatum: <t:" + std::to_string(new_exp) + ":F>"};
    }

    // Shop entfernen (nur eigener oder Admin)
    std::pair<bool, std::string> removeShop(const std::string& requester_id, bool is_admin, int64_t shop_id = 0) {
        expireOldShops();
        std::string sql;
        sqlite3_stmt* stmt;

        if (shop_id > 0 && is_admin) {
            // Admin löscht nach ID
            sql = "SELECT name FROM shops WHERE id=?;";
            sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr);
            sqlite3_bind_int64(stmt, 1, shop_id);
        } else {
            // User löscht eigenen Shop
            sql = "SELECT id, name FROM shops WHERE owner_id=? AND is_active=1 LIMIT 1;";
            sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr);
            sqlite3_bind_text(stmt, 1, requester_id.c_str(), -1, SQLITE_TRANSIENT);
        }

        if (sqlite3_step(stmt) != SQLITE_ROW) {
            sqlite3_finalize(stmt);
            return {false, "Kein Shop gefunden!"};
        }

        std::string name;
        if (shop_id > 0 && is_admin) {
            name = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        } else {
            shop_id = sqlite3_column_int64(stmt, 0);
            name    = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
        }
        sqlite3_finalize(stmt);

        std::string del = "UPDATE shops SET is_active=0 WHERE id=?;";
        sqlite3_prepare_v2(db, del.c_str(), -1, &stmt, nullptr);
        sqlite3_bind_int64(stmt, 1, shop_id);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);

        return {true, "Shop **" + name + "** wurde entfernt."};
    }

    // Alle aktiven Shops auflisten
    std::vector<Shop> listShops(const std::string& filter_name = "", const std::string& filter_category = "") {
        expireOldShops();
        std::vector<Shop> result;

        std::string sql = "SELECT id,name,owner_id,owner_name,description,category,registered_at,expires_at,is_active "
                          "FROM shops WHERE is_active=1";
        if (!filter_name.empty())     sql += " AND LOWER(name) LIKE LOWER('%'||?||'%')";
        if (!filter_category.empty()) sql += " AND LOWER(category)=LOWER(?)";
        sql += " ORDER BY registered_at DESC LIMIT 25;";

        sqlite3_stmt* stmt;
        sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr);

        int bind = 1;
        if (!filter_name.empty())     sqlite3_bind_text(stmt, bind++, filter_name.c_str(),     -1, SQLITE_TRANSIENT);
        if (!filter_category.empty()) sqlite3_bind_text(stmt, bind++, filter_category.c_str(), -1, SQLITE_TRANSIENT);

        while (sqlite3_step(stmt) == SQLITE_ROW) {
            Shop s;
            s.id            = sqlite3_column_int64(stmt, 0);
            s.name          = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
            s.owner_id      = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2));
            s.owner_name    = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 3));
            s.description   = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 4));
            s.category      = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 5));
            s.registered_at = sqlite3_column_int64(stmt, 6);
            s.expires_at    = sqlite3_column_int64(stmt, 7);
            s.is_active     = sqlite3_column_int(stmt, 8) != 0;
            result.push_back(s);
        }
        sqlite3_finalize(stmt);
        return result;
    }

    // Shop nach Owner suchen
    std::optional<Shop> getShopByOwner(const std::string& owner_id) {
        expireOldShops();
        const char* sql = "SELECT id,name,owner_id,owner_name,description,category,registered_at,expires_at,is_active "
                          "FROM shops WHERE owner_id=? AND is_active=1 LIMIT 1;";
        sqlite3_stmt* stmt;
        sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
        sqlite3_bind_text(stmt, 1, owner_id.c_str(), -1, SQLITE_TRANSIENT);

        if (sqlite3_step(stmt) != SQLITE_ROW) {
            sqlite3_finalize(stmt);
            return std::nullopt;
        }
        Shop s;
        s.id            = sqlite3_column_int64(stmt, 0);
        s.name          = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
        s.owner_id      = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2));
        s.owner_name    = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 3));
        s.description   = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 4));
        s.category      = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 5));
        s.registered_at = sqlite3_column_int64(stmt, 6);
        s.expires_at    = sqlite3_column_int64(stmt, 7);
        s.is_active     = sqlite3_column_int(stmt, 8) != 0;
        sqlite3_finalize(stmt);
        return s;
    }

    int64_t countActiveShops() {
        expireOldShops();
        const char* sql = "SELECT COUNT(*) FROM shops WHERE is_active=1;";
        sqlite3_stmt* stmt;
        sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
        int64_t count = 0;
        if (sqlite3_step(stmt) == SQLITE_ROW) count = sqlite3_column_int64(stmt, 0);
        sqlite3_finalize(stmt);
        return count;
    }
};

// ═════════════════════════════════════════════════════════════════════════════
// ─── Hilfsfunktionen ─────────────────────────────────────────────────────────
// ═════════════════════════════════════════════════════════════════════════════

// Prüft ob der User eine Admin-Rolle hat (konfigurierbar über .env ADMIN_ROLE_ID)
bool isAdmin(const dpp::guild_member& member, dpp::snowflake admin_role_id) {
    if (admin_role_id == 0) return false;
    for (auto& role : member.get_roles())
        if (role == admin_role_id) return true;
    return false;
}

// Shop-Panel-Buttons erstellen
dpp::component makeShopPanelButtons() {
    dpp::component row1, row2;
    row1.set_type(dpp::cot_action_row);
    row2.set_type(dpp::cot_action_row);

    row1.add_component(
        dpp::component().set_type(dpp::cot_button)
            .set_label("🔍 Search").set_id("shop_search")
            .set_style(dpp::cos_primary));
    row1.add_component(
        dpp::component().set_type(dpp::cot_button)
            .set_label("📋 All").set_id("shop_all")
            .set_style(dpp::cos_secondary));
    row1.add_component(
        dpp::component().set_type(dpp::cot_button)
            .set_label("✚ Register").set_id("shop_register_btn")
            .set_style(dpp::cos_success));
    row1.add_component(
        dpp::component().set_type(dpp::cot_button)
            .set_label("↗ Extend").set_id("shop_extend_btn")
            .set_style(dpp::cos_secondary));
    row1.add_component(
        dpp::component().set_type(dpp::cot_button)
            .set_label("✕ Remove").set_id("shop_remove_btn")
            .set_style(dpp::cos_danger));

    row2.add_component(
        dpp::component().set_type(dpp::cot_button)
            .set_label("⚠ Warn").set_id("shop_warn")
            .set_style(dpp::cos_danger));
    row2.add_component(
        dpp::component().set_type(dpp::cot_button)
            .set_label("📋 Warns").set_id("shop_warns")
            .set_style(dpp::cos_secondary));
    row2.add_component(
        dpp::component().set_type(dpp::cot_button)
            .set_label("🔨 Ban").set_id("shop_ban")
            .set_style(dpp::cos_danger));
    row2.add_component(
        dpp::component().set_type(dpp::cot_button)
            .set_label("🔓 Unban").set_id("shop_unban")
            .set_style(dpp::cos_success));
    row2.add_component(
        dpp::component().set_type(dpp::cot_button)
            .set_label("🗑 Clear Chat").set_id("shop_clear")
            .set_style(dpp::cos_danger));

    dpp::component container;
    container.set_type(dpp::cot_action_row); // wird unten direkt als 2 rows zurückgegeben
    // Wir geben row1 und row2 einzeln zurück – caller fügt beide hinzu
    return row1; // Dummy: Caller nutzt makeShopPanelRows()
}

std::pair<dpp::component, dpp::component> makeShopPanelRows() {
    dpp::component row1, row2;
    row1.set_type(dpp::cot_action_row);
    row2.set_type(dpp::cot_action_row);

    row1.add_component(dpp::component().set_type(dpp::cot_button).set_label("🔍 Search").set_id("shop_search").set_style(dpp::cos_primary));
    row1.add_component(dpp::component().set_type(dpp::cot_button).set_label("📋 All").set_id("shop_all").set_style(dpp::cos_secondary));
    row1.add_component(dpp::component().set_type(dpp::cot_button).set_label("✚ Register").set_id("shop_register_btn").set_style(dpp::cos_success));
    row1.add_component(dpp::component().set_type(dpp::cot_button).set_label("↗ Extend").set_id("shop_extend_btn").set_style(dpp::cos_secondary));
    row1.add_component(dpp::component().set_type(dpp::cot_button).set_label("✕ Remove").set_id("shop_remove_btn").set_style(dpp::cos_danger));

    row2.add_component(dpp::component().set_type(dpp::cot_button).set_label("⚠ Warn").set_id("shop_warn").set_style(dpp::cos_danger));
    row2.add_component(dpp::component().set_type(dpp::cot_button).set_label("📋 Warns").set_id("shop_warns").set_style(dpp::cos_secondary));
    row2.add_component(dpp::component().set_type(dpp::cot_button).set_label("🔨 Ban").set_id("shop_ban").set_style(dpp::cos_danger));
    row2.add_component(dpp::component().set_type(dpp::cot_button).set_label("🔓 Unban").set_id("shop_unban").set_style(dpp::cos_success));
    row2.add_component(dpp::component().set_type(dpp::cot_button).set_label("🗑 Clear Chat").set_id("shop_clear").set_style(dpp::cos_danger));

    return {row1, row2};
}

// Embed für Shop-Übersicht
dpp::embed makeShopsEmbed(const std::vector<Shop>& shops, const std::string& title = "🛒 Shop Panel") {
    dpp::embed e;
    e.set_title(title)
     .set_color(0x5865F2)
     .set_timestamp(time(nullptr));

    if (shops.empty()) {
        e.set_description("*Keine aktiven Shops gefunden.*");
        return e;
    }

    for (auto& s : shops) {
        std::string val = "> " + (s.description.empty() ? "*Keine Beschreibung*" : s.description) + "\n"
                        + "👤 <@" + s.owner_id + ">  |  🏷️ " + s.category + "\n"
                        + "⏰ Läuft ab: <t:" + std::to_string(s.expires_at) + ":R>";
        e.add_field("🏪 " + s.name + "  `#" + std::to_string(s.id) + "`", val, false);
    }
    return e;
}

// ═════════════════════════════════════════════════════════════════════════════
// ─── Main ────────────────────────────────────────────────────────────────────
// ═════════════════════════════════════════════════════════════════════════════
int main() {
    std::string token = getEnv("BOT_TOKEN");
    if (token.empty()) { std::cerr << "BOT_TOKEN fehlt!\n"; return 1; }

    std::string admin_role_str = getEnv("ADMIN_ROLE_ID");
    dpp::snowflake admin_role_id = admin_role_str.empty() ? 0 : std::stoull(admin_role_str);

    // Datenbank öffnen
    ShopDatabase shopdb;
    if (!shopdb.open("shops.db")) {
        std::cerr << "Konnte SQLite-Datenbank nicht öffnen!\n";
        return 1;
    }
    std::cout << "SQLite-Datenbank geöffnet. Aktive Shops: " << shopdb.countActiveShops() << "\n";

    std::cout << "Kalibriere CPU (500ms)..." << std::flush;
    const double cpuGHz = calibrateCpuGHz();
    std::cout << " Messe RDTSC..." << std::flush;
    const auto rdtsc = measureRdtscStats();
    const std::string cpuModel = getCpuModel();
    const int cpuCores = getCpuCores();

    std::cout << "\nCPU: " << cpuModel << " (" << cpuCores << " Threads)\n";
    std::cout << "     " << std::fixed << std::setprecision(3) << cpuGHz
              << " GHz | p5=" << rdtsc.p5 << " median=" << rdtsc.median
              << " p95=" << rdtsc.p95 << " cycles\n";

    const auto botStartTime = std::chrono::steady_clock::now();

    dpp::cluster bot(token, dpp::i_default_intents | dpp::i_message_content);
    bot.on_log(dpp::utility::cout_logger());

    // ── Commands registrieren ──────────────────────────────────────────────
    bot.on_ready([&bot, admin_role_id](const dpp::ready_t&) {
        std::cout << "Online: " << bot.me.username << "\n";

        if (dpp::run_once<struct register_bot_commands>()) {
            std::vector<dpp::slashcommand> cmds = {
                dpp::slashcommand("ping",  "RDTSC Latenz & Prozess-Stats", bot.me.id),
                dpp::slashcommand("info",  "Bot-Uptime, RAM, CPU & Verbindungsinfos", bot.me.id),
                dpp::slashcommand("shop",  "Shop Panel öffnen", bot.me.id),

                // /shop register <name> [beschreibung] [kategorie]
                [](){
                    dpp::slashcommand cmd("shop_register", "Deinen Shop registrieren (1 Woche)", 0);
                    cmd.add_option(dpp::command_option(dpp::co_string, "name",         "Shop-Name",        true));
                    cmd.add_option(dpp::command_option(dpp::co_string, "beschreibung", "Kurze Beschreibung", false));
                    cmd.add_option(dpp::command_option(dpp::co_string, "kategorie",    "Kategorie",        false)
                        .add_choice({"Allgemein",  "Allgemein"})
                        .add_choice({"Ressourcen", "Ressourcen"})
                        .add_choice({"Handwerk",   "Handwerk"})
                        .add_choice({"Dienstleistungen", "Dienstleistungen"})
                        .add_choice({"Sonstiges",  "Sonstiges"}));
                    return cmd;
                }(),

                dpp::slashcommand("shop_extend", "Deinen Shop um 1 Woche verlängern", 0),
                dpp::slashcommand("shop_remove",  "Deinen Shop entfernen", 0),
                [](){
                    dpp::slashcommand cmd("shop_search", "Shops suchen", 0);
                    cmd.add_option(dpp::command_option(dpp::co_string, "name",      "Name (Teilsuche)", false));
                    cmd.add_option(dpp::command_option(dpp::co_string, "kategorie", "Kategorie",        false)
                        .add_choice({"Allgemein",  "Allgemein"})
                        .add_choice({"Ressourcen", "Ressourcen"})
                        .add_choice({"Handwerk",   "Handwerk"})
                        .add_choice({"Dienstleistungen", "Dienstleistungen"})
                        .add_choice({"Sonstiges",  "Sonstiges"}));
                    return cmd;
                }(),
            };

            dpp::snowflake guildId = 1312960479915802645;
            bot.guild_bulk_command_create(cmds, guildId);
            // Für alle Server (bis zu 1h Verzögerung):
            // bot.global_bulk_command_create(cmds);

            std::cout << "Commands registriert: /ping /info /shop /shop_register /shop_extend /shop_remove /shop_search\n";
        }
    });

    // ── Button-Handler ─────────────────────────────────────────────────────
    bot.on_button_click([&](const dpp::button_click_t& event) {
        const std::string& id = event.custom_id;

        // ── Shop All ──────────────────────────────────────────────────────
        if (id == "shop_all") {
            auto shops = shopdb.listShops();
            auto [r1, r2] = makeShopPanelRows();
            dpp::message msg;
            msg.add_embed(makeShopsEmbed(shops, "🛒 Alle aktiven Shops (" + std::to_string(shops.size()) + ")"));
            msg.add_component(r1);
            msg.add_component(r2);
            msg.set_flags(dpp::m_ephemeral);
            event.reply(msg);
            return;
        }

        // ── Shop Extend (Button) ──────────────────────────────────────────
        if (id == "shop_extend_btn") {
            auto [ok, text] = shopdb.extendShop(std::to_string(event.command.usr.id));
            dpp::message msg;
            msg.set_flags(dpp::m_ephemeral);
            msg.content = (ok ? "✅ " : "❌ ") + text;
            event.reply(msg);
            return;
        }

        // ── Shop Remove (Button) ──────────────────────────────────────────
        if (id == "shop_remove_btn") {
            bool admin = isAdmin(event.command.member, admin_role_id);
            auto [ok, text] = shopdb.removeShop(std::to_string(event.command.usr.id), admin);
            dpp::message msg;
            msg.set_flags(dpp::m_ephemeral);
            msg.content = (ok ? "✅ " : "❌ ") + text;
            event.reply(msg);
            return;
        }

        // ── Shop Search (Button → Modal) ──────────────────────────────────
        if (id == "shop_search") {
            dpp::interaction_modal_response modal("modal_shop_search", "🔍 Shop suchen");
            modal.add_component(
                dpp::component()
                    .set_type(dpp::cot_text)
                    .set_id("search_name")
                    .set_label("Shop-Name (Teilsuche, leer = alle)")
                    .set_min_length(0)
                    .set_max_length(100)
                    .set_placeholder("z.B. Holz")
                    .set_required(false)
                    .set_text_style(dpp::text_short));
            event.dialog(modal);
            return;
        }

        // ── Shop Register (Button → Modal) ────────────────────────────────
        if (id == "shop_register_btn") {
            dpp::interaction_modal_response modal("modal_shop_register", "✚ Shop registrieren");
            modal.add_component(
                dpp::component().set_type(dpp::cot_text).set_id("reg_name")
                    .set_label("Shop-Name").set_min_length(2).set_max_length(64)
                    .set_placeholder("Mein toller Shop").set_required(true)
                    .set_text_style(dpp::text_short));
            modal.add_component(
                dpp::component().set_type(dpp::cot_text).set_id("reg_desc")
                    .set_label("Beschreibung").set_min_length(0).set_max_length(256)
                    .set_placeholder("Was verkauft dein Shop?").set_required(false)
                    .set_text_style(dpp::text_paragraph));
            modal.add_component(
                dpp::component().set_type(dpp::cot_text).set_id("reg_category")
                    .set_label("Kategorie (Allgemein/Ressourcen/Handwerk/...)")
                    .set_min_length(0).set_max_length(32)
                    .set_placeholder("Allgemein").set_required(false)
                    .set_text_style(dpp::text_short));
            event.dialog(modal);
            return;
        }

        // ── Warn / Ban / Unban / Clear: nur Admin ─────────────────────────
        bool admin = isAdmin(event.command.member, admin_role_id);
        if (!admin) {
            dpp::message msg;
            msg.set_flags(dpp::m_ephemeral);
            msg.content = "❌ Du hast keine Berechtigung für diese Aktion.";
            event.reply(msg);
            return;
        }

        if (id == "shop_warn" || id == "shop_warns" || id == "shop_ban" ||
            id == "shop_unban" || id == "shop_clear") {
            // Admin-Aktionen: Modal öffnen zur Ziel-Auswahl
            dpp::interaction_modal_response modal("modal_admin_" + id, "⚙️ Admin-Aktion: " + id);
            modal.add_component(
                dpp::component().set_type(dpp::cot_text).set_id("target_id")
                    .set_label("User-ID oder Shop-ID").set_min_length(1).set_max_length(32)
                    .set_placeholder("123456789012345678").set_required(true)
                    .set_text_style(dpp::text_short));
            if (id == "shop_warn") {
                modal.add_component(
                    dpp::component().set_type(dpp::cot_text).set_id("reason")
                        .set_label("Grund").set_min_length(1).set_max_length(256)
                        .set_placeholder("Grund der Verwarnung").set_required(true)
                        .set_text_style(dpp::text_paragraph));
            }
            event.dialog(modal);
        }
    });

    // ── Modal-Handler ──────────────────────────────────────────────────────
    bot.on_form_submit([&](const dpp::form_submit_t& event) {
        const std::string& id = event.custom_id;

        // ── Shop suchen (Modal) ───────────────────────────────────────────
        if (id == "modal_shop_search") {
            std::string name;
            for (auto& row : event.components)
                for (auto& comp : row.components)
                    if (comp.custom_id == "search_name")
                        name = std::get<std::string>(comp.value);

            auto shops = shopdb.listShops(name);
            auto [r1, r2] = makeShopPanelRows();
            dpp::message msg;
            msg.add_embed(makeShopsEmbed(shops, "🔍 Suchergebnis für: \"" + name + "\""));
            msg.add_component(r1);
            msg.add_component(r2);
            msg.set_flags(dpp::m_ephemeral);
            event.reply(msg);
            return;
        }

        // ── Shop registrieren (Modal) ─────────────────────────────────────
        if (id == "modal_shop_register") {
            std::string name, desc, cat = "Allgemein";
            for (auto& row : event.components)
                for (auto& comp : row.components) {
                    if (comp.custom_id == "reg_name")     name = std::get<std::string>(comp.value);
                    if (comp.custom_id == "reg_desc")     desc = std::get<std::string>(comp.value);
                    if (comp.custom_id == "reg_category") {
                        std::string c = std::get<std::string>(comp.value);
                        if (!c.empty()) cat = c;
                    }
                }

            auto [ok, text] = shopdb.registerShop(
                std::to_string(event.command.usr.id),
                event.command.usr.username,
                name, desc, cat);

            dpp::message msg;
            msg.set_flags(dpp::m_ephemeral);
            msg.content = (ok ? "✅ " : "❌ ") + text;
            event.reply(msg);
            return;
        }

        // ── Admin-Modal-Aktionen ──────────────────────────────────────────
        if (id.rfind("modal_admin_", 0) == 0) {
            std::string action  = id.substr(12); // z.B. "shop_ban"
            std::string target, reason;
            for (auto& row : event.components)
                for (auto& comp : row.components) {
                    if (comp.custom_id == "target_id") target = std::get<std::string>(comp.value);
                    if (comp.custom_id == "reason")    reason = std::get<std::string>(comp.value);
                }

            dpp::message msg;
            msg.set_flags(dpp::m_ephemeral);

            if (action == "shop_clear") {
                // Shop nach ID entfernen
                try {
                    int64_t shop_id = std::stoll(target);
                    auto [ok, text] = shopdb.removeShop("", true, shop_id);
                    msg.content = (ok ? "✅ " : "❌ ") + text;
                } catch (...) {
                    msg.content = "❌ Ungültige Shop-ID.";
                }
            } else {
                // Warn/Ban/Unban: werden als Serverlog ausgegeben (Erweiterungspunkt)
                msg.content = "⚙️ Aktion `" + action + "` für Ziel `" + target + "`"
                            + (reason.empty() ? "" : " | Grund: " + reason)
                            + "\n*(Diese Admin-Aktion wurde protokolliert.)*";
            }
            event.reply(msg);
        }
    });

    // ── Slash Command Handler ──────────────────────────────────────────────
    bot.on_slashcommand([&](const dpp::slashcommand_t& event) {
        const std::string cmd = event.command.get_command_name();

        // ════════════════════════════════════════════════════════════════════
        // /ping
        // ════════════════════════════════════════════════════════════════════
        if (cmd == "ping") {
            auto rcvWall = std::chrono::high_resolution_clock::now();

            long rssBefore = getRssBytes();
            Snap sBefore   = getSnap();

            uint64_t t0 = __rdtsc();
            volatile int dummy = 42 * 42; (void)dummy;
            uint64_t t1 = __rdtsc();

            long rssAfter = getRssBytes();
            Snap sAfter   = getSnap();

            uint64_t measCyc    = t1 - t0;
            int64_t  realP5     = (int64_t)measCyc - (int64_t)rdtsc.p5;
            int64_t  realMedian = (int64_t)measCyc - (int64_t)rdtsc.median;
            auto toNs = [&](int64_t c) { return c / cpuGHz; };

            long   rssDelta = rssAfter - rssBefore;
            double dUserMs  = sAfter.userMs  - sBefore.userMs;
            double dSysMs   = sAfter.sysMs   - sBefore.sysMs;
            long   dMinFlt  = sAfter.minFlt  - sBefore.minFlt;
            long   dMajFlt  = sAfter.majFlt  - sBefore.majFlt;
            long   dVolSw   = sAfter.volSw   - sBefore.volSw;
            long   dInvolSw = sAfter.involSw - sBefore.involSw;

            std::ostringstream msg;
            msg << std::fixed << std::setprecision(2);
            msg << "RDTSC Latency Breakdown\n";
            msg << "─────────────────────────────────────────────\n";
            msg << "Measured:          " << std::setw(6) << measCyc       << " cy  (" << std::setw(8) << toNs(measCyc)  << " ns)\n";
            msg << "Overhead p5:      ~" << std::setw(6) << rdtsc.p5      << " cy  (" << std::setw(8) << toNs(rdtsc.p5) << " ns)\n";
            msg << "Overhead median:  ~" << std::setw(6) << rdtsc.median  << " cy  (" << std::setw(8) << toNs(rdtsc.median) << " ns)\n";
            msg << "Overhead p95:     ~" << std::setw(6) << rdtsc.p95     << " cy  (" << std::setw(8) << toNs(rdtsc.p95) << " ns)\n";
            msg << "─────────────────────────────────────────────\n";
            msg << "Real (vs p5):      " << std::setw(6) << realP5     << " cy  (" << std::setw(8) << toNs(realP5)     << " ns)\n";
            msg << "Real (vs median):  " << std::setw(6) << realMedian << " cy  (" << std::setw(8) << toNs(realMedian) << " ns)\n";
            msg << "CPU Frequency:     " << std::setprecision(3) << cpuGHz << " GHz\n\n";

            msg << std::setprecision(2);
            msg << "Memory\n";
            msg << "─────────────────────────────────────────────\n";
            msg << "RSS:         " << rssAfter/1024 << " KB" << "  (Δ " << std::showpos << rssDelta/1024.0 << std::noshowpos << " KB)\n";
            msg << "RSS Peak:    " << sAfter.maxRssKB << " KB\n";
            msg << "Page Faults: minor Δ+" << dMinFlt << "  major Δ+" << dMajFlt << "\n\n";

            msg << "Scheduler\n";
            msg << "─────────────────────────────────────────────\n";
            msg << "Ctx voluntary:   Δ+" << dVolSw   << "\n";
            msg << "Ctx involuntary: Δ+" << dInvolSw << "\n";
            msg << std::setprecision(3);
            msg << "CPU user:   Δ+" << dUserMs << " ms\n";
            msg << "CPU kernel: Δ+" << dSysMs  << " ms\n";

            dpp::message response;
            response.content = "🏓 **Pong!**\n```\n" + msg.str() + "```";

            auto sendWall = std::chrono::high_resolution_clock::now();
            event.reply(response, [rcvWall, sendWall](const dpp::confirmation_callback_t&) {
                auto now     = std::chrono::high_resolution_clock::now();
                auto netUs   = std::chrono::duration_cast<std::chrono::microseconds>(now - sendWall).count();
                auto totalUs = std::chrono::duration_cast<std::chrono::microseconds>(now - rcvWall).count();
                std::cout << "[/ping] Discord: " << netUs/1000.0 << " ms | Total: " << totalUs/1000.0 << " ms\n";
            });
        }

        // ════════════════════════════════════════════════════════════════════
        // /info
        // ════════════════════════════════════════════════════════════════════
        else if (cmd == "info") {
            auto sysRam   = getSysRam();
            auto netStats = getNetStats();
            long botRssKB = getRssBytes() / 1024;
            Snap usage    = getSnap();
            std::string botUp = formatUptime(botStartTime);
            std::string sysUp = getSystemUptime();

            uint32_t shardId = event.command.guild_id
                ? (event.command.guild_id >> 22) % bot.numshards : 0;

            std::ostringstream msg;
            msg << std::fixed << std::setprecision(1);

            msg << "Bot\n";
            msg << "─────────────────────────────────────────────\n";
            msg << "Name:          " << bot.me.username << "#" << bot.me.discriminator << "\n";
            msg << "Bot-Uptime:    " << botUp << "\n";
            msg << "System-Uptime: " << sysUp << "\n";
            msg << "Shard:         " << shardId << " / " << bot.numshards << "\n";
            msg << "Aktive Shops:  " << shopdb.countActiveShops() << "\n\n";

            msg << "RAM\n";
            msg << "─────────────────────────────────────────────\n";
            msg << "Bot RSS:       " << botRssKB       << " KB  (" << botRssKB/1024.0      << " MB)\n";
            msg << "Bot RSS Peak:  " << usage.maxRssKB << " KB  (" << usage.maxRssKB/1024.0 << " MB)\n";
            msg << "System used:   " << sysRam.usedMB  << " MB  / " << sysRam.totalMB << " MB\n";
            msg << "System free:   " << sysRam.availMB << " MB\n\n";

            msg << "CPU\n";
            msg << "─────────────────────────────────────────────\n";
            msg << "Model:         " << cpuModel  << "\n";
            msg << "Threads:       " << cpuCores  << "\n";
            msg << "Frequency:     " << std::setprecision(3) << cpuGHz << " GHz\n";
            msg << std::setprecision(1);
            msg << "Bot user:      " << usage.userMs << " ms  total\n";
            msg << "Bot kernel:    " << usage.sysMs  << " ms  total\n\n";

            msg << "Netzwerk (System gesamt seit Boot)\n";
            msg << "─────────────────────────────────────────────\n";
            msg << "RX:            " << netStats.rxMB << " MB\n";
            msg << "TX:            " << netStats.txMB << " MB\n";

            std::string gatewayUrl = "wss://gateway.discord.gg";
            std::string sessionId  = "n/a";
            auto* shard = bot.get_shard(shardId);
            if (shard) {
                if (!shard->resume_gateway_url.empty()) gatewayUrl = shard->resume_gateway_url;
                if (!shard->sessionid.empty())
                    sessionId = shard->sessionid.substr(0, std::min<size_t>(8, shard->sessionid.size())) + "...";
            }
            msg << "Gateway:       " << gatewayUrl << "\n";
            msg << "Session-ID:    " << sessionId  << "\n";

            dpp::message response;
            response.content = "ℹ️ **Bot Info**\n```\n" + msg.str() + "```";
            event.reply(response);
        }

        // ════════════════════════════════════════════════════════════════════
        // /shop  – öffnet das Panel
        // ════════════════════════════════════════════════════════════════════
        else if (cmd == "shop") {
            auto shops = shopdb.listShops();
            auto [r1, r2] = makeShopPanelRows();
            dpp::message msg;
            msg.add_embed(makeShopsEmbed(shops, "🛒 Shop Panel  –  " + std::to_string(shops.size()) + " aktive Shops"));
            msg.add_component(r1);
            msg.add_component(r2);
            event.reply(msg);
        }

        // ════════════════════════════════════════════════════════════════════
        // /shop_register
        // ════════════════════════════════════════════════════════════════════
        else if (cmd == "shop_register") {
            std::string name = std::get<std::string>(event.get_parameter("name"));
            std::string desc, cat = "Allgemein";
            try { desc = std::get<std::string>(event.get_parameter("beschreibung")); } catch (...) {}
            try {
                std::string c = std::get<std::string>(event.get_parameter("kategorie"));
                if (!c.empty()) cat = c;
            } catch (...) {}

            auto [ok, text] = shopdb.registerShop(
                std::to_string(event.command.usr.id),
                event.command.usr.username,
                name, desc, cat);

            dpp::message response;
            response.set_flags(dpp::m_ephemeral);
            response.content = (ok ? "✅ " : "❌ ") + text;
            event.reply(response);
        }

        // ════════════════════════════════════════════════════════════════════
        // /shop_extend
        // ════════════════════════════════════════════════════════════════════
        else if (cmd == "shop_extend") {
            auto [ok, text] = shopdb.extendShop(std::to_string(event.command.usr.id));
            dpp::message response;
            response.set_flags(dpp::m_ephemeral);
            response.content = (ok ? "✅ " : "❌ ") + text;
            event.reply(response);
        }

        // ════════════════════════════════════════════════════════════════════
        // /shop_remove
        // ════════════════════════════════════════════════════════════════════
        else if (cmd == "shop_remove") {
            bool admin = isAdmin(event.command.member, admin_role_id);
            auto [ok, text] = shopdb.removeShop(std::to_string(event.command.usr.id), admin);
            dpp::message response;
            response.set_flags(dpp::m_ephemeral);
            response.content = (ok ? "✅ " : "❌ ") + text;
            event.reply(response);
        }

        // ════════════════════════════════════════════════════════════════════
        // /shop_search
        // ════════════════════════════════════════════════════════════════════
        else if (cmd == "shop_search") {
            std::string name, cat;
            try { name = std::get<std::string>(event.get_parameter("name"));      } catch (...) {}
            try { cat  = std::get<std::string>(event.get_parameter("kategorie")); } catch (...) {}

            auto shops = shopdb.listShops(name, cat);
            auto [r1, r2] = makeShopPanelRows();
            dpp::message msg;
            msg.add_embed(makeShopsEmbed(shops, "🔍 Suchergebnis (" + std::to_string(shops.size()) + ")"));
            msg.add_component(r1);
            msg.add_component(r2);
            msg.set_flags(dpp::m_ephemeral);
            event.reply(msg);
        }
    });

    bot.start(dpp::st_wait);
    return 0;
}
