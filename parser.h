#pragma once

#include "lexer.h"
#include "../core/types.h"
#include <memory>
#include <vector>
#include <string>
#include <variant>
#include <stdexcept>
#include <optional>

struct Expr {
    enum Kind { COL, INT_LIT, STR_LIT, NULL_LIT } kind;
    std::string col_name;
    int32_t ival = 0;
    std::string sval;

    static Expr col(std::string n) {
        Expr e;
        e.kind = COL;
        e.col_name = std::move(n);
        return e;
    }

    static Expr int_lit(int32_t v) {
        Expr e;
        e.kind = INT_LIT;
        e.ival = v;
        return e;
    }

    static Expr str_lit(std::string s) {
        Expr e;
        e.kind = STR_LIT;
        e.sval = std::move(s);
        return e;
    }

    static Expr null_lit() {
        Expr e;
        e.kind = NULL_LIT;
        return e;
    }
};

enum class CmpOp { EQ, NEQ, LT, GT, LE, GE };
enum class LogicOp { AND, OR };

struct Condition {
    enum Kind { CMP, BETWEEN, LIKE, AND_COND, OR_COND } kind = CMP;

    Expr lhs, rhs;
    CmpOp op = CmpOp::EQ;

    Expr bet_lo, bet_hi;

    std::shared_ptr<Condition> left_c, right_c;
};

struct SelectCol {
    enum AggFunc { NONE, SUM, COUNT, AVG } agg = NONE;
    bool star = false;
    std::string col_name;
    std::string alias;
};

struct ColDefAST {
    std::string name;
    DataType type;
    bool not_null = false;
    bool indexed = false;
    std::optional<Expr> default_expr;
};

struct StmtCreateDB {
    std::string name;
};

struct StmtDropDB {
    std::string name;
};

struct StmtUseDB {
    std::string name;
};

struct StmtCreateTable {
    std::string table_ref;
    std::vector<ColDefAST> cols;
};

struct StmtDropTable {
    std::string table_ref;
};

struct StmtInsert {
    std::string table_ref;
    std::vector<std::string> columns;
    std::vector<std::vector<Expr>> rows;
};

struct StmtUpdate {
    std::string table_ref;
    std::vector<std::pair<std::string, Expr>> assignments;
    std::optional<Condition> where;
};

struct StmtDelete {
    std::string table_ref;
    std::optional<Condition> where;
};

struct StmtSelect {
    std::string table_ref;
    std::vector<SelectCol> cols;
    std::optional<Condition> where;
};

struct StmtRevert {
    std::string table_ref;
    std::string timestamp;
};

using Stmt = std::variant<
    StmtCreateDB, StmtDropDB, StmtUseDB,
    StmtCreateTable, StmtDropTable,
    StmtInsert, StmtUpdate, StmtDelete, StmtSelect,
    StmtRevert
>;

class Parser {
    std::vector<Token> toks;
    size_t pos = 0;

    Token& cur() {
        return toks[pos];
    }

    Token& peek(int off = 1) {
        size_t p = pos + off;
        return p < toks.size() ? toks[p] : toks.back();
    }

    bool at(TK k) const {
        return toks[pos].kind == k;
    }

    Token consume(TK k) {
        if (!at(k)) {
            throw std::runtime_error(
                "Expected token " + std::to_string((int)k) +
                " but got '" + toks[pos].val + "' (line " + std::to_string(toks[pos].line) + ")"
            );
        }
        return toks[pos++];
    }

    Token consume_any() {
        return toks[pos++];
    }

    bool try_consume(TK k) {
        if (at(k)) {
            pos++;
            return true;
        }
        return false;
    }

    std::string parse_name() {
        Token t = cur();
        if (t.kind == TK::IDENT ||
            t.kind == TK::DATABASE ||
            t.kind == TK::TABLE ||
            t.kind == TK::SET ||
            t.kind == TK::FROM ||
            t.kind == TK::INT_TYPE ||
            t.kind == TK::STRING_TYPE ||
            t.kind == TK::VALUE ||
            t.kind == TK::VALUES ||
            t.kind == TK::USE ||
            t.kind == TK::AND ||
            t.kind == TK::OR ||
            t.kind == TK::DEFAULT)
        {
            pos++;
            return t.val;
        }
        throw std::runtime_error("Expected identifier, got '" + t.val + "' (line " + std::to_string(t.line) + ")");
    }

    std::string parse_table_ref() {
        std::string n = parse_name();
        if (try_consume(TK::DOT)) {
            n += "." + parse_name();
        }
        return n;
    }

    Expr parse_expr() {
        Token t = cur();
        if (t.kind == TK::INT_LIT) {
            pos++;
            return Expr::int_lit((int32_t)std::stol(t.val));
        }
        if (t.kind == TK::STR_LIT) {
            pos++;
            return Expr::str_lit(t.val);
        }
        if (t.kind == TK::NULL_LIT) {
            pos++;
            return Expr::null_lit();
        }
        std::string name = parse_name();
        if (try_consume(TK::DOT)) {
            name = parse_name();
        }
        return Expr::col(name);
    }

    CmpOp parse_cmpop() {
        switch (cur().kind) {
            case TK::EQ:
                pos++;
                return CmpOp::EQ;
            case TK::ASSIGN:
                pos++;
                return CmpOp::EQ;
            case TK::NEQ:
                pos++;
                return CmpOp::NEQ;
            case TK::LT:
                pos++;
                return CmpOp::LT;
            case TK::GT:
                pos++;
                return CmpOp::GT;
            case TK::LE:
                pos++;
                return CmpOp::LE;
            case TK::GE:
                pos++;
                return CmpOp::GE;
            default:
                throw std::runtime_error("Expected comparison operator, got '" + cur().val + "'");
        }
    }

    bool is_cmpop() {
        TK k = cur().kind;
        return k == TK::EQ || k == TK::ASSIGN || k == TK::NEQ ||
               k == TK::LT || k == TK::GT || k == TK::LE || k == TK::GE;
    }

    Condition parse_condition_atom() {
        Expr lhs = parse_expr();

        if (try_consume(TK::BETWEEN)) {
            Condition c;
            c.kind = Condition::BETWEEN;
            c.lhs = lhs;
            c.bet_lo = parse_expr();
            consume(TK::AND);
            c.bet_hi = parse_expr();
            return c;
        }

        if (try_consume(TK::LIKE)) {
            Condition c;
            c.kind = Condition::LIKE;
            c.lhs = lhs;
            c.rhs = parse_expr();
            return c;
        }

        if (is_cmpop()) {
            CmpOp op = parse_cmpop();
            Expr rhs = parse_expr();
            Condition c;
            c.kind = Condition::CMP;
            c.lhs = lhs;
            c.op = op;
            c.rhs = rhs;
            return c;
        }

        throw std::runtime_error("Expected condition operator after expression, got '" + cur().val + "'");
    }

    Condition parse_primary_condition() {
        if (try_consume(TK::LPAREN)) {
            Condition c = parse_condition();
            consume(TK::RPAREN);
            return c;
        }
        return parse_condition_atom();
    }

    Condition parse_and_condition() {
        Condition c = parse_primary_condition();
        while (try_consume(TK::AND)) {
            Condition right = parse_primary_condition();
            Condition combined;
            combined.kind = Condition::AND_COND;
            combined.left_c = std::make_shared<Condition>(c);
            combined.right_c = std::make_shared<Condition>(right);
            c = combined;
        }
        return c;
    }

    Condition parse_or_condition() {
        Condition c = parse_and_condition();
        while (try_consume(TK::OR)) {
            Condition right = parse_and_condition();
            Condition combined;
            combined.kind = Condition::OR_COND;
            combined.left_c = std::make_shared<Condition>(c);
            combined.right_c = std::make_shared<Condition>(right);
            c = combined;
        }
        return c;
    }

    Condition parse_condition() {
        return parse_or_condition();
    }

    StmtCreateDB parse_create_db() {
        consume(TK::DATABASE);
        return {parse_name()};
    }

    StmtDropDB parse_drop_db() {
        consume(TK::DATABASE);
        return {parse_name()};
    }

    StmtUseDB parse_use() {
        return {parse_name()};
    }

    StmtCreateTable parse_create_table() {
        consume(TK::TABLE);
        StmtCreateTable s;
        s.table_ref = parse_table_ref();
        consume(TK::LPAREN);

        while (!at(TK::RPAREN)) {
            ColDefAST col;
            col.name = parse_name();

            if (at(TK::INT_TYPE)) {
                col.type = DataType::INT;
                pos++;
            } else if (at(TK::STRING_TYPE)) {
                col.type = DataType::STRING;
                pos++;
            } else {
                throw std::runtime_error("Expected INT or STRING for column type, got '" + cur().val + "'");
            }

            while (at(TK::NOT_NULL) || at(TK::INDEXED) || at(TK::DEFAULT)) {
                if (try_consume(TK::NOT_NULL)) {
                    col.not_null = true;
                } else if (try_consume(TK::INDEXED)) {
                    col.indexed = true;
                    col.not_null = true;
                } else if (try_consume(TK::DEFAULT)) {
                    col.default_expr = parse_expr();
                }
            }

            s.cols.push_back(col);
            if (!try_consume(TK::COMMA)) break;
        }

        consume(TK::RPAREN);
        return s;
    }

    StmtDropTable parse_drop_table() {
        consume(TK::TABLE);
        return {parse_table_ref()};
    }

    StmtInsert parse_insert() {
        consume(TK::INTO);
        StmtInsert s;
        s.table_ref = parse_table_ref();
        consume(TK::LPAREN);

        while (!at(TK::RPAREN)) {
            s.columns.push_back(parse_name());
            if (!try_consume(TK::COMMA)) break;
        }
        consume(TK::RPAREN);

        if (!try_consume(TK::VALUE) && !try_consume(TK::VALUES)) {
            throw std::runtime_error("Expected VALUE/VALUES in INSERT, got '" + cur().val + "'");
        }

        do {
            consume(TK::LPAREN);
            std::vector<Expr> row;
            while (!at(TK::RPAREN)) {
                row.push_back(parse_expr());
                if (!try_consume(TK::COMMA)) break;
            }
            consume(TK::RPAREN);
            s.rows.push_back(std::move(row));
        } while (try_consume(TK::COMMA));

        return s;
    }

    StmtUpdate parse_update() {
        StmtUpdate s;
        s.table_ref = parse_table_ref();
        consume(TK::SET);

        while (true) {
            std::string col = parse_name();
            consume(TK::ASSIGN);
            Expr val = parse_expr();
            s.assignments.push_back({col, val});
            if (!try_consume(TK::COMMA)) break;
        }

        if (try_consume(TK::WHERE)) {
            s.where = parse_condition();
        }
        return s;
    }

    StmtDelete parse_delete() {
        consume(TK::FROM);
        StmtDelete s;
        s.table_ref = parse_table_ref();
        if (try_consume(TK::WHERE)) {
            s.where = parse_condition();
        }
        return s;
    }

    SelectCol parse_aggregate() {
        TK func = cur().kind;
        pos++;
        consume(TK::LPAREN);

        std::string arg;
        if (func == TK::COUNT && try_consume(TK::STAR)) {
            arg = "*";
        } else {
            arg = parse_name();
        }
        consume(TK::RPAREN);

        SelectCol sc;
        sc.col_name = arg;
        switch (func) {
            case TK::SUM:
                sc.agg = SelectCol::SUM;
                break;
            case TK::COUNT:
                sc.agg = SelectCol::COUNT;
                break;
            case TK::AVG:
                sc.agg = SelectCol::AVG;
                break;
            default:
                break;
        }
        if (arg == "*") sc.star = true;
        if (try_consume(TK::AS)) sc.alias = parse_name();
        return sc;
    }

    StmtSelect parse_select() {
        StmtSelect s;

        if (try_consume(TK::STAR)) {
            SelectCol sc;
            sc.star = true;
            s.cols.push_back(sc);
        } else {
            bool paren = try_consume(TK::LPAREN);
            while (true) {
                if (at(TK::SUM) || at(TK::COUNT) || at(TK::AVG)) {
                    s.cols.push_back(parse_aggregate());
                } else {
                    SelectCol sc;
                    sc.col_name = parse_name();
                    if (try_consume(TK::AS)) {
                        sc.alias = parse_name();
                    } else {
                        sc.alias = sc.col_name;
                    }
                    s.cols.push_back(sc);
                }
                if (!try_consume(TK::COMMA)) break;
            }
            if (paren) consume(TK::RPAREN);
        }

        consume(TK::FROM);
        s.table_ref = parse_table_ref();
        if (try_consume(TK::WHERE)) {
            s.where = parse_condition();
        }
        return s;
    }

    StmtRevert parse_revert() {
        StmtRevert s;
        s.table_ref = parse_table_ref();
        if (!at(TK::STR_LIT)) {
            throw std::runtime_error("Expected timestamp string after REVERT");
        }
        s.timestamp = cur().val;
        pos++;
        return s;
    }

public:
    explicit Parser(std::vector<Token> t) : toks(std::move(t)) {}

    Stmt parse_statement() {
        if (at(TK::END)) {
            throw std::runtime_error("Unexpected end of input");
        }

        TK first = cur().kind;
        pos++;

        Stmt result;
        switch (first) {
            case TK::CREATE:
                if (at(TK::DATABASE)) {
                    result = parse_create_db();
                } else if (at(TK::TABLE)) {
                    result = parse_create_table();
                } else {
                    throw std::runtime_error("Expected DATABASE or TABLE after CREATE");
                }
                break;
            case TK::DROP:
                if (at(TK::DATABASE)) {
                    result = parse_drop_db();
                } else if (at(TK::TABLE)) {
                    result = parse_drop_table();
                } else {
                    throw std::runtime_error("Expected DATABASE or TABLE after DROP");
                }
                break;
            case TK::USE:
                result = parse_use();
                break;
            case TK::INSERT:
                result = parse_insert();
                break;
            case TK::UPDATE:
                result = parse_update();
                break;
            case TK::DELETE:
                result = parse_delete();
                break;
            case TK::SELECT:
                result = parse_select();
                break;
            case TK::REVERT:
                result = parse_revert();
                break;
            default:
                throw std::runtime_error("Unknown statement starting with '" + toks[pos - 1].val + "'");
        }

        consume(TK::SEMI);
        return result;
    }

    std::vector<Stmt> parse_all() {
        std::vector<Stmt> stmts;
        while (!at(TK::END)) {
            stmts.push_back(parse_statement());
        }
        return stmts;
    }

    bool at_end() const {
        return toks[pos].kind == TK::END;
    }
};