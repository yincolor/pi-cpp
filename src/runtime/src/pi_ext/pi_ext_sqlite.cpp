#include "pi_ext_sqlite.hpp"

#include <sqlite3.h>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pi::runtime::detail {
namespace {

using pi::ai::Json;

const Json* findParam(const Json& params, const char* key) {
  return params.isObject() ? params.find(key) : nullptr;
}

std::string requireSql(const Json& params) {
  const Json* sql = findParam(params, "sql");
  if (!sql || !sql->isString()) {
    throw std::runtime_error("sqlite: sql must be a string");
  }
  return sql->asString();
}

int requireHandle(const Json& params) {
  const Json* handle = findParam(params, "handle");
  if (!handle || !handle->isNumber()) {
    throw std::runtime_error("sqlite: missing database handle");
  }
  return static_cast<int>(handle->asDouble());
}

std::string sqliteError(sqlite3* db) {
  const char* message = db ? sqlite3_errmsg(db) : "sqlite error";
  return std::string("sqlite: ") + (message ? message : "unknown error");
}

void throwIfError(sqlite3* db, int rc) {
  if (rc != SQLITE_OK) throw std::runtime_error(sqliteError(db));
}

const Json* lookupNamedParam(const Json& params, const char* rawName) {
  if (!params.isObject()) return nullptr;
  if (rawName == nullptr) return nullptr;
  const std::string name(rawName);
  if (const Json* exact = params.find(name)) return exact;
  if (!name.empty() && (name[0] == ':' || name[0] == '$' || name[0] == '@')) {
    if (const Json* stripped = params.find(name.substr(1))) return stripped;
  }
  return nullptr;
}

}  // namespace

SqliteBridge::SqliteBridge() = default;

SqliteBridge::~SqliteBridge() {
  for (auto& entry : connections_) {
    if (entry.second) sqlite3_close(entry.second);
  }
  connections_.clear();
}

sqlite3* SqliteBridge::database(int handle) {
  auto it = connections_.find(handle);
  if (it == connections_.end() || !it->second) {
    throw std::runtime_error("sqlite: invalid or closed database handle");
  }
  return it->second;
}

int SqliteBridge::openDatabase(const std::string& path, bool readOnly) {
  int flags = readOnly ? SQLITE_OPEN_READONLY
                       : (SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
  if (path.rfind("file:", 0) == 0) flags |= SQLITE_OPEN_URI;
  sqlite3* db = nullptr;
  const int rc = sqlite3_open_v2(path.c_str(), &db, flags, nullptr);
  if (rc != SQLITE_OK) {
    std::string message = db ? sqlite3_errmsg(db) : "unable to open database";
    if (db) sqlite3_close(db);
    throw std::runtime_error("sqlite: " + message);
  }
  sqlite3_busy_timeout(db, 5000);
  sqlite3_exec(db, "PRAGMA foreign_keys = ON;", nullptr, nullptr, nullptr);
  const int handle = nextHandle_++;
  connections_[handle] = db;
  return handle;
}

void SqliteBridge::closeDatabase(int handle) {
  auto it = connections_.find(handle);
  if (it == connections_.end()) {
    throw std::runtime_error("sqlite: invalid or closed database handle");
  }
  sqlite3* db = it->second;
  it->second = nullptr;
  connections_.erase(it);
  if (!db) return;
  const int rc = sqlite3_close(db);
  if (rc != SQLITE_OK) {
    // Reinsert so callers can retry after finalizing statements, though the
    // bridge finalizes every statement it creates.
    connections_[handle] = nullptr;
    throw std::runtime_error("sqlite: failed to close database");
  }
}

void SqliteBridge::execSql(sqlite3* db, const std::string& sql) {
  char* error = nullptr;
  const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &error);
  if (rc != SQLITE_OK) {
    std::string message = error ? error : sqlite3_errmsg(db);
    if (error) sqlite3_free(error);
    throw std::runtime_error("sqlite: " + message);
  }
  if (error) sqlite3_free(error);
}

void SqliteBridge::bindValue(sqlite3* db, void* statement, int index,
                             const Json& value) {
  sqlite3_stmt* stmt = static_cast<sqlite3_stmt*>(statement);
  int rc = SQLITE_OK;
  if (value.isNull()) {
    rc = sqlite3_bind_null(stmt, index);
  } else if (value.isBool()) {
    rc = sqlite3_bind_int(stmt, index, value.asBool() ? 1 : 0);
  } else if (value.isInt()) {
    rc = sqlite3_bind_int64(stmt, index, value.asInt());
  } else if (value.isDouble()) {
    rc = sqlite3_bind_double(stmt, index, value.asDouble());
  } else if (value.isString()) {
    const std::string& text = value.asString();
    rc = sqlite3_bind_text(stmt, index, text.data(),
                           static_cast<int>(text.size()), SQLITE_TRANSIENT);
  } else if (value.isArray()) {
    const auto& array = value.asArray();
    std::vector<unsigned char> bytes;
    bytes.reserve(array.size());
    for (const auto& item : array) {
      if (!item.isNumber()) {
        throw std::runtime_error("sqlite: blob parameters must contain byte values");
      }
      const int64_t byte = item.isInt() ? item.asInt()
                                        : static_cast<int64_t>(item.asDouble());
      if (byte < 0 || byte > 255) {
        throw std::runtime_error("sqlite: blob byte value out of range");
      }
      bytes.push_back(static_cast<unsigned char>(byte));
    }
    rc = sqlite3_bind_blob(stmt, index,
                           bytes.empty() ? nullptr
                                         : static_cast<const void*>(bytes.data()),
                           static_cast<int>(bytes.size()), SQLITE_TRANSIENT);
  } else {
    throw std::runtime_error("sqlite: unsupported parameter type");
  }
  throwIfError(db, rc);
}

void SqliteBridge::bindParams(sqlite3* db, void* statement,
                              const Json& params) {
  sqlite3_stmt* stmt = static_cast<sqlite3_stmt*>(statement);
  const int count = sqlite3_bind_parameter_count(stmt);
  if (!params.isArray() && !params.isObject()) {
    if (count == 0 && params.isNull()) return;
    throw std::runtime_error("sqlite: parameters must be an array or object");
  }
  if (params.isArray()) {
    const auto& array = params.asArray();
    if (static_cast<int>(array.size()) != count) {
      throw std::runtime_error("sqlite: expected " + std::to_string(count) +
                               " parameters, got " + std::to_string(array.size()));
    }
    for (int i = 0; i < count; ++i) {
      bindValue(db, statement, i + 1, array[static_cast<size_t>(i)]);
    }
    return;
  }
  for (int i = 1; i <= count; ++i) {
    const char* rawName = sqlite3_bind_parameter_name(stmt, i);
    if (rawName == nullptr) {
      throw std::runtime_error(
          "sqlite: cannot bind named parameters to positional placeholder");
    }
    const Json* value = lookupNamedParam(params, rawName);
    if (!value) {
      throw std::runtime_error(std::string("sqlite: missing named parameter ") +
                               rawName);
    }
    bindValue(db, statement, i, *value);
  }
}

Json SqliteBridge::runStatement(sqlite3* db, const std::string& sql,
                                const Json& params) {
  sqlite3_stmt* stmt = nullptr;
  int rc = sqlite3_prepare_v2(db, sql.c_str(), static_cast<int>(sql.size()),
                              &stmt, nullptr);
  throwIfError(db, rc);
  if (!stmt) {
    Json out = Json::object();
    out.set("changes", Json(static_cast<int64_t>(0)));
    out.set("lastInsertRowid", Json(static_cast<int64_t>(0)));
    return out;
  }
  try {
    bindParams(db, stmt, params.isNull() ? Json::array() : params);
    while (true) {
      rc = sqlite3_step(stmt);
      if (rc == SQLITE_ROW) continue;
      if (rc == SQLITE_DONE) break;
      throw std::runtime_error(sqliteError(db));
    }
    const int64_t changes = sqlite3_changes64(db);
    const int64_t lastId = sqlite3_last_insert_rowid(db);
    sqlite3_finalize(stmt);
    Json out = Json::object();
    out.set("changes", Json(changes));
    out.set("lastInsertRowid", Json(lastId));
    return out;
  } catch (...) {
    sqlite3_finalize(stmt);
    throw;
  }
}

Json SqliteBridge::queryStatement(sqlite3* db, const std::string& sql,
                                  const Json& params) {
  sqlite3_stmt* stmt = nullptr;
  int rc = sqlite3_prepare_v2(db, sql.c_str(), static_cast<int>(sql.size()),
                              &stmt, nullptr);
  throwIfError(db, rc);
  if (!stmt) {
    Json out = Json::object();
    out.set("columns", Json::array());
    out.set("rows", Json::array());
    return out;
  }
  try {
    bindParams(db, stmt, params.isNull() ? Json::array() : params);
    Json columns = Json::array();
    const int columnCount = sqlite3_column_count(stmt);
    for (int i = 0; i < columnCount; ++i) {
      const char* name = sqlite3_column_name(stmt, i);
      columns.push(Json(name ? name : ""));
    }
    Json rows = Json::array();
    while (true) {
      rc = sqlite3_step(stmt);
      if (rc == SQLITE_DONE) break;
      if (rc != SQLITE_ROW) throw std::runtime_error(sqliteError(db));
      Json row = Json::array();
      for (int i = 0; i < columnCount; ++i) {
        switch (sqlite3_column_type(stmt, i)) {
          case SQLITE_INTEGER:
            row.push(Json(static_cast<int64_t>(sqlite3_column_int64(stmt, i))));
            break;
          case SQLITE_FLOAT:
            row.push(Json(sqlite3_column_double(stmt, i)));
            break;
          case SQLITE_TEXT: {
            const unsigned char* text = sqlite3_column_text(stmt, i);
            const int length = sqlite3_column_bytes(stmt, i);
            row.push(Json(std::string(
                text ? reinterpret_cast<const char*>(text) : "", length)));
            break;
          }
          case SQLITE_BLOB: {
            const unsigned char* data =
                static_cast<const unsigned char*>(sqlite3_column_blob(stmt, i));
            const int length = sqlite3_column_bytes(stmt, i);
            Json bytes = Json::array();
            for (int j = 0; j < length && data; ++j) {
              bytes.push(Json(static_cast<int64_t>(data[j])));
            }
            row.push(std::move(bytes));
            break;
          }
          case SQLITE_NULL:
          default:
            row.push(Json(nullptr));
            break;
        }
      }
      rows.push(std::move(row));
    }
    sqlite3_finalize(stmt);
    Json out = Json::object();
    out.set("columns", std::move(columns));
    out.set("rows", std::move(rows));
    return out;
  } catch (...) {
    sqlite3_finalize(stmt);
    throw;
  }
}

Json SqliteBridge::handle(const std::string& op, const Json& params) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (op == "sqlite.open") {
    const Json* path = findParam(params, "path");
    if (!path || !path->isString()) {
      throw std::runtime_error("sqlite: open requires a string path");
    }
    const bool readOnly =
        params.isObject() && params.boolOr("readOnly", false);
    const int handle = openDatabase(path->asString(), readOnly);
    Json out = Json::object();
    out.set("handle", Json(handle));
    return out;
  }
  if (op == "sqlite.close") {
    closeDatabase(requireHandle(params));
    return Json::object();
  }
  if (op == "sqlite.exec") {
    sqlite3* db = database(requireHandle(params));
    execSql(db, requireSql(params));
    return Json::object();
  }
  if (op == "sqlite.run") {
    sqlite3* db = database(requireHandle(params));
    const Json* queryParams = findParam(params, "params");
    return runStatement(db, requireSql(params),
                        queryParams ? *queryParams : Json::array());
  }
  if (op == "sqlite.query") {
    sqlite3* db = database(requireHandle(params));
    const Json* queryParams = findParam(params, "params");
    return queryStatement(db, requireSql(params),
                          queryParams ? *queryParams : Json::array());
  }
  throw std::runtime_error("sqlite: unsupported operation " + op);
}

}  // namespace pi::runtime::detail
