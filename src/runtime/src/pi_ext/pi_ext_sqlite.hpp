#pragma once

#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "pi/ai/json.hpp"

struct sqlite3;

namespace pi::runtime::detail {

// SQLite-backed primitive operations for the extension `node:sqlite` shim and
// durable storage adapter. Connections are owned by this bridge and addressed
// by integer handles so QuickJS and Node extension runtimes share behavior.
class SqliteBridge {
 public:
  SqliteBridge();
  ~SqliteBridge();

  SqliteBridge(const SqliteBridge&) = delete;
  SqliteBridge& operator=(const SqliteBridge&) = delete;

  pi::ai::Json handle(const std::string& op, const pi::ai::Json& params);

 private:
  int openDatabase(const std::string& path, bool readOnly);
  void closeDatabase(int handle);
  sqlite3* database(int handle);

  static void execSql(sqlite3* db, const std::string& sql);
  static pi::ai::Json runStatement(sqlite3* db, const std::string& sql,
                                   const pi::ai::Json& params);
  static pi::ai::Json queryStatement(sqlite3* db, const std::string& sql,
                                     const pi::ai::Json& params);
  static void bindParams(sqlite3* db, void* stmt, const pi::ai::Json& params);
  static void bindValue(sqlite3* db, void* stmt, int index, const pi::ai::Json& value);

  std::mutex mutex_;
  std::map<int, sqlite3*> connections_;
  int nextHandle_ = 1;
};

}  // namespace pi::runtime::detail
