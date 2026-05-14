#pragma once

#include "../core/storage.h"
#include "parser.h"
#include <regex>
#include <sstream>
#include <iostream>
#include "../features/wal.h"
#include "telemetry.h"

extern WriteAheadLog* g_wal;

static Value eval_expr(const Expr& e, const Record& row,
                       const std::vector<ColumnDef>& schema)
{
    switch (e.kind) {
        case Expr::INT_LIT:
            return Value::of_int(e.ival);
        case Expr::STR_LIT:
            return Value::of_interned_str(e.sval);
        case Expr::NULL_LIT:
            return Value();
        case Expr::COL: {
            for (int i = 0; i < (int)schema.size(); i++) {
                if (schema[i].name == e.col_name) {
                    return row[i];
                }
            }
            throw std::runtime_error("Unknown column '" + e.col_name + "'");
        }
    }
    return {};
}

static bool apply_cmp(const Value& lv, CmpOp op, const Value& rv) {
    if (lv.is_null || rv.is_null) {
        return false;
    }
    switch (op) {
        case CmpOp::EQ:  return lv == rv;
        case CmpOp::NEQ: return lv != rv;
        case CmpOp::LT:  return lv < rv;
        case CmpOp::GT:  return lv > rv;
        case CmpOp::LE:  return lv <= rv;
        case CmpOp::GE:  return lv >= rv;
    }
    return false;
}

static bool eval_condition(const Condition& cond, const Record& row,
                           const std::vector<ColumnDef>& schema)
{
    if (cond.kind == Condition::AND_COND) {
        return eval_condition(*cond.left_c, row, schema) &&
               eval_condition(*cond.right_c, row, schema);
    }
    if (cond.kind == Condition::OR_COND) {
        return eval_condition(*cond.left_c, row, schema) ||
               eval_condition(*cond.right_c, row, schema);
    }

    Value lv = eval_expr(cond.lhs, row, schema);

    if (cond.kind == Condition::CMP) {
        Value rv = eval_expr(cond.rhs, row, schema);
        return apply_cmp(lv, cond.op, rv);
    }
    if (cond.kind == Condition::BETWEEN) {
        Value lo = eval_expr(cond.bet_lo, row, schema);
        Value hi = eval_expr(cond.bet_hi, row, schema);
        return lv >= lo && lv < hi;
    }
    if (cond.kind == Condition::LIKE) {
        if (lv.is_null || lv.type != DataType::STRING) {
            return false;
        }
        Value rv = eval_expr(cond.rhs, row, schema);
        std::string pat = rv.is_null
                          ? ""
                          : (rv.type == DataType::STRING ? rv.sval : std::to_string(rv.ival));
        try {
            std::regex re(pat);
            return std::regex_search(lv.sval, re);
        } catch (...) {
            return false;
        }
    }
    return false;
}

struct IndexHint {
    bool has_hint = false;
    std::string col;
    Value* lo = nullptr;
    Value* hi = nullptr;
    bool lo_incl = true, hi_incl = true;
    Value lo_val, hi_val;
};

static IndexHint extract_hint(const Condition& cond,
                              const std::vector<ColumnDef>& schema)
{
    IndexHint h;
    if (cond.kind != Condition::CMP) {
        return h;
    }

    auto is_const = [](const Expr& e) { return e.kind != Expr::COL; };
    auto get_col  = [](const Expr& e) { return e.col_name; };

    std::string col;
    CmpOp op;
    Value val;

    if (cond.lhs.kind == Expr::COL && is_const(cond.rhs)) {
        col = get_col(cond.lhs);
        op = cond.op;

        if (cond.rhs.kind == Expr::INT_LIT) {
            val = Value::of_int(cond.rhs.ival);
        } else if (cond.rhs.kind == Expr::STR_LIT) {
            val = Value::of_str(cond.rhs.sval);
        } else {
            return h;
        }
    } else if (cond.rhs.kind == Expr::COL && is_const(cond.lhs)) {
        col = get_col(cond.rhs);

        switch (cond.op) {
            case CmpOp::LT: op = CmpOp::GT; break;
            case CmpOp::GT: op = CmpOp::LT; break;
            case CmpOp::LE: op = CmpOp::GE; break;
            case CmpOp::GE: op = CmpOp::LE; break;
            default:        op = cond.op;   break;
        }

        if (cond.lhs.kind == Expr::INT_LIT) {
            val = Value::of_int(cond.lhs.ival);
        } else if (cond.lhs.kind == Expr::STR_LIT) {
            val = Value::of_str(cond.lhs.sval);
        } else {
            return h;
        }
    } else {
        return h;
    }

    bool found = false;
    for (auto& sc : schema) {
        if (sc.name == col && sc.indexed) {
            found = true;
            break;
        }
    }
    if (!found) {
        return h;
    }

    h.has_hint = true;
    h.col = col;
    switch (op) {
        case CmpOp::EQ:
            h.lo_val = val;
            h.hi_val = val;
            h.lo = &h.lo_val;
            h.hi = &h.hi_val;
            h.lo_incl = true;
            h.hi_incl = true;
            break;
        case CmpOp::LT:
            h.hi_val = val;
            h.hi = &h.hi_val;
            h.hi_incl = false;
            break;
        case CmpOp::LE:
            h.hi_val = val;
            h.hi = &h.hi_val;
            h.hi_incl = true;
            break;
        case CmpOp::GT:
            h.lo_val = val;
            h.lo = &h.lo_val;
            h.lo_incl = false;
            break;
        case CmpOp::GE:
            h.lo_val = val;
            h.lo = &h.lo_val;
            h.lo_incl = true;
            break;
        case CmpOp::NEQ:
            h.has_hint = false;
            break;
    }
    return h;
}

static std::string rows_to_json(const std::vector<std::pair<uint64_t, Record>>& rows,
                                const std::vector<SelectCol>& sel,
                                const std::vector<ColumnDef>& schema)
{
    std::vector<std::pair<int, std::string>> out_cols;
    if (sel.size() == 1 && sel[0].star) {
        for (int i = 0; i < (int)schema.size(); i++) {
            out_cols.push_back({i, schema[i].name});
        }
    } else {
        for (auto& sc : sel) {
            int idx = -1;
            for (int i = 0; i < (int)schema.size(); i++) {
                if (schema[i].name == sc.col_name) {
                    idx = i;
                    break;
                }
            }
            if (idx == -1) {
                throw std::runtime_error("Unknown column '" + sc.col_name + "' in SELECT");
            }
            out_cols.push_back({idx, sc.alias.empty() ? sc.col_name : sc.alias});
        }
    }

    std::ostringstream os;
    os << "[";

    bool first_row = true;
    for (auto& [rid, rec] : rows) {
        if (!first_row) {
            os << ",";
        }
        first_row = false;
        os << "{";
        bool first_col = true;
        for (auto& [ci, cname] : out_cols) {
            if (!first_col) {
                os << ",";
            }
            first_col = false;
            os << "\"" << cname << "\":";
            if (ci < (int)rec.size()) {
                os << rec[ci].to_json();
            } else {
                os << "null";
            }
        }
        os << "}";
    }
    os << "]";
    return os.str();
}

static std::string aggregate_rows_to_json(
    const std::vector<std::pair<uint64_t, Record>>& rows,
    const std::vector<SelectCol>& sel,
    const std::vector<ColumnDef>& schema)
{
    std::ostringstream os;
    os << "[{";
    bool first = true;
    for (const auto& sc : sel) {
        if (!first) os << ",";
        first = false;

        std::string colname = sc.alias;
        if (colname.empty()) {
            switch (sc.agg) {
                case SelectCol::SUM:   colname = "SUM("   + sc.col_name + ")"; break;
                case SelectCol::COUNT: colname = "COUNT(" + sc.col_name + ")"; break;
                case SelectCol::AVG:   colname = "AVG("   + sc.col_name + ")"; break;
                default:               colname = sc.col_name; break;
            }
        }
        os << "\"" << colname << "\":";

        if (sc.agg == SelectCol::NONE) {
            if (!rows.empty()) {
                int idx = -1;
                for (int i = 0; i < (int)schema.size(); i++) {
                    if (schema[i].name == sc.col_name) {
                        idx = i;
                        break;
                    }
                }
                if (idx >= 0) {
                    os << rows[0].second[idx].to_json();
                } else {
                    os << "null";
                }
            } else {
                os << "null";
            }
            continue;
        }

        if (sc.agg == SelectCol::COUNT) {
            if (sc.star) {
                os << rows.size();
            } else {
                int idx = -1;
                for (int i = 0; i < (int)schema.size(); i++) {
                    if (schema[i].name == sc.col_name) {
                        idx = i;
                        break;
                    }
                }
                if (idx < 0) {
                    throw std::runtime_error("Unknown column '" + sc.col_name + "' in COUNT");
                }
                size_t cnt = 0;
                for (auto& [rid, rec] : rows) {
                    if (!rec[idx].is_null) cnt++;
                }
                os << cnt;
            }
            continue;
        }

        int idx = -1;
        for (int i = 0; i < (int)schema.size(); i++) {
            if (schema[i].name == sc.col_name) {
                idx = i;
                break;
            }
        }
        if (idx < 0) {
            throw std::runtime_error("Unknown column '" + sc.col_name + "'");
        }

        if (sc.agg == SelectCol::SUM) {
            int64_t sum = 0;
            bool has = false;
            for (auto& [rid, rec] : rows) {
                if (rec[idx].is_null) continue;
                if (rec[idx].type != DataType::INT) {
                    throw std::runtime_error("SUM requires INT column");
                }
                sum += rec[idx].ival;
                has = true;
            }
            if (has) os << sum; else os << "null";
        } else if (sc.agg == SelectCol::AVG) {
            int64_t sum = 0;
            int64_t cnt = 0;
            for (auto& [rid, rec] : rows) {
                if (rec[idx].is_null) continue;
                if (rec[idx].type != DataType::INT) {
                    throw std::runtime_error("AVG requires INT column");
                }
                sum += rec[idx].ival;
                cnt++;
            }
            if (cnt > 0) {
                double avg = (double)sum / cnt;
                os << avg;
            } else {
                os << "null";
            }
        }
    }
    os << "}]";
    return os.str();
}

class Executor {
    DBMS& dbms;

    void validate_select_cols(const std::vector<SelectCol>& sel,
                              const std::vector<ColumnDef>& schema)
    {
        bool has_agg = false;
        bool has_plain = false;
        for (auto& sc : sel) {
            if (sc.agg != SelectCol::NONE) {
                has_agg = true;
                if (sc.agg == SelectCol::COUNT && sc.star) continue;
                bool found = false;
                for (auto& col : schema) {
                    if (col.name == sc.col_name) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    throw std::runtime_error("Unknown column '" + sc.col_name + "' in aggregate");
                }
            } else {
                has_plain = true;
                if (sc.star) continue;
                bool found = false;
                for (auto& col : schema) {
                    if (col.name == sc.col_name) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    throw std::runtime_error("Unknown column '" + sc.col_name + "'");
                }
            }
        }
        if (has_agg && has_plain) {
            throw std::runtime_error("Cannot mix aggregate functions and plain columns without GROUP BY");
        }
    }

public:
    explicit Executor(DBMS& d) : dbms(d) {}

    std::string execute(const Stmt& stmt) {
        return std::visit([&](auto&& s) -> std::string { return exec(s); }, stmt);
    }

private:
    std::string exec(const StmtCreateDB& s) {
        dbms.create_database(s.name);
        return "Database '" + s.name + "' created.";
    }

    std::string exec(const StmtDropDB& s) {
        dbms.drop_database(s.name);
        return "Database '" + s.name + "' dropped.";
    }

    std::string exec(const StmtUseDB& s) {
        dbms.use_database(s.name);
        return "Database changed to '" + s.name + "'.";
    }

    std::string exec(const StmtCreateTable& s) {
        auto [db_name, tname] = dbms.resolve_table(s.table_ref);
        auto& db = dbms.get_db(db_name);
        std::vector<ColumnDef> cols;
        for (auto& c : s.cols) {
            ColumnDef cd;
            cd.name = c.name;
            cd.type = c.type;
            cd.not_null = c.not_null;
            cd.indexed = c.indexed;
            if (c.default_expr) {
                Value v = eval_expr(*c.default_expr, {}, {});
                if (!v.is_null) {
                    if (cd.type == DataType::INT && v.type != DataType::INT) {
                        throw std::runtime_error("DEFAULT value type mismatch for column '" + cd.name + "'");
                    }
                    if (cd.type == DataType::STRING && v.type != DataType::STRING) {
                        throw std::runtime_error("DEFAULT value type mismatch for column '" + cd.name + "'");
                    }
                }
                cd.has_default = true;
                cd.default_value = v;
            }
            cols.push_back(cd);
        }
        db.create_table(tname, std::move(cols));
        return "Table '" + tname + "' created.";
    }

    std::string exec(const StmtDropTable& s) {
        auto [db_name, tname] = dbms.resolve_table(s.table_ref);
        auto& db = dbms.get_db(db_name);
        db.drop_table(tname);
        return "Table '" + tname + "' dropped.";
    }

    std::string exec(const StmtInsert& s) {
        auto [db_name, tname] = dbms.resolve_table(s.table_ref);
        auto& db = dbms.get_db(db_name);
        auto& table = db.get_table(tname);

        std::vector<int> col_map;
        for (auto& cn : s.columns) {
            int idx = table.col_index(cn);
            if (idx < 0) {
                throw std::runtime_error("Unknown column '" + cn + "' in INSERT");
            }
            col_map.push_back(idx);
        }

        int count = 0;
        for (auto& row_exprs : s.rows) {
            if (row_exprs.size() != s.columns.size()) {
                throw std::runtime_error("INSERT: column count mismatch");
            }
            Record rec(table.schema.size());
            for (int i = 0; i < (int)table.schema.size(); i++) {
                rec[i] = table.schema[i].has_default
                         ? table.schema[i].default_value
                         : Value::null_of(table.schema[i].type);
            }
            for (int i = 0; i < (int)s.columns.size(); i++) {
                Value v = eval_expr(row_exprs[i], {}, table.schema);
                if (!v.is_null) {
                    if (table.schema[col_map[i]].type == DataType::INT && v.type != DataType::INT) {
                        throw std::runtime_error("Type mismatch for column '" + s.columns[i] + "': expected INT");
                    }
                    if (table.schema[col_map[i]].type == DataType::STRING && v.type != DataType::STRING) {
                        throw std::runtime_error("Type mismatch for column '" + s.columns[i] + "': expected STRING");
                    }
                }
                rec[col_map[i]] = v;
            }
            table.insert_record(rec);
            count++;
        }
        return "Inserted " + std::to_string(count) + " row(s).";
    }

    std::string exec(const StmtUpdate& s) {
        auto [db_name, tname] = dbms.resolve_table(s.table_ref);
        auto& db = dbms.get_db(db_name);
        auto& table = db.get_table(tname);

        std::vector<int> assign_cols;
        for (auto& [cn, _] : s.assignments) {
            int idx = table.col_index(cn);
            if (idx < 0) {
                throw std::runtime_error("Unknown column '" + cn + "' in UPDATE");
            }
            assign_cols.push_back(idx);
        }

        auto pred = [&](const Record& row) -> bool {
            if (!s.where) return true;
            return eval_condition(*s.where, row, table.schema);
        };
        auto mutate = [&](Record row) -> Record {
            for (int i = 0; i < (int)s.assignments.size(); i++) {
                Value v = eval_expr(s.assignments[i].second, row, table.schema);
                int ci = assign_cols[i];
                if (!v.is_null) {
                    if (table.schema[ci].type == DataType::INT && v.type != DataType::INT) {
                        throw std::runtime_error("Type mismatch for column '" + table.schema[ci].name + "': expected INT");
                    }
                    if (table.schema[ci].type == DataType::STRING && v.type != DataType::STRING) {
                        throw std::runtime_error("Type mismatch for column '" + table.schema[ci].name + "': expected STRING");
                    }
                }
                row[ci] = v;
            }
            return row;
        };

        int n = table.update_records(pred, mutate);
        return "Updated " + std::to_string(n) + " row(s).";
    }

    std::string exec(const StmtDelete& s) {
        auto [db_name, tname] = dbms.resolve_table(s.table_ref);
        auto& db = dbms.get_db(db_name);
        auto& table = db.get_table(tname);

        auto pred = [&](const Record& row) -> bool {
            if (!s.where) return true;
            return eval_condition(*s.where, row, table.schema);
        };

        int n = table.delete_records(pred);
        return "Deleted " + std::to_string(n) + " row(s).";
    }

    std::string exec(const StmtSelect& s) {
        auto [db_name, tname] = dbms.resolve_table(s.table_ref);
        auto& db = dbms.get_db(db_name);
        auto& table = db.get_table(tname);

        validate_select_cols(s.cols, table.schema);

        auto pred = [&](const Record& row) -> bool {
            if (!s.where) return true;
            return eval_condition(*s.where, row, table.schema);
        };

        IndexHint hint;
        if (s.where) {
            hint = extract_hint(*s.where, table.schema);
        }

        std::vector<std::pair<uint64_t, Record>> rows;
        if (hint.has_hint) {
            rows = table.select_records(pred,
                                        hint.lo, hint.lo_incl,
                                        hint.hi, hint.hi_incl,
                                        &hint.col);
        } else {
            rows = table.select_records(pred);
        }

        bool has_agg = false;
        for (auto& sc : s.cols) {
            if (sc.agg != SelectCol::NONE) {
                has_agg = true;
                break;
            }
        }
        if (has_agg) {
            return aggregate_rows_to_json(rows, s.cols, table.schema);
        } else {
            return rows_to_json(rows, s.cols, table.schema);
        }
    }

    std::string exec(const StmtRevert& s) {
        auto [db_name, tname] = dbms.resolve_table(s.table_ref);

        if (!g_wal) {
            throw std::runtime_error("WAL not initialized");
        }

        auto tp = WALRecord::parse_timestamp(s.timestamp);
        auto& db = dbms.get_db(db_name);
        auto& table = db.get_table(tname);

        g_wal->set_recovery_mode(true);
        g_wal->revert_to(db_name, tname, tp, table);
        g_wal->set_recovery_mode(false);

        return "Table '" + tname + "' reverted to " + s.timestamp;
    }
};

struct RunResult {
    bool ok = true;
    std::string message;
};

static RunResult run_query(DBMS& dbms, const std::string& sql) {
    auto start = std::chrono::steady_clock::now();
    try {
        Lexer lexer(sql);
        auto tokens = lexer.tokenize();
        Parser parser(std::move(tokens));
        auto stmts = parser.parse_all();
        Executor exec(dbms);
        std::string last;
        for (auto& st : stmts) {
            last = exec.execute(st);
        }
        auto end = std::chrono::steady_clock::now();
        int64_t dur = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
        if (g_telemetry) {
            g_telemetry->record(false, dur);
        }
        return {true, last};
    } catch (std::exception& e) {
        auto end = std::chrono::steady_clock::now();
        int64_t dur = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
        if (g_telemetry) {
            g_telemetry->record(true, dur);
        }
        return {false, std::string("Error: ") + e.what()};
    } catch (...) {
        auto end = std::chrono::steady_clock::now();
        int64_t dur = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
        if (g_telemetry) {
            g_telemetry->record(true, dur);
        }
        return {false, "Error: unknown exception"};
    }
}