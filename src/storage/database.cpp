#include "database.hpp"
#include <iostream>

namespace blackbox::storage {

Database::Database(const std::string& db_path) {
    if (sqlite3_open(db_path.c_str(), &db_) != SQLITE_OK) {
        std::cerr << "[Database Error] Cannot open database: "
                  << (db_ ? sqlite3_errmsg(db_) : "allocation failure") << std::endl;
        if (db_) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
        return;
    }

    sqlite3_busy_timeout(db_, 5000);

    char* pragma_err = nullptr;
    if (sqlite3_exec(db_, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;", nullptr, nullptr, &pragma_err) != SQLITE_OK) {
        if (pragma_err) sqlite3_free(pragma_err);
    }

    const char* sql_create = "CREATE TABLE IF NOT EXISTS audit_logs ("
                             "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                             "event_id INTEGER, "
                             "type INTEGER, "
                             "source_ip TEXT, "
                             "anomaly_score REAL, "
                             "action INTEGER, "
                             "description TEXT);";

    char* err_msg = nullptr;
    if (sqlite3_exec(db_, sql_create, nullptr, nullptr, &err_msg) != SQLITE_OK) {
        std::cerr << "[Database Error] Table creation failed: "
                  << (err_msg ? err_msg : "unknown error") << std::endl;
        if (err_msg) sqlite3_free(err_msg);
    } else {
        std::cout << "[Database] SQLite Audit Storage initialized (WAL) at: " << db_path << std::endl;
    }
}

Database::~Database() {
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

bool Database::log_event(const SecurityEvent& event) {
    if (!db_) return false;
    std::lock_guard<std::mutex> lock(db_mutex_);

    const char* sql =
        "INSERT INTO audit_logs (event_id, type, source_ip, anomaly_score, action, description) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6);";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK || !stmt) {
        std::cerr << "[Database Error] Failed to prepare insert statement: "
                  << sqlite3_errmsg(db_) << std::endl;
        return false;
    }

    bool ok = true;
    ok = ok && (sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(event.event_id)) == SQLITE_OK);
    ok = ok && (sqlite3_bind_int(stmt, 2, static_cast<int>(event.type)) == SQLITE_OK);
    ok = ok && (sqlite3_bind_text(stmt, 3, event.source_ip.c_str(), static_cast<int>(event.source_ip.size()), SQLITE_TRANSIENT) == SQLITE_OK);
    ok = ok && (sqlite3_bind_double(stmt, 4, static_cast<double>(event.anomaly_score)) == SQLITE_OK);
    ok = ok && (sqlite3_bind_int(stmt, 5, static_cast<int>(event.action_taken)) == SQLITE_OK);
    ok = ok && (sqlite3_bind_text(stmt, 6, event.description.c_str(), static_cast<int>(event.description.size()), SQLITE_TRANSIENT) == SQLITE_OK);

    if (ok) {
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            std::cerr << "[Database Error] Audit insert failed: " << sqlite3_errmsg(db_) << std::endl;
            ok = false;
        }
    }

    sqlite3_finalize(stmt);
    return ok;
}

} // namespace blackbox::storage