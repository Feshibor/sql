#pragma once

#include "types.h"
#include "bstree.h"
#include "../features/wal.h"

#include <string>
#include <vector>
#include <unordered_map>
#include <map>
#include <fstream>
#include <filesystem>
#include <stdexcept>
#include <functional>
#include <regex>
#include <algorithm>
#include <sstream>
#include <chrono>
#include <iostream>

class WriteAheadLog;
extern WriteAheadLog* g_wal;

namespace fs = std::filesystem;

static void io_write8(std::ostream& f, uint8_t v) {
    f.write((char*)&v, 1);
}

static void io_write32(std::ostream& f, int32_t v) {
    f.write((char*)&v, 4);
}

static void io_write64(std::ostream& f, uint64_t v) {
    f.write((char*)&v, 8);
}

static uint8_t io_read8(std::ifstream& f) {
    uint8_t v;
    f.read((char*)&v, 1);
    return v;
}

static int32_t io_read32(std::ifstream& f) {
    int32_t v;
    f.read((char*)&v, 4);
    return v;
}

static uint64_t io_read64(std::ifstream& f) {
    uint64_t v;
    f.read((char*)&v, 8);
    return v;
}

static void io_write_str(std::ostream& f, const std::string& s) {
    uint16_t len = (uint16_t)s.size();
    f.write((char*)&len, 2);
    f.write(s.data(), len);
}

static std::string io_read_str(std::ifstream& f) {
    uint16_t len;
    f.read((char*)&len, 2);
    std::string s(len, ' ');
    f.read(&s[0], len);
    return s;
}

static void io_write_value(std::ostream& f, const Value& v) {
    io_write8(f, (uint8_t)v.type);
    io_write8(f, v.is_null ? 1 : 0);
    if (!v.is_null) {
        if (v.type == DataType::INT) {
            io_write32(f, v.ival);
        } else {
            io_write_str(f, v.sval);
        }
    }
}

static Value io_read_value(std::ifstream& f) {
    Value v;
    v.type = (DataType)io_read8(f);
    v.is_null = (io_read8(f) != 0);
    if (!v.is_null) {
        if (v.type == DataType::INT) {
            v.ival = io_read32(f);
        } else {
            std::string s = io_read_str(f);
            v = Value::of_interned_str(s);
        }
    }
    return v;
}

class Table {
    friend class WriteAheadLog;

public:
    std::string name;
    std::string db_name;
    std::vector<ColumnDef> schema;
    std::string base_path;

    std::string schema_path() const {
        return base_path + "/" + name + ".schema";
    }

    std::string data_path() const {
        return base_path + "/" + name + ".dat";
    }

    std::string idx_path(const std::string& col) const {
        return base_path + "/" + name + "_" + col + ".idx";
    }

    std::map<std::string, BStarPlusTree> indexes;

    void create() {
        save_schema();

        std::ofstream f(data_path(), std::ios::binary | std::ios::trunc);
        uint32_t magic = 0xDA7ABA5Eu;
        f.write((char*)&magic, 4);
        uint64_t next_rowid = 0, num_records = 0;
        io_write64(f, next_rowid);
        io_write64(f, num_records);

        for (auto& col : schema) {
            if (col.indexed) {
                BStarPlusTree tree;
                tree.save(idx_path(col.name));
            }
        }
    }

    void save_schema() {
        std::ofstream f(schema_path(), std::ios::binary | std::ios::trunc);
        uint32_t magic = 0x5C4EBA7Au;
        f.write((char*)&magic, 4);
        uint32_t nc = (uint32_t)schema.size();
        f.write((char*)&nc, 4);

        for (auto& col : schema) {
            io_write_str(f, col.name);
            io_write8(f, (uint8_t)col.type);
            io_write8(f, col.not_null ? 1 : 0);
            io_write8(f, col.indexed ? 1 : 0);
            io_write8(f, col.has_default ? 1 : 0);
            if (col.has_default) {
                io_write_value(f, col.default_value);
            }
        }
    }

    bool load_schema() {
        std::ifstream f(schema_path(), std::ios::binary);
        if (!f) return false;

        uint32_t magic;
        f.read((char*)&magic, 4);
        if (magic != 0x5C4EBA7Au) return false;

        uint32_t nc;
        f.read((char*)&nc, 4);
        schema.resize(nc);

        for (auto& col : schema) {
            col.name = io_read_str(f);
            col.type = (DataType)io_read8(f);
            col.not_null = (io_read8(f) != 0);
            col.indexed = (io_read8(f) != 0);
            col.has_default = (io_read8(f) != 0);
            if (col.has_default) {
                col.default_value = io_read_value(f);
            }
        }
        return true;
    }

    void load_indexes() {
        for (auto& col : schema) {
            if (col.indexed) {
                indexes[col.name].load(idx_path(col.name));
            }
        }
    }

    int col_index(const std::string& colname) const {
        for (int i = 0; i < (int)schema.size(); i++) {
            if (schema[i].name == colname) return i;
        }
        return -1;
    }

    struct DataHeader {
        uint64_t next_rowid = 0;
        uint64_t num_records = 0;
    };

    DataHeader read_header() const {
        std::ifstream f(data_path(), std::ios::binary);
        DataHeader h;
        uint32_t magic;
        f.read((char*)&magic, 4);
        h.next_rowid = io_read64(f);
        h.num_records = io_read64(f);
        return h;
    }

    void write_header(const DataHeader& h) const {
        std::fstream f(data_path(), std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(4);
        io_write64(f, h.next_rowid);
        io_write64(f, h.num_records);
    }

    std::tuple<bool, uint64_t, Record> read_record_at(std::ifstream& f) const {
        uint8_t valid = io_read8(f);
        uint64_t rowid = io_read64(f);
        Record rec(schema.size());
        for (int i = 0; i < (int)schema.size(); i++) {
            rec[i] = io_read_value(f);
        }
        return {valid != 0, rowid, rec};
    }

    void write_record_at(std::ofstream& f, bool valid, uint64_t rowid, const Record& rec) const {
        io_write8(f, valid ? 1 : 0);
        io_write64(f, rowid);
        for (auto& v : rec) {
            io_write_value(f, v);
        }
    }

    size_t record_byte_size(const Record& rec) const {
        size_t sz = 1 + 8;
        for (auto& v : rec) {
            sz += 2;
            if (!v.is_null) {
                if (v.type == DataType::INT) {
                    sz += 4;
                } else {
                    sz += 2 + v.sval.size();
                }
            }
        }
        return sz;
    }

    std::vector<std::pair<uint64_t, Record>> scan_all() const {
        std::vector<std::pair<uint64_t, Record>> rows;
        std::ifstream f(data_path(), std::ios::binary);
        if (!f) return rows;

        uint32_t magic;
        f.read((char*)&magic, 4);
        uint64_t next_rowid = io_read64(f);
        uint64_t num_records = io_read64(f);

        for (uint64_t i = 0; i < num_records; i++) {
            auto [valid, rowid, rec] = read_record_at(f);
            if (valid) {
                rows.push_back({rowid, rec});
            }
        }
        (void)next_rowid;
        return rows;
    }

    std::map<uint64_t, std::streamoff> build_offset_map() const {
        std::map<uint64_t, std::streamoff> mp;
        std::ifstream f(data_path(), std::ios::binary);
        if (!f) return mp;

        uint32_t magic;
        f.read((char*)&magic, 4);
        io_read64(f);
        io_read64(f);

        while (f.peek() != EOF) {
            std::streamoff off = f.tellg();
            uint8_t valid = io_read8(f);
            uint64_t rowid = io_read64(f);
            Record rec(schema.size());
            for (int i = 0; i < (int)schema.size(); i++) {
                rec[i] = io_read_value(f);
            }
            if (valid) {
                mp[rowid] = off;
            }
        }
        return mp;
    }

    void mark_deleted(std::streamoff off) const {
        std::fstream f(data_path(), std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(off);
        uint8_t zero = 0;
        f.write((char*)&zero, 1);
    }

    uint64_t append_record(const Record& rec) {
        auto h = read_header();
        uint64_t rowid = h.next_rowid++;
        h.num_records++;

        std::ofstream f(data_path(), std::ios::binary | std::ios::app);
        write_record_at(f, true, rowid, rec);
        f.close();
        write_header(h);

        for (auto& col : schema) {
            if (col.indexed) {
                int ci = col_index(col.name);
                if (ci >= 0 && !rec[ci].is_null) {
                    indexes[col.name].insert(rec[ci], rowid);
                    indexes[col.name].save(idx_path(col.name));
                }
            }
        }

        if (g_wal) {
            WALRecord record;
            record.type = WALRecord::Type::INSERT;
            record.db_name = this->db_name;
            record.table_name = name;
            record.rowid = rowid;
            record.new_record = rec;
            record.timestamp = std::chrono::system_clock::now();
            g_wal->append(record);
        }

        return rowid;
    }

    uint64_t append_record_with_rowid(uint64_t rowid, const Record& rec) {
        auto h = read_header();
        if (rowid >= h.next_rowid) {
            h.next_rowid = rowid + 1;
        }
        h.num_records++;

        std::ofstream f(data_path(), std::ios::binary | std::ios::app);
        write_record_at(f, true, rowid, rec);
        f.close();
        write_header(h);

        for (auto& col : schema) {
            if (col.indexed) {
                int ci = col_index(col.name);
                if (ci >= 0 && !rec[ci].is_null) {
                    indexes[col.name].insert(rec[ci], rowid);
                    indexes[col.name].save(idx_path(col.name));
                }
            }
        }

        return rowid;
    }

    void delete_by_rowid(uint64_t rowid) {
        auto offmap = build_offset_map();
        auto it = offmap.find(rowid);
        if (it == offmap.end()) {
            return;
        }

        auto rows = scan_all();
        Record old_rec;
        for (auto& [rid, rec] : rows) {
            if (rid == rowid) {
                old_rec = rec;
                break;
            }
        }

        mark_deleted(it->second);

        for (auto& col : schema) {
            if (col.indexed) {
                int ci = col_index(col.name);
                if (ci >= 0 && !old_rec[ci].is_null) {
                    indexes[col.name].erase(old_rec[ci]);
                    indexes[col.name].save(idx_path(col.name));
                }
            }
        }
    }

    uint64_t insert_record(const Record& rec) {
        for (int i = 0; i < (int)schema.size(); i++) {
            if ((schema[i].not_null || schema[i].indexed) && rec[i].is_null) {
                throw std::runtime_error("Column '" + schema[i].name + "' cannot be NULL");
            }
            if (schema[i].indexed && !rec[i].is_null) {
                if (indexes[schema[i].name].find(rec[i])) {
                    throw std::runtime_error("Duplicate value in INDEXED column '" + schema[i].name + "'");
                }
            }
        }
        return append_record(rec);
    }

    int delete_records(std::function<bool(const Record&)> pred) {
        int count = 0;
        auto offsets = build_offset_map();
        auto rows = scan_all();

        for (auto& [rowid, rec] : rows) {
            if (pred(rec)) {
                auto it = offsets.find(rowid);
                if (it != offsets.end()) {
                    mark_deleted(it->second);
                }

                if (g_wal) {
                    WALRecord record;
                    record.type = WALRecord::Type::DELETE;
                    record.db_name = this->db_name;
                    record.table_name = name;
                    record.rowid = rowid;
                    record.old_record = rec;
                    record.timestamp = std::chrono::system_clock::now();
                    g_wal->append(record);
                }

                for (auto& col : schema) {
                    if (col.indexed) {
                        int ci = col_index(col.name);
                        if (ci >= 0 && !rec[ci].is_null) {
                            indexes[col.name].erase(rec[ci]);
                        }
                    }
                }
                count++;
            }
        }

        if (count > 0) {
            for (auto& col : schema) {
                if (col.indexed) {
                    indexes[col.name].save(idx_path(col.name));
                }
            }
        }
        return count;
    }

    int update_records(std::function<bool(const Record&)> pred,
                       std::function<Record(Record)> mutate) {
        int count = 0;
        auto rows = scan_all();
        auto offmap = build_offset_map();

        for (auto& [rowid, old_rec] : rows) {
            if (!pred(old_rec)) continue;

            Record new_rec = mutate(old_rec);

            for (int i = 0; i < (int)schema.size(); i++) {
                if ((schema[i].not_null || schema[i].indexed) && new_rec[i].is_null) {
                    throw std::runtime_error("Column '" + schema[i].name + "' cannot be NULL");
                }
                if (schema[i].indexed && !new_rec[i].is_null && new_rec[i] != old_rec[i]) {
                    if (indexes[schema[i].name].find(new_rec[i])) {
                        throw std::runtime_error("Duplicate value in INDEXED column '" + schema[i].name + "'");
                    }
                }
            }

            if (g_wal) {
                WALRecord record;
                record.type = WALRecord::Type::UPDATE;
                record.db_name = this->db_name;
                record.table_name = name;
                record.rowid = rowid;
                record.old_record = old_rec;
                record.new_record = new_rec;
                record.timestamp = std::chrono::system_clock::now();
                g_wal->append(record);
            }

            auto it = offmap.find(rowid);
            if (it != offmap.end()) {
                mark_deleted(it->second);
            }

            for (auto& col : schema) {
                if (col.indexed) {
                    int ci = col_index(col.name);
                    if (ci >= 0 && !old_rec[ci].is_null) {
                        indexes[col.name].erase(old_rec[ci]);
                    }
                }
            }

            append_record(new_rec);
            count++;
        }
        return count;
    }

    void update_by_rowid(uint64_t rowid, const Record& new_rec) {
        auto offmap = build_offset_map();
        auto it = offmap.find(rowid);
        if (it == offmap.end()) {
            throw std::runtime_error("Rowid " + std::to_string(rowid) + " not found");
        }

        Record old_rec;
        auto rows = scan_all();
        for (auto& [rid, rec] : rows) {
            if (rid == rowid) {
                old_rec = rec;
                break;
            }
        }

        mark_deleted(it->second);

        for (auto& col : schema) {
            if (col.indexed) {
                int ci = col_index(col.name);
                if (ci >= 0 && !old_rec[ci].is_null) {
                    indexes[col.name].erase(old_rec[ci]);
                }
                if (ci >= 0 && !new_rec[ci].is_null) {
                    indexes[col.name].insert(new_rec[ci], rowid);
                }
            }
        }

        append_record_with_rowid(rowid, new_rec);
    }

    std::vector<std::pair<uint64_t, Record>> select_records(
        std::function<bool(const Record&)> pred,
        const Value* idx_lo = nullptr, bool lo_incl = true,
        const Value* idx_hi = nullptr, bool hi_incl = true,
        const std::string* idx_col = nullptr) const {

        std::vector<std::pair<uint64_t, Record>> result;

        if (idx_col && !indexes.empty()) {
            auto it = indexes.find(*idx_col);
            if (it != indexes.end()) {
                auto rowids = it->second.range(idx_lo, lo_incl, idx_hi, hi_incl);
                auto all = scan_all();
                std::map<uint64_t, Record> rmap;
                for (auto& [rid, rec] : all) {
                    rmap[rid] = rec;
                }
                for (auto rid : rowids) {
                    auto fit = rmap.find(rid);
                    if (fit != rmap.end() && pred(fit->second)) {
                        result.push_back({rid, fit->second});
                    }
                }
                return result;
            }
        }

        auto rows = scan_all();
        for (auto& [rid, rec] : rows) {
            if (pred(rec)) {
                result.push_back({rid, rec});
            }
        }
        return result;
    }
};

class Database {
public:
    std::string name;
    std::string dir_path;
    std::map<std::string, Table> tables;

    void load_tables() {
        tables.clear();
        if (!fs::exists(dir_path)) return;

        for (auto& e : fs::directory_iterator(dir_path)) {
            if (e.path().extension() == ".schema") {
                std::string tname = e.path().stem().string();
                Table t;
                t.name = tname;
                t.db_name = name;
                t.base_path = dir_path;
                if (t.load_schema()) {
                    t.load_indexes();
                    tables[tname] = std::move(t);
                }
            }
        }
    }

    bool table_exists(const std::string& tname) const {
        return tables.count(tname) > 0;
    }

    Table& get_table(const std::string& tname) {
        auto it = tables.find(tname);
        if (it == tables.end()) {
            throw std::runtime_error("Table '" + tname + "' does not exist");
        }
        return it->second;
    }

    void create_table(const std::string& tname, std::vector<ColumnDef> cols) {
        if (table_exists(tname)) {
            throw std::runtime_error("Table '" + tname + "' already exists");
        }
        Table t;
        t.name = tname;
        t.db_name = name;
        t.base_path = dir_path;
        t.schema = std::move(cols);
        t.create();
        t.load_indexes();
        tables[tname] = std::move(t);
    }

    void drop_table(const std::string& tname) {
        if (!table_exists(tname)) {
            throw std::runtime_error("Table '" + tname + "' does not exist");
        }
        auto& t = tables[tname];
        fs::remove(t.schema_path());
        fs::remove(t.data_path());
        for (auto& col : t.schema) {
            if (col.indexed) {
                fs::remove(t.idx_path(col.name));
            }
        }
        tables.erase(tname);
    }
};

class DBMS {
public:
    std::string data_dir;
    std::map<std::string, Database> databases;
    std::string current_db;

    explicit DBMS(std::string dir = "./data") : data_dir(std::move(dir)) {
        fs::create_directories(data_dir);
        load_databases();
    }

    void load_databases() {
        databases.clear();
        for (auto& e : fs::directory_iterator(data_dir)) {
            if (e.is_directory()) {
                std::string dname = e.path().filename().string();
                Database db;
                db.name = dname;
                db.dir_path = e.path().string();
                db.load_tables();
                databases[dname] = std::move(db);
            }
        }
    }

    bool db_exists(const std::string& name) const {
        return databases.count(name) > 0;
    }

    void create_database(const std::string& name) {
        if (db_exists(name)) {
            throw std::runtime_error("Database '" + name + "' already exists");
        }
        std::string path = data_dir + "/" + name;
        fs::create_directories(path);
        Database db;
        db.name = name;
        db.dir_path = path;
        databases[name] = std::move(db);
    }

    void drop_database(const std::string& name) {
        if (!db_exists(name)) {
            throw std::runtime_error("Database '" + name + "' does not exist");
        }
        fs::remove_all(databases[name].dir_path);
        databases.erase(name);
        if (current_db == name) {
            current_db.clear();
        }
    }

    void use_database(const std::string& name) {
        if (!db_exists(name)) {
            throw std::runtime_error("Database '" + name + "' does not exist");
        }
        current_db = name;
    }

    Database& get_db(const std::string& name = "") {
        std::string n = name.empty() ? current_db : name;
        if (n.empty()) {
            throw std::runtime_error("No database selected (use USE <db>)");
        }
        auto it = databases.find(n);
        if (it == databases.end()) {
            throw std::runtime_error("Database '" + n + "' does not exist");
        }
        return it->second;
    }

    std::pair<std::string, std::string> resolve_table(const std::string& ref) {
        auto dot = ref.find('.');
        if (dot != std::string::npos) {
            return {ref.substr(0, dot), ref.substr(dot + 1)};
        }
        if (current_db.empty()) {
            throw std::runtime_error("No database selected");
        }
        return {current_db, ref};
    }
};